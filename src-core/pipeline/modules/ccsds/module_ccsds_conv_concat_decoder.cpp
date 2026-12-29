#include "module_ccsds_conv_concat_decoder.h"
#include "common/codings/differential/nrzm.h"
#include "common/codings/randomization.h"
#include "common/widgets/constellation.h"
#include "common/widgets/themed_widgets.h"
#include "core/exception.h"
#include "imgui/imgui.h"
#include "logger.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include "nadir_decoder_impl.h"

namespace satdump
{
    namespace pipeline
    {
        namespace ccsds
        {

            // Implementation of the optional NadirStation CCSDS decoder engine.
            struct NadirCcsdsEngine
            {
                bool is_bpsk = true;
                bool is_qpsk = false;
                bool offsetPairing_ = false;
                bool qpskLegacy34_ = false;
                int qpskPeriod_ = 0;
                int infoPer_ = 1;
                std::size_t samplesPerCadu_ = 0;
                std::size_t probeBytes_ = 0;
                bool probeDone_ = true;
                bool rsDualBasis_ = true, diffDecode_ = false;
                std::unique_ptr<nadirstation::ccsds::BpskLinkDecoder> bpskLink;
                std::unique_ptr<nadirstation::ccsds::QpskLinkDecoder> qlink;

                // BPSK punctured streams: BpskLinkDecoder has no phase hypotheses, so this engine cycles the 2*period puncture alignments (pattern rotation x pair-boundary parity) and restarts the de...
                int bpskPunctPeriod_ = 0;
                int bpskPunctPhase_ = 0;
                bool bpskPunctLead_ = false;
                bool bpskEverLocked_ = false;
                std::size_t bpskSymbolsSinceGood_ = 0;
                std::size_t bpskGoodBefore_ = 0;
                std::vector<float> bpskPunctIn_;
                nadirstation::ccsds::PunctureExpander bpskExpander_;

                int init(const std::string &constellation, const std::string &conv_rate, bool oqpsk_shift, bool rescue,
                         double rescue_budget, int rescue_threads, int miss_limit, float ber_threshold, int outsync_after,
                         bool dual_basis, bool diff_decode)
                {
                    int period = 0;
                    if (conv_rate == "2/3")
                        period = 3;
                    else if (conv_rate == "3/4")
                        period = 4;
                    else if (conv_rate == "5/6")
                        period = 6;
                    else if (conv_rate == "7/8")
                        period = 8;
                    else if (conv_rate != "1/2")
                        return 0;

                    infoPer_ = period == 3 ? 2 : period == 4 ? 3 : period == 6 ? 5 : period == 8 ? 7 : 1;
                    if (period > 0)
                    {
                        samplesPerCadu_ = (std::size_t(8192) * std::size_t(period) + std::size_t(infoPer_) - 1) / std::size_t(infoPer_);
                        probeBytes_ = 4 * samplesPerCadu_;
                        probeDone_ = false;
                    }
                    offsetPairing_ = (constellation == "oqpsk" || oqpsk_shift);
                    rsDualBasis_ = dual_basis;
                    diffDecode_ = diff_decode;

                    if (constellation == "bpsk")
                    {
                        is_bpsk = true;
                        bpskLink = std::make_unique<nadirstation::ccsds::BpskLinkDecoder>();
                        bpskLink->setRsDualBasis(dual_basis);
                        bpskLink->setDiffDecode(diff_decode);
                        bpskLink->setRescueEnabled(rescue);
                        bpskLink->setRescueBudget(rescue_budget);
                        if (rescue_threads > 0)
                            bpskLink->setRescueThreads(rescue_threads);
                        bpskLink->setMissLimit(miss_limit);
                        bpskLink->setViterbiBerParams(ber_threshold, outsync_after);
                        if (period > 0)
                        {
                            bpskLink->setPairSlipEnabled(false);
                            bpskPunctPeriod_ = period;
                            bpskExpander_.setPeriod(period);
                        }
                        return 1;
                    }
                    if (constellation == "qpsk" || constellation == "oqpsk")
                    {
                        is_bpsk = false;
                        is_qpsk = true;
                        qlink = std::make_unique<nadirstation::ccsds::QpskLinkDecoder>();
                        qlink->setOffsetPairing(offsetPairing_);
                        qlink->setRsDualBasis(dual_basis);
                        qlink->setDiffDecode(diff_decode);
                        qlink->setRescueEnabled(rescue);
                        qlink->setRescueBudget(rescue_budget);
                        if (rescue_threads > 0)
                            qlink->setRescueThreads(rescue_threads);
                        qlink->setMissLimit(miss_limit);
                        qlink->setViterbiBerParams(ber_threshold, outsync_after);
                        qlink->setSoftScale(1.12f); // see BPSK scale note above: SatDump QPSK int8 RMS 70.7 -> ~79
                        if (conv_rate == "3/4")
                        {
                            qlink->setPunctured34(true); // NadirStation's MetOp mapping order
                            qpskLegacy34_ = true;
                            qpskPeriod_ = 4;             // probe also tries the generic 3/4 pattern
                        }
                        else if (period > 0)
                        {
                            qlink->setPuncturedPeriod(period);
                            qpskPeriod_ = period;
                        }
                        return 1;
                    }
                    return 0;
                }

                // Initial alignment probe: decode a few CADUs of the first input with every mapping/puncture alignment using a throwaway decoder (rescue off) and keep the one with the most frame-...
                int scoreForBpsk(int h, const std::vector<float> &in, int use)
                {
                    nadirstation::ccsds::BpskLinkDecoder t;
                    t.setPairSlipEnabled(false);
                    t.setRsDualBasis(rsDualBasis_);
                    t.setDiffDecode(diffDecode_);
                    t.setRescueEnabled(false);
                    std::vector<float> pairs;
                    bpskExpander_.expand(h % bpskPunctPeriod_, in.data(), use, pairs);
                    if (h >= bpskPunctPeriod_)
                        pairs.insert(pairs.begin(), 0.0f);
                    int score = 0;
                    const std::size_t chunk = 16384;
                    for (std::size_t off = 0; off < pairs.size(); off += chunk)
                    {
                        std::vector<float> c(pairs.begin() + off, pairs.begin() + std::min(pairs.size(), off + chunk));
                        t.feedSoftBits(c, false);
                        for (auto &cadu : t.takeCadus())
                        {
                            if (cadu.syncFound)
                                score += 1;
                            if (cadu.rsOk)
                                score += 4;
                        }
                    }
                    return score;
                }

                int scoreForQpsk(bool legacy, int period, int h, const std::vector<std::complex<float>> &syms)
                {
                    nadirstation::ccsds::QpskLinkDecoder t;
                    t.setOffsetPairing(offsetPairing_);
                    t.setRsDualBasis(rsDualBasis_);
                    t.setDiffDecode(diffDecode_);
                    t.setRescueEnabled(false);
                    t.setSoftScale(1.12f);
                    if (legacy)
                        t.setPunctured34(true);
                    else
                        t.setPuncturedPeriod(period);
                    t.setHypothesis(h);
                    int score = 0;
                    const std::size_t chunk = 8192;
                    for (std::size_t off = 0; off < syms.size(); off += chunk)
                    {
                        std::vector<std::complex<float>> c(syms.begin() + off, syms.begin() + std::min(syms.size(), off + chunk));
                        t.feedSymbols(c);
                        for (auto &cadu : t.takeCadus())
                        {
                            if (cadu.syncFound)
                                score += 1;
                            if (cadu.rsOk)
                                score += 4;
                        }
                    }
                    return score;
                }

                void runProbe()
                {
                    probeDone_ = true;
                    if (pending_.empty())
                        return;
                    if (is_bpsk)
                    {
                        if (bpskPunctPeriod_ == 0)
                            return;
                        const std::size_t use = (pending_.size() / std::size_t(bpskPunctPeriod_)) * std::size_t(bpskPunctPeriod_);
                        if (use < std::size_t(bpskPunctPeriod_) * 16)
                            return;
                        std::vector<float> in(use);
                        for (std::size_t i = 0; i < use; ++i)
                            in[i] = float(pending_[i]) * (1.6f / 127.0f);
                        int best = -1, best_score = 0;
                        for (int h = 0; h < 2 * bpskPunctPeriod_; ++h)
                        {
                            const int s = scoreForBpsk(h, in, int(use));
                            if (s > best_score)
                            {
                                best_score = s;
                                best = h;
                            }
                        }
                        if (best >= 0)
                        {
                            bpskPunctPhase_ = best;
                            bpskPunctLead_ = best >= bpskPunctPeriod_;
                            bpskPunctIn_.clear();
                            bpskSymbolsSinceGood_ = 0;
                            bpskGoodBefore_ = bpskLink->stats().cadusWithGoodRs + bpskLink->stats().cadusWithSync;
                            bpskLink->restartStream();
                        }
                    }
                    else if (is_qpsk)
                    {
                        if (!qpskLegacy34_ && qpskPeriod_ == 0)
                            return;
                        const std::size_t nsym = pending_.size() / 2;
                        if (nsym < 64)
                            return;
                        std::vector<std::complex<float>> syms(nsym);
                        for (std::size_t i = 0; i < nsym; ++i)
                            syms[i] = {float(pending_[2 * i]) * (1.0f / 127.0f), float(pending_[2 * i + 1]) * (1.0f / 127.0f)};
                        int best = -1, best_score = 0;
                        bool best_legacy = qpskLegacy34_;
                        const int mapCount = offsetPairing_ ? 8 : 4;
                        auto consider = [&](bool legacy, int period, int h) {
                            const int s = scoreForQpsk(legacy, period, h, syms);
                            if (s > best_score)
                            {
                                best_score = s;
                                best = h;
                                best_legacy = legacy;
                            }
                        };
                        if (qpskLegacy34_)
                        {
                            for (int h = 0; h < mapCount * 4; ++h)
                                consider(true, qpskPeriod_, h);
                            for (int h = 0; h < mapCount * 2 * qpskPeriod_; ++h)
                                consider(false, qpskPeriod_, h);
                        }
                        else
                        {
                            for (int h = 0; h < mapCount * 2 * qpskPeriod_; ++h)
                                consider(false, qpskPeriod_, h);
                        }
                        if (best >= 0)
                        {
                            if (best_legacy)
                                qlink->setPunctured34(true);
                            else
                            {
                                qlink->setPuncturedPeriod(qpskPeriod_);
                                qpskLegacy34_ = false;
                            }
                            qlink->setHypothesis(best);
                        }
                    }
                }

                // Accumulate soft bytes and feed the decoder in batches covering at least two frames.
                static constexpr std::size_t kBatchSoftBytes = 81920;   // ~5 CADUs (1 CADU = 16384 soft bytes)
                std::vector<int8_t> pending_;

                void feedBatch(const int8_t *soft, int nbytes, std::vector<nadirstation::ccsds::Cadu> &out)
                {
                    if (nbytes <= 0)
                        return;
                    if (is_bpsk)
                    {
                        if (bpskPunctPeriod_ == 0)
                        {
                            std::vector<float> f(static_cast<std::size_t>(nbytes));
                            for (int i = 0; i < nbytes; ++i)
                                // Match NadirStation's soft scale (its demod symbols have mean |Re|=1, fed at 0.5x); the rescue's BCJR gain (0.05) is calibrated for that scale, so scale the SatDump int8 stream (...
                                f[std::size_t(i)] = float(soft[i]) * (1.6f / 127.0f);
                            bpskLink->feedSoftBits(f, false);
                        }
                        else
                        {
                            const std::size_t old = bpskPunctIn_.size();
                            bpskPunctIn_.resize(old + std::size_t(nbytes));
                            for (int i = 0; i < nbytes; ++i)
                                bpskPunctIn_[old + std::size_t(i)] = float(soft[i]) * (1.6f / 127.0f);
                            std::vector<float> pairs;
                            const int consumed = bpskExpander_.expand(bpskPunctPhase_ % bpskPunctPeriod_, bpskPunctIn_.data(), int(bpskPunctIn_.size()), pairs);
                            if (consumed > 0)
                                bpskPunctIn_.erase(bpskPunctIn_.begin(), bpskPunctIn_.begin() + consumed);
                            if (!pairs.empty())
                            {
                                if (bpskPunctLead_)
                                {
                                    pairs.insert(pairs.begin(), 0.0f);
                                    bpskPunctLead_ = false;
                                }
                                bpskLink->feedSoftBits(pairs, false);
                            }

                            // Cycle the puncture phase when no frame marker or RS-valid frame appears.
                            const std::size_t good = bpskLink->stats().cadusWithGoodRs + bpskLink->stats().cadusWithSync;
                            if (good != bpskGoodBefore_)
                            {
                                bpskGoodBefore_ = good;
                                bpskSymbolsSinceGood_ = 0;
                                bpskEverLocked_ = true;
                            }
                            else
                            {
                                bpskSymbolsSinceGood_ += std::size_t(nbytes);
                                const std::size_t limit = bpskEverLocked_ ? std::size_t(250000) : 6 * samplesPerCadu_;
                                if (bpskSymbolsSinceGood_ > limit)
                                {
                                    bpskSymbolsSinceGood_ = 0;
                                    bpskEverLocked_ = false;
                                    bpskPunctPhase_ = (bpskPunctPhase_ + 1) % (2 * bpskPunctPeriod_);
                                    bpskPunctLead_ = bpskPunctPhase_ >= bpskPunctPeriod_;
                                    bpskPunctIn_.clear();
                                    bpskLink->restartStream();
                                }
                            }
                        }
                        auto v = bpskLink->takeCadus();
                        for (auto &c : v)
                            out.push_back(std::move(c));
                    }
                    else
                    {
                        const int nsym = nbytes / 2;
                        std::vector<std::complex<float>> syms(static_cast<std::size_t>(nsym));
                        for (int i = 0; i < nsym; ++i)
                            syms[std::size_t(i)] = {float(soft[2 * i]) * (1.0f / 127.0f),
                                                    float(soft[2 * i + 1]) * (1.0f / 127.0f)};
                        qlink->feedSymbols(syms);
                        auto v = qlink->takeCadus();
                        for (auto &c : v)
                            out.push_back(std::move(c));
                    }
                }

                // Feed one block of int8 soft symbols (BPSK: 1 byte/symbol; QPSK/OQPSK: I,Q pairs), scaled as produced by PSKDemodModule, and append any completed frames.
                void feed(const int8_t *soft, int nbytes, std::vector<nadirstation::ccsds::Cadu> &out)
                {
                    if (nbytes <= 0)
                        return;
                    pending_.insert(pending_.end(), soft, soft + nbytes);
                    if (!probeDone_ && pending_.size() >= probeBytes_)
                        runProbe();
                    if (pending_.size() < kBatchSoftBytes)
                        return;
                    std::size_t usable = pending_.size();
                    if (!is_bpsk && (usable & 1))
                        --usable;
                    feedBatch(pending_.data(), int(usable), out);
                    if (usable == pending_.size())
                        pending_.clear();
                    else
                        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(usable));
                }

                void flush(std::vector<nadirstation::ccsds::Cadu> &out)
                {
                    if (!probeDone_)
                        runProbe();
                    if (!pending_.empty())
                    {
                        std::size_t usable = pending_.size();
                        if (!is_bpsk && (usable & 1))
                            --usable;
                        feedBatch(pending_.data(), int(usable), out);
                        pending_.clear();
                    }
                    if (is_bpsk)
                    {
                        bpskLink->flushDecoder();
                        auto v = bpskLink->takeCadus();
                        for (auto &c : v)
                            out.push_back(std::move(c));
                    }
                }

                const nadirstation::ccsds::DecodeStats &stats() const { return is_bpsk ? bpskLink->stats() : qlink->stats(); }
                bool frameLocked() const { return is_bpsk ? bpskLink->frameLocked() : qlink->frameLocked(); }
                float viterbiBer() const { return is_bpsk ? bpskLink->viterbiBer() : qlink->viterbiBer(); }
                bool viterbiLocked() const { return is_bpsk ? bpskLink->viterbiLocked() : qlink->viterbiLocked(); }
            };

            CCSDSConvConcatDecoderModule::CCSDSConvConcatDecoderModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
                : base::FileStreamToFileStreamModule(input_file, output_file_hint, parameters), is_ccsds(parameters.count("ccsds") > 0 ? parameters["ccsds"].get<bool>() : true),

                  d_constellation_str(parameters["constellation"].get<std::string>()),

                  d_iq_invert(parameters.count("iq_invert") > 0 ? parameters["iq_invert"].get<bool>() : false), d_cadu_size(parameters["cadu_size"].get<int>()),
                  d_cadu_bytes(ceil(d_cadu_size / 8.0)), // If we can't use complete bytes, add one and padding
                  d_buffer_size(std::max<int>(d_cadu_size, 8192)),

                  d_viterbi_outsync_after(parameters["viterbi_outsync_after"].get<int>()), d_viterbi_ber_threasold(parameters["viterbi_ber_thresold"].get<float>()),

                  d_deframer_nosync_timeout(parameters.count("deframer_nosync_timeout") > 0 ? parameters["deframer_nosync_timeout"].get<double>() : 0.0),

                  d_diff_decode(parameters.count("nrzm") > 0 ? parameters["nrzm"].get<bool>() : false),

                  d_derand(parameters.count("derandomize") > 0 ? parameters["derandomize"].get<bool>() : true),
                  d_derand_long_poly(parameters.count("long_poly") > 0 ? parameters["long_poly"].get<bool>() : false),
                  d_derand_after_rs(parameters.count("derand_after_rs") > 0 ? parameters["derand_after_rs"].get<bool>() : false),
                  d_derand_from(parameters.count("derand_start") > 0 ? parameters["derand_start"].get<int>() : 4),

                  d_conv_type(parameters.count("conv_rate") > 0 ? parameters["conv_rate"].get<std::string>() : "1/2"),

                  d_rs_interleaving_depth(parameters["rs_i"].get<int>()), d_rs_fill_bytes(parameters.count("rs_fill_bytes") > 0 ? parameters["rs_fill_bytes"].get<int>() : -1),
                  d_rs_dualbasis(parameters.count("rs_dualbasis") > 0 ? parameters["rs_dualbasis"].get<bool>() : true),
                  d_rs_type(parameters.count("rs_type") > 0 ? parameters["rs_type"].get<std::string>() : "none"),
                  d_rs_usecheck(parameters.count("rs_usecheck") > 0 ? parameters["rs_usecheck"].get<bool>() : false),

                  d_oqpsk_shift(parameters.count("oqpsk_shift") > 0 ? parameters["oqpsk_shift"].get<bool>()
                                                                   : (parameters["constellation"].get<std::string>() == "oqpsk"))
            {
                if (d_rs_interleaving_depth > 10)
                    throw satdump_exception("CCSDS Concatenated Decoder : rs_i must be <= 10!");

                if (parameters.count("decoder_engine") > 0 && parameters["decoder_engine"].get<std::string>() == "nadir")
                {
                    const std::string cs = parameters["constellation"].get<std::string>();
                    const std::string conv = parameters.count("conv_rate") > 0 ? parameters["conv_rate"].get<std::string>() : "1/2";
                    const std::string rtype = parameters.count("rs_type") > 0 ? parameters["rs_type"].get<std::string>() : "none";
                    const bool supported = is_ccsds &&
                                           (cs == "bpsk" || cs == "qpsk" || cs == "oqpsk") &&
                                           d_cadu_size == 8192 && d_rs_interleaving_depth == 4 && rtype == "rs223" &&
                                           d_rs_fill_bytes == -1 &&
                                           d_derand && !d_derand_long_poly && !d_derand_after_rs && d_derand_from == 4 &&
                                           !d_iq_invert &&
                                           (conv == "1/2" || conv == "2/3" || conv == "3/4" || conv == "5/6" || conv == "7/8") &&
                                           parameters.count("asm") == 0;
                    if (supported)
                    {
                        if (parameters.count("rescue_enabled") > 0)
                            d_nadir_rescue = parameters["rescue_enabled"].get<bool>();
                        if (parameters.count("rescue_budget") > 0)
                            d_nadir_rescue_budget = parameters["rescue_budget"].get<double>();
                        if (parameters.count("rescue_threads") > 0)
                            d_nadir_rescue_threads = parameters["rescue_threads"].get<int>();
                        if (parameters.count("miss_limit") > 0)
                            d_nadir_miss_limit = parameters["miss_limit"].get<int>();
                        nadir_engine = std::make_unique<NadirCcsdsEngine>();
                        if (nadir_engine->init(cs, conv, d_oqpsk_shift, d_nadir_rescue, d_nadir_rescue_budget,
                                               d_nadir_rescue_threads, d_nadir_miss_limit,
                                               d_viterbi_ber_threasold, d_viterbi_outsync_after,
                                               d_rs_dualbasis, d_diff_decode))
                        {
                            d_nadir_decoder = true;
                            logger->info("CCSDS Concatenated Decoder : using NadirStation decoder engine (%s r=%s, rescue %s)",
                                         cs.c_str(), conv.c_str(), d_nadir_rescue ? "on" : "off");
                        }
                        else
                            nadir_engine.reset();
                    }
                    if (!d_nadir_decoder)
                        logger->warn("CCSDS Concatenated Decoder : decoder_engine \"nadir\" does not support this configuration; using the standard decoder");
                }

                d_bpsk_90 = false;
                d_oqpsk_mode = false;

                // Get constellation
                if (d_constellation_str == "bpsk")
                {
                    d_constellation = dsp::BPSK;
                    d_bpsk_90 = false;
                }
                else if (d_constellation_str == "bpsk_90")
                {
                    d_constellation = dsp::BPSK;
                    d_bpsk_90 = true;
                }
                else if (d_constellation_str == "qpsk")
                    d_constellation = dsp::QPSK;
                else if (d_constellation_str == "oqpsk")
                {
                    d_constellation = dsp::QPSK;
                    d_oqpsk_mode = true;
                }
                else if (d_constellation_str == "8psk")
                {
                    d_constellation = dsp::PSK8;
                }
                else if (d_constellation_str == "16apsk")
                {
                    d_constellation = dsp::APSK16;
                }
                else
                    throw satdump_exception("CCSDS Concatenated 1/2 Decoder : invalid constellation type!");

                std::vector<phase_t> d_phases;

                d_is_higher_order = (d_constellation == dsp::PSK8 || d_constellation == dsp::APSK16);

                // Init MER estimator with correct order
                {
                    int mer_order = 4; // default QPSK
                    if (d_constellation == dsp::BPSK)
                        mer_order = 2;
                    else if (d_constellation == dsp::PSK8)
                        mer_order = 8;
                    mer_estimator = EVMSNREstimator(mer_order, 0.001f);
                }

                if (d_is_higher_order)
                {
                    d_constellation_obj = std::make_unique<dsp::constellation_t>(d_constellation);
                    // 8PSK -> 3 bits, 16APSK -> 4 bits. Viterbi expects bits. We need temp buffer for bits.
                    temp_soft_buffer = new int8_t[d_buffer_size * 2]; // Enough space
                    d_current_phase = 0;
                    if (d_constellation == dsp::PSK8)
                        // Costas locks on the 22.5+k*45 lattice, so step 22.5 deg.
                        d_num_phases = 16;
                    else
                        d_num_phases = 4;
                    
                    // We only tell Viterbi to check PHASE_0, we'll do the phase search manually.
                    d_phases = {PHASE_0};
                }
                else
                {
                    temp_soft_buffer = nullptr;
                    // Get phases for the viterbi decoder to check
                    if (d_constellation == dsp::BPSK && !d_bpsk_90)
                        d_phases = {PHASE_0};
                    else if (d_constellation == dsp::BPSK && d_bpsk_90)
                        d_phases = {PHASE_90};
                    else if (d_constellation == dsp::QPSK)
                        d_phases = {PHASE_0, PHASE_90};
                }

                // Parse RS
                reedsolomon::RS_TYPE rstype = reedsolomon::RS223;
                if (d_rs_interleaving_depth != 0)
                {
                    if (d_rs_type == "rs223")
                        rstype = reedsolomon::RS223;
                    else if (d_rs_type == "rs239")
                        rstype = reedsolomon::RS239;
                    else
                        throw satdump_exception("CCSDS Concatenated 1/2 Decoder : invalid Reed-Solomon type!");
                }

                // Parse sync marker if set
                uint32_t asm_sync = 0x1acffc1d;
                if (parameters.count("asm") > 0)
                    asm_sync = std::stoul(parameters["asm"].get<std::string>(), nullptr, 16);

                // Build viterbi decoder pool. conv_rate "auto" creates all 5 rate slots in parallel; a specific rate ("1/2" etc.) creates a single slot (zero overhead vs old code).
                auto makeSlot = [&](vitrate_t rate, const char *sname) -> ViterbiSlot {
                    ViterbiSlot s;
                    s.rate = rate;
                    s.name = sname;
                    // Store params so reinit() can recreate the object with a clean trellis
                    s.ber_threshold = d_viterbi_ber_threasold;
                    s.outsync_after = d_viterbi_outsync_after;
                    // bits_per_sym inputs per symbol, so size the Viterbi for that.
                    s.buffer_size   = d_is_higher_order
                                          ? (d_buffer_size / 2) * d_constellation_obj->getBitsCnt()
                                          : d_buffer_size;
                    s.phases        = d_phases;
                    s.oqpsk_mode    = d_oqpsk_mode;
                    if (rate == PUNCRATE_1_2)
                        s.v12 = std::make_shared<viterbi::Viterbi1_2>(d_viterbi_ber_threasold, d_viterbi_outsync_after, s.buffer_size, d_phases, d_oqpsk_mode);
                    else if (rate == PUNCRATE_2_3)
                        s.vp = std::make_shared<viterbi::Viterbi_Depunc>(std::make_shared<viterbi::puncturing::Depunc23>(), d_viterbi_ber_threasold, d_viterbi_outsync_after, s.buffer_size, d_phases, d_oqpsk_mode);
                    else if (rate == PUNCRATE_3_4)
                        s.vp = std::make_shared<viterbi::Viterbi_Depunc>(std::make_shared<viterbi::puncturing::Depunc34>(), d_viterbi_ber_threasold, d_viterbi_outsync_after, s.buffer_size, d_phases, d_oqpsk_mode);
                    else if (rate == PUNCRATE_5_6)
                        s.vp = std::make_shared<viterbi::Viterbi_Depunc>(std::make_shared<viterbi::puncturing::Depunc56>(), d_viterbi_ber_threasold, d_viterbi_outsync_after, s.buffer_size, d_phases, d_oqpsk_mode);
                    else if (rate == PUNCRATE_7_8)
                        s.vp = std::make_shared<viterbi::Viterbi_Depunc>(std::make_shared<viterbi::puncturing::Depunc78>(), d_viterbi_ber_threasold, d_viterbi_outsync_after, s.buffer_size, d_phases, d_oqpsk_mode);
                    s.out = new uint8_t[s.buffer_size * 8];
                    return s;
                };

                if (d_conv_type == "auto")
                {
                    d_auto_rate = true;
                    d_rate_pool.push_back(makeSlot(PUNCRATE_1_2, "1/2"));
                    d_rate_pool.push_back(makeSlot(PUNCRATE_2_3, "2/3"));
                    d_rate_pool.push_back(makeSlot(PUNCRATE_3_4, "3/4"));
                    d_rate_pool.push_back(makeSlot(PUNCRATE_5_6, "5/6"));
                    d_rate_pool.push_back(makeSlot(PUNCRATE_7_8, "7/8"));
                }
                else
                {
                    d_auto_rate = false;
                    vitrate_t rate;
                    const char *rname;
                    if (d_conv_type == "1/2")      { rate = PUNCRATE_1_2; rname = "1/2"; }
                    else if (d_conv_type == "2/3") { rate = PUNCRATE_2_3; rname = "2/3"; }
                    else if (d_conv_type == "3/4") { rate = PUNCRATE_3_4; rname = "3/4"; }
                    else if (d_conv_type == "5/6") { rate = PUNCRATE_5_6; rname = "5/6"; }
                    else if (d_conv_type == "7/8") { rate = PUNCRATE_7_8; rname = "7/8"; }
                    else throw satdump_exception("CCSDS Concatenated Decoder : invalid conv_rate!");
                    d_rate_pool.push_back(makeSlot(rate, rname));
                }

                soft_buffer = new int8_t[d_buffer_size];
                frame_buffer = new uint8_t[d_buffer_size * 8]; // Larger by safety

                // Mirror the rate pool for the shifted pairing.
                if (d_oqpsk_shift)
                {
                    for (size_t i = 0; i < d_rate_pool.size(); i++)
                        d_shift_pool.push_back(makeSlot(d_rate_pool[i].rate, d_rate_pool[i].name.c_str()));

                    viterbi_out_shift = d_shift_pool[0].out;
                    soft_buffer_shift = new int8_t[d_buffer_size];
                    frame_buffer_shift = new uint8_t[d_buffer_size * 8];
                }

                d_active_rate_idx = 0;
                viterbi_rate_str  = d_rate_pool[0].name;
                viterbi_out       = d_rate_pool[0].out;

                deframer = std::make_shared<deframing::BPSK_CCSDS_Deframer>(d_cadu_size, asm_sync);
                if (d_oqpsk_shift)
                    deframer_shift = std::make_shared<deframing::BPSK_CCSDS_Deframer>(d_cadu_size, asm_sync);
                if (d_rs_interleaving_depth != 0)
                    reed_solomon = std::make_shared<reedsolomon::ReedSolomon>(rstype, d_rs_fill_bytes);

                if (d_cadu_size % 8 != 0) // If this is not a perfect byte length match, pad the frames
                {
                    deframer->CADU_PADDING = d_cadu_size % 8;
                    if (deframer_shift)
                        deframer_shift->CADU_PADDING = d_cadu_size % 8;
                    logger->info("Frames will be padded!");
                }

                fsfsm_file_ext = is_ccsds ? ".cadu" : ".frm";
            }

            CCSDSConvConcatDecoderModule::~CCSDSConvConcatDecoderModule()
            {
                for (auto &slot : d_rate_pool)
                    delete[] slot.out; // viterbi_out is a non-owning alias; slots own their buffers
                for (auto &slot : d_shift_pool)
                    delete[] slot.out;
                delete[] soft_buffer;
                delete[] frame_buffer;
                delete[] soft_buffer_shift;
                delete[] frame_buffer_shift;
                if (temp_soft_buffer != nullptr)
                    delete[] temp_soft_buffer;
            }

            void CCSDSConvConcatDecoderModule::process()
            {
                if (d_nadir_decoder)
                {
                    processNadir();
                    return;
                }
                diff::NRZMDiff diff;
                diff::NRZMDiff diff_shift;
                // Measured at the TOP of each iteration so elapsed reflects real wall-clock time between buffer reads, not decode time.
                auto d_last_buffer_time = std::chrono::steady_clock::now();

                while (should_run())
                {
                    const int rx_bytes = d_is_higher_order ? (d_buffer_size & ~1) : d_buffer_size;
                    read_data((uint8_t *)soft_buffer, rx_bytes);

                    if (d_bpsk_90 || d_iq_invert) // Symbols are swapped for some Q/BPSK sats
                        rotate_soft((int8_t *)soft_buffer, d_buffer_size, PHASE_0, true);

                    // Shifted pairing: I delayed by one symbol, built before the slots rotate soft_buffer.
                    if (d_oqpsk_shift)
                    {
                        for (int i = 0; i < d_buffer_size / 2; i++)
                        {
                            int8_t cur_i = soft_buffer[i * 2];
                            soft_buffer_shift[i * 2]     = last_shift_i;
                            last_shift_i                 = cur_i;
                            soft_buffer_shift[i * 2 + 1] = soft_buffer[i * 2 + 1];
                        }
                    }

                    // Run all viterbi decoders in the pool (1 slot for fixed rate, 5 for auto)
                    if (!d_is_higher_order)
                    {
                        for (auto &slot : d_rate_pool)
                            slot.work((int8_t *)soft_buffer, d_buffer_size);
                        for (auto &slot : d_shift_pool)
                            slot.work((int8_t *)soft_buffer_shift, d_buffer_size);
                    }
                    else
                    {
                        bool any_synced = false;
                        for (auto &slot : d_rate_pool)
                        {
                            if (slot.getState() != 0)
                            {
                                any_synced = true;
                                break;
                            }
                        }

                        if (!any_synced)
                        {
                            for (int p = 0; p < d_num_phases; p++)
                            {
                                int temp_bits_len = 0;
                                float phase = p * (2.0f * M_PI / (float)d_num_phases);
                                float s_p = sin(phase);
                                float c_p = cos(phase);
                                int bits_per_sym = d_constellation_obj->getBitsCnt();

                                for (int i = 0; i < d_buffer_size / 2; i++)
                                {
                                    int8_t r = soft_buffer[i * 2];
                                    int8_t c = soft_buffer[i * 2 + 1];
                                    // Map RMS 100 to radius 1.
                                    complex_t rot(((float)r * c_p - (float)c * s_p) * 0.01f,
                                                  ((float)c * c_p + (float)r * s_p) * 0.01f);
                                    int8_t *db = &temp_soft_buffer[i * bits_per_sym];
                                    d_constellation_obj->demod_soft_lut(rot, db);
                                }
                                temp_bits_len = (d_buffer_size / 2) * bits_per_sym;

                                // Try decoding
                                for (auto &slot : d_rate_pool)
                                {
                                    slot.work(temp_soft_buffer, temp_bits_len);
                                    if (slot.getState() != 0)
                                    {
                                        any_synced = true;
                                        break;
                                    }
                                }

                                if (any_synced)
                                {
                                    d_current_phase = p;
                                    break;
                                }
                                else
                                {
                                    for (auto &slot : d_rate_pool)
                                        slot.reset();
                                }
                            }
                        }
                        else
                        {
                            int temp_bits_len = 0;
                            float phase = d_current_phase * (2.0f * M_PI / (float)d_num_phases);
                            float s_p = sin(phase);
                            float c_p = cos(phase);
                            int bits_per_sym = d_constellation_obj->getBitsCnt();

                            for (int i = 0; i < d_buffer_size / 2; i++)
                            {
                                int8_t r = soft_buffer[i * 2];
                                int8_t c = soft_buffer[i * 2 + 1];
                                // Map RMS 100 to radius 1.
                                complex_t rot(((float)r * c_p - (float)c * s_p) * 0.01f,
                                              ((float)c * c_p + (float)r * s_p) * 0.01f);
                                int8_t *db = &temp_soft_buffer[i * bits_per_sym];
                                d_constellation_obj->demod_soft_lut(rot, db);
                            }
                            temp_bits_len = (d_buffer_size / 2) * bits_per_sym;

                            for (auto &slot : d_rate_pool)
                                slot.work(temp_soft_buffer, temp_bits_len);
                        }
                    }

                    // Rate selection - Option A (hysteresis): Keep the active slot while it stays locked. Only switch when it drops lock; pick lowest-BER locked alternative.
                    if (d_auto_rate && d_rate_pool[d_active_rate_idx].getState() == 0)
                    {
                        int best_idx  = -1;
                        float best_ber = 999.0f;
                        for (int i = 0; i < (int)d_rate_pool.size(); i++)
                        {
                            if (d_rate_pool[i].getState() != 0)
                            {
                                float b = d_rate_pool[i].ber();
                                if (b < best_ber) { best_ber = b; best_idx = i; }
                            }
                        }
                        if (best_idx >= 0)
                        {
                            logger->info("Puncture rate switch: %s -> %s",
                                         d_rate_pool[d_active_rate_idx].name.c_str(),
                                         d_rate_pool[best_idx].name.c_str());
                            d_active_rate_idx = best_idx;
                        }
                    }

                    // Update active-slot aliases used by the rest of the loop. Cache ber()/getState() to avoid calling virtual dispatch twice.
                    {
                        ViterbiSlot &active_slot = d_rate_pool[d_active_rate_idx];
                        int vitout_cur       = active_slot.last_vitout;
                        uint8_t *vout_cur    = active_slot.out;
                        float    ber_cur     = active_slot.ber();
                        int      state_cur   = active_slot.getState();

                        viterbi_out      = vout_cur;
                        viterbi_ber      = ber_cur;
                        viterbi_lock     = state_cur;
                        // Only copy string when the active slot actually changed
                        if (viterbi_rate_str != active_slot.name)
                            viterbi_rate_str = active_slot.name;

                        viterbi_out_shift = nullptr;
                        int vitout_shift = 0;
                        viterbi_shift_lock = 0;
                        if (d_oqpsk_shift)
                        {
                            int best = -1;
                            float best_ber = 999.0f;
                            for (int i = 0; i < (int)d_shift_pool.size(); i++)
                                if (d_shift_pool[i].getState() != 0 && d_shift_pool[i].ber() < best_ber)
                                {
                                    best_ber = d_shift_pool[i].ber();
                                    best = i;
                                }
                            if (best < 0)
                                best = 0; // unlocked, keep the deframer in step

                            viterbi_out_shift = d_shift_pool[best].out;
                            vitout_shift      = d_shift_pool[best].last_vitout;
                            viterbi_shift_ber = d_shift_pool[best].ber();
                            viterbi_shift_lock = d_shift_pool[best].getState();
                        }

                        // Update MER when Viterbi is locked.
                        if (state_cur != 0)
                        {
                            // soft_buffer is int8_t I/Q pairs, scale to float [-1, 1]
                            int n_syms = d_buffer_size / 2; // pairs for QPSK; BPSK half of that but EVM handles it
                            if (d_constellation == dsp::BPSK)
                                n_syms = d_buffer_size;
                            // Reinterpret as complex_t* - int8_t pairs match layout when scaled We need float, so build a small float complex view
                            static thread_local std::vector<complex_t> mer_buf;
                            if ((int)mer_buf.size() < n_syms)
                                mer_buf.resize(n_syms);
                            if (d_constellation == dsp::BPSK)
                            {
                                for (int i = 0; i < n_syms; i++)
                                    mer_buf[i] = complex_t(soft_buffer[i] / 127.0f, 0.0f);
                            }
                            else
                            {
                                for (int i = 0; i < n_syms; i++)
                                    mer_buf[i] = complex_t(soft_buffer[i * 2] / 127.0f, soft_buffer[i * 2 + 1] / 127.0f);
                            }
                            mer_estimator.update(mer_buf.data(), n_syms);
                            mer_db = mer_estimator.snr();
                            if (mer_db > peak_mer)
                                peak_mer = mer_db;
                            avg_mer = avg_mer * 0.99f + mer_db * 0.01f;
                        }

                        if (d_diff_decode) // Diff decoding if required
                        {
                            diff.decode_bits(viterbi_out, vitout_cur);
                            if (d_oqpsk_shift)
                                diff_shift.decode_bits(viterbi_out_shift, vitout_shift);
                        }

                        // Second deframer on the shifted pairing; whichever is locked wins.
                        int frames = deframer->work(viterbi_out, vitout_cur, frame_buffer);
                        int frames_shift = 0;
                        uint8_t *frames_buf = frame_buffer;
                        int frames_count = frames;
                        d_shift_selected = false;
                        if (d_oqpsk_shift)
                        {
                            frames_shift = deframer_shift->work(viterbi_out_shift, vitout_shift, frame_buffer_shift);
                            const bool main_synced  = deframer->getState() == deframer->STATE_SYNCED;
                            const bool shift_synced = deframer_shift->getState() == deframer_shift->STATE_SYNCED;
                            if (shift_synced && !main_synced)
                            {
                                frames_buf = frame_buffer_shift;
                                frames_count = frames_shift;
                                d_shift_selected = true;
                            }
                            else if (!main_synced && frames_shift > frames)
                            {
                                frames_buf = frame_buffer_shift;
                                frames_count = frames_shift;
                                d_shift_selected = true;
                            }
                        }

                        // Deframer nosync timeout with exponential backoff.
                        if (d_deframer_nosync_timeout > 0.0)
                        {
                            auto now = std::chrono::steady_clock::now();
                            double elapsed = std::chrono::duration<double>(now - d_last_buffer_time).count();
                            d_last_buffer_time = now;

                            bool deframer_synced = deframer->getState() == deframer->STATE_SYNCED;

                            if (deframer_synced)
                            {
                                // Deframer reached lock - clear everything
                                d_deframer_nosync_timer      = 0;
                                d_deframer_nosync_reset_count = 0;
                            }
                            else
                            {
                                // Count time only while viterbi has a lock. Timer may be negative (in cooldown); we still advance it so it naturally climbs toward 0 and then toward the threshold.
                                if (state_cur != 0)
                                    d_deframer_nosync_timer += elapsed;

                                if (d_deframer_nosync_timer >= d_deframer_nosync_timeout)
                                {
                                    d_deframer_nosync_reset_count++;
                                    // Cooldown = timeout x clamped power-of-two backoff (max 8x)
                                    int backoff_mult = 1 << std::min(d_deframer_nosync_reset_count - 1, 3); // 1, 2, 4, 8
                                    double cooldown  = d_deframer_nosync_timeout * backoff_mult;

                                    logger->warn("Deframer failed to sync for %.1f s - forcing outsync (attempt %d, cooldown %.1f s)",
                                                 d_deframer_nosync_timeout, d_deframer_nosync_reset_count, cooldown);

                                    // Hard reset: recreate decoder objects from scratch so all trellis path metrics and survivor paths are zeroed - this prevents re-convergence to the same wrong path that caused the...
                                    for (auto &slot : d_rate_pool)
                                        slot.reinit();
                                    for (auto &slot : d_shift_pool)
                                        slot.reinit();
                                    d_active_rate_idx = 0;
                                    deframer->reset();
                                    if (deframer_shift)
                                        deframer_shift->reset();
                                    viterbi_lock = d_rate_pool[0].getState();
                                    viterbi_shift_lock = 0;

                                    mer_db = 0;
                                    avg_mer = 0;
                                    mer_estimator.reset();

                                    // Pre-charge the timer with a negative cooldown debt. The next reset cannot fire until the timer has climbed through the entire cooldown and then the full timeout period.
                                    d_deframer_nosync_timer = -cooldown;
                                }
                            }
                        }


                        for (int i = 0; i < frames_count; i++)
                        {
                            uint8_t *cadu = &frames_buf[i * d_cadu_bytes];

                            if (d_derand && !d_derand_after_rs) // Derand if required, before RS
                            {
                                if (d_derand_long_poly)
                                    derand_ccsds17(&cadu[d_derand_from], d_cadu_bytes - d_derand_from);
                                else
                                    derand_ccsds(&cadu[d_derand_from], d_cadu_bytes - d_derand_from);
                            }

                            if (d_rs_interleaving_depth != 0) // RS Correction
                                reed_solomon->decode_interlaved(&cadu[4], d_rs_dualbasis, d_rs_interleaving_depth, errors);

                            bool valid = true;
                            for (int j = 0; j < d_rs_interleaving_depth; j++)
                                if (errors[j] == -1)
                                    valid = false;

                            if (d_derand && d_derand_after_rs) // Derand if required, after RS
                            {
                                if (d_derand_long_poly)
                                    derand_ccsds17(&cadu[d_derand_from], d_cadu_bytes - d_derand_from);
                                else
                                    derand_ccsds(&cadu[d_derand_from], d_cadu_bytes - d_derand_from);
                            }

                            if (!d_rs_usecheck || valid)
                            {
                                // Write it out
                                write_data(cadu, d_cadu_bytes);
                            }
                        }
                    }
                }

                cleanup();
            }

            // Optional path: NadirStation's BpskLinkDecoder (BPSK) or QpskLinkDecoder (QPSK/OQPSK) instead of the SatDump Viterbi/deframer/RS chain.
            void CCSDSConvConcatDecoderModule::processNadir()
            {
                std::vector<nadirstation::ccsds::Cadu> frames;
                std::vector<complex_t> mer_buf;
                while (should_run())
                {
                    const size_t got = read_data((uint8_t *)soft_buffer, size_t(d_buffer_size));
                    if (got == 0)
                        break;
                    {
                        const int n_syms = d_constellation == dsp::BPSK ? int(got) : int(got / 2);
                        if (n_syms > 0)
                        {
                            if (int(mer_buf.size()) < n_syms)
                                mer_buf.resize(std::size_t(n_syms));
                            if (d_constellation == dsp::BPSK)
                                for (int i = 0; i < n_syms; i++)
                                    mer_buf[std::size_t(i)] = complex_t(soft_buffer[i] / 127.0f, 0.0f);
                            else
                                for (int i = 0; i < n_syms; i++)
                                    mer_buf[std::size_t(i)] = complex_t(soft_buffer[i * 2] / 127.0f, soft_buffer[i * 2 + 1] / 127.0f);
                            mer_estimator.update(mer_buf.data(), n_syms);
                            const float m = mer_estimator.snr();
                            if (std::isfinite(m))
                            {
                                mer_db = m;
                                if (m > peak_mer) peak_mer = m;
                                avg_mer = avg_mer * 0.99f + m * 0.01f;
                            }
                        }
                    }
                    frames.clear();
                    nadir_engine->feed(soft_buffer, int(got), frames);
                    for (auto &c : frames)
                    {
                        if (c.bytes.size() != std::size_t(d_cadu_bytes))
                            continue;
                        const bool valid = c.rsOk;
                        if (d_rs_usecheck ? valid : (c.syncFound || valid))
                            write_data(c.bytes.data(), d_cadu_bytes);
                    }
                    viterbi_lock = nadir_engine->viterbiLocked() ? 1 : 0;
                    viterbi_ber = nadir_engine->viterbiBer();
                }
                frames.clear();
                nadir_engine->flush(frames);
                for (auto &c : frames)
                {
                    if (c.bytes.size() != std::size_t(d_cadu_bytes))
                        continue;
                    const bool valid = c.rsOk;
                    if (d_rs_usecheck ? valid : (c.syncFound || valid))
                        write_data(c.bytes.data(), d_cadu_bytes);
                }
                cleanup();
            }

            nlohmann::json CCSDSConvConcatDecoderModule::getModuleStats()
            {
                auto v = satdump::pipeline::base::FileStreamToFileStreamModule::getModuleStats();

                if (d_nadir_decoder && nadir_engine)
                {
                    const bool defLocked = nadir_engine->frameLocked();
                    const bool vitLocked = nadir_engine->viterbiLocked();
                    v["deframer_lock"] = defLocked;
                    v["viterbi_lock"] = vitLocked ? 1 : 0;
                    v["viterbi_ber"] = nadir_engine->viterbiBer();
                    v["mer_db"] = mer_db;
                    v["peak_mer"] = peak_mer;
                    v["avg_mer"] = avg_mer;
                    v["viterbi_rate"] = d_conv_type;
                    v["viterbi_state"] = vitLocked ? "SYNCED" : "NOSYNC";
                    v["deframer_state"] = defLocked ? "SYNCED" : "NOSYNC";
                    v["nadir_decoder"] = true;
                    return v;
                }

                auto state_str = [](const std::shared_ptr<deframing::BPSK_CCSDS_Deframer> &d) -> std::string {
                    return d->getState() == d->STATE_NOSYNC ? "NOSYNC" : (d->getState() == d->STATE_SYNCING ? "SYNCING" : "SYNCED");
                };

                const bool main_vit  = viterbi_lock != 0;
                const bool shift_vit = d_oqpsk_shift && viterbi_shift_lock != 0;
                const bool main_def  = deframer->getState() == deframer->STATE_SYNCED;
                const bool shift_def = d_oqpsk_shift && deframer_shift->getState() == deframer_shift->STATE_SYNCED;

                // Headline fields follow the branch that produced the last output.
                const bool use_shift = d_oqpsk_shift && d_shift_selected;

                v["deframer_lock"] = main_def || shift_def;
                v["viterbi_lock"] = (main_vit || shift_vit) ? 1 : 0;
                v["viterbi_ber"] = use_shift ? viterbi_shift_ber : viterbi_ber;
                v["viterbi_rate"] = viterbi_rate_str;

                if (d_oqpsk_shift)
                {
                    v["oqpsk_shift"] = true;
                    v["oqpsk_shift_active"] = d_shift_selected;
                    v["viterbi_main_lock"] = main_vit ? 1 : 0;
                    v["viterbi_main_ber"] = viterbi_ber;
                    v["viterbi_shift_lock"] = shift_vit ? 1 : 0;
                    v["viterbi_shift_ber"] = viterbi_shift_ber;
                    v["deframer_main_state"] = state_str(deframer);
                    v["deframer_shift_state"] = state_str(deframer_shift);
                }

                if (d_rs_interleaving_depth != 0)
                {
                    int rs_sum = 0;
                    for (int i = 0; i < d_rs_interleaving_depth; i++) rs_sum += errors[i];
                    v["rs_avg"] = rs_sum / d_rs_interleaving_depth;
                }
                v["viterbi_state"] = (main_vit || shift_vit) ? "SYNCED" : "NOSYNC";
                v["deframer_state"] = state_str(use_shift ? deframer_shift : deframer);
                if (main_vit || shift_vit)
                    v["mer_db"] = mer_db;
                return v;
            }

            void CCSDSConvConcatDecoderModule::drawUI(bool window)
            {
                std::string window_title = d_auto_rate
                    ? "CCSDS Auto-Rate Concatenated Decoder"
                    : ("CCSDS r=" + d_rate_pool[0].name + " Concatenated Decoder");
                if (d_oqpsk_shift)
                    window_title += " [OQPSK shift]";
                ImGui::Begin(window_title.c_str(), NULL, window ? 0 : NOWINDOW_FLAGS);

                const bool shift_framed = d_oqpsk_shift && d_shift_selected;
                std::shared_ptr<deframing::BPSK_CCSDS_Deframer> active_deframer = shift_framed ? deframer_shift : deframer;
                const bool any_viterbi_lock = viterbi_lock != 0 || (d_oqpsk_shift && viterbi_shift_lock != 0);
                const bool nadir_locked = d_nadir_decoder && nadir_engine && nadir_engine->frameLocked();
                float &ber = shift_framed ? viterbi_shift_ber : viterbi_ber;

                float avail_x = ImGui::GetContentRegionAvail().x;
                float spacing = ImGui::GetStyle().ItemSpacing.x;
                int num_columns = d_is_streaming_input ? 2 : 3;
                float col_w = (avail_x - spacing * (num_columns - 1)) / num_columns;
                if (col_w < 50.0f * ui_scale) col_w = 50.0f * ui_scale;

                ImGui::Dummy({0, 0}); // Stupid ImGui stuff?

                ImGui::BeginGroup();
                if (!d_is_streaming_input)
                {
                    // Constellation
                    ImDrawList *draw_list = ImGui::GetWindowDrawList();
                    ImVec2 rect_min = ImGui::GetCursorScreenPos();
                    ImVec2 rect_max = {rect_min.x + col_w, rect_min.y + col_w};
                    draw_list->AddRectFilled(rect_min, rect_max, style::theme.widget_bg);
                    draw_list->PushClipRect(rect_min, rect_max);

                    // Bounded by the buffer size, not a fixed 2048.
                    if (d_constellation == dsp::BPSK)
                        widgets::drawSoftConstellation(draw_list, rect_min, rect_max, soft_buffer, std::min(d_buffer_size, 2048), 1,
                                                       &rng, 0.8f, std::max(1.0f, col_w * 0.01f));
                    else
                        widgets::drawSoftConstellation(draw_list, rect_min, rect_max, soft_buffer, std::min(d_buffer_size / 2, 2048), 2,
                                                       &rng, 0.8f, std::max(1.0f, col_w * 0.01f));

                    draw_list->PopClipRect();
                    ImGui::Dummy(ImVec2(col_w, col_w));
                }
                ImGui::EndGroup();

                ImGui::SameLine();

                ImGui::BeginGroup();
                {
                    ImGui::Button("Viterbi", {col_w, 20 * ui_scale});
                    {
                        ImGui::Text("State : ");

                        ImGui::SameLine();

                        if (!any_viterbi_lock)
                            ImGui::TextColored(style::theme.red, "NOSYNC");
                        else if (shift_framed)
                            ImGui::TextColored(style::theme.green, "SYNCED (shift)");
                        else
                            ImGui::TextColored(style::theme.green, "SYNCED");

                        ImGui::Text("BER   : ");
                        ImGui::SameLine();
                        ImGui::TextColored(!any_viterbi_lock ? style::theme.red : style::theme.green, UITO_C_STR(ber));

                        std::memmove(&ber_history[0], &ber_history[1], (200 - 1) * sizeof(float));
                        ber_history[200 - 1] = ber;

                        widgets::ThemedPlotLines(style::theme.plot_bg.Value, "##ber", ber_history, IM_ARRAYSIZE(ber_history), 0, "", 0.0f, 1.0f, ImVec2(col_w, 50 * ui_scale));

                        if (d_auto_rate)
                        {
                            ImGui::Text("Rate  : ");
                            ImGui::SameLine();
                            ImGui::TextColored(viterbi_lock == 0 ? style::theme.red : style::theme.green, "%s", viterbi_rate_str.c_str());
                        }
                    }

                    ImGui::Spacing();

                    ImGui::Button("Deframer", {col_w, 20 * ui_scale});
                    {
                        ImGui::Text("State : ");

                        ImGui::SameLine();

                        if (d_nadir_decoder)
                        {
                            if (!nadir_locked)
                                ImGui::TextColored(style::theme.red, "NOSYNC");
                            else
                                ImGui::TextColored(style::theme.green, "SYNCED");
                        }
                        else if (!any_viterbi_lock)
                        {
                            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "NOSYNC");
                        }
                        else
                        {
                            if (active_deframer->getState() == active_deframer->STATE_NOSYNC)
                                ImGui::TextColored(style::theme.red, "NOSYNC");
                            else if (active_deframer->getState() == active_deframer->STATE_SYNCING)
                                ImGui::TextColored(style::theme.orange, "SYNCING");
                            else if (shift_framed)
                                ImGui::TextColored(style::theme.green, "SYNCED (shift)");
                            else
                                ImGui::TextColored(style::theme.green, "SYNCED");
                        }
                    }

                    ImGui::Spacing();

                    if (d_rs_interleaving_depth != 0)
                    {
                        ImGui::Button("Reed-Solomon", {col_w, 20 * ui_scale});
                        {
                            ImGui::Text("RS    : ");
                            if (d_nadir_decoder)
                            {
                                const auto& st = nadir_engine->stats();
                                for (int i = 0; i < d_rs_interleaving_depth; i++)
                                {
                                    ImGui::SameLine();
                                    if (!nadir_locked)
                                    {
                                        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%i ", i);
                                    }
                                    else
                                    {
                                        const int e = i < static_cast<int>(st.lastRsWords.size()) ? st.lastRsWords[i] : -1;
                                        if (e < 0)
                                            ImGui::TextColored(style::theme.red, "%i ", i);
                                        else if (e > 0)
                                            ImGui::TextColored(style::theme.orange, "%i ", i);
                                        else
                                            ImGui::TextColored(style::theme.green, "%i ", i);
                                    }
                                }
                            }
                            else
                            {
                                for (int i = 0; i < d_rs_interleaving_depth; i++)
                                {
                                    ImGui::SameLine();

                                    if (!any_viterbi_lock || active_deframer->getState() == active_deframer->STATE_NOSYNC)
                                    {
                                        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%i ", i);
                                    }
                                    else
                                    {
                                        if (errors[i] == -1)
                                            ImGui::TextColored(style::theme.red, "%i ", i);
                                        else if (errors[i] > 0)
                                            ImGui::TextColored(style::theme.orange, "%i ", i);
                                        else
                                            ImGui::TextColored(style::theme.green, "%i ", i);
                                    }
                                }
                            }
                        }
                    }
                }
                ImGui::EndGroup();

                ImGui::SameLine();

                // MER panel - third column to the right of Viterbi/Deframer/RS
                ImGui::BeginGroup();
                {
                    ImGui::Button("MER", {col_w, 20 * ui_scale});
                    {
                        ImGui::Text("MER     : ");
                        ImGui::SameLine();
                        const bool show_mer = any_viterbi_lock || (d_nadir_decoder && peak_mer > 0.0f);
                        if (!show_mer)
                            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "---");
                        else
                            ImGui::TextColored(style::theme.green, "%.2f dB", mer_db);

                        ImGui::Text("Peak MER: ");
                        ImGui::SameLine();
                        if (peak_mer <= 0.0f)
                            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "---");
                        else
                            ImGui::TextColored(style::theme.green, "%.2f dB", peak_mer);

                        ImGui::Text("Avg MER : ");
                        ImGui::SameLine();
                        if (avg_mer <= 0.0f)
                            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "---");
                        else
                            ImGui::TextColored(style::theme.green, "%.2f dB", avg_mer);

                        std::memmove(&mer_history[0], &mer_history[1], (200 - 1) * sizeof(float));
                        mer_history[200 - 1] = show_mer ? mer_db : 0.0f;

                        widgets::ThemedPlotLines(style::theme.plot_bg.Value, "##mer", mer_history, IM_ARRAYSIZE(mer_history), 0, "", 0.0f, 30.0f, ImVec2(col_w, 50 * ui_scale));
                    }
                }
                ImGui::EndGroup();

                drawProgressBar();

                ImGui::End();
            }

            std::string CCSDSConvConcatDecoderModule::getID() { return "ccsds_conv_concat_decoder"; }

            std::shared_ptr<ProcessingModule> CCSDSConvConcatDecoderModule::getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters)
            {
                return std::make_shared<CCSDSConvConcatDecoderModule>(input_file, output_file_hint, parameters);
            }
        } // namespace ccsds
    } // namespace pipeline
} // namespace satdump