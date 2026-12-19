#pragma once

#include "common/dsp/clock_recovery/clock_recovery_mm.h"
#include "common/dsp/demod/constellation.h"
#include "common/dsp/demod/delay_one_imag.h"
#include "common/dsp/filter/fir.h"
#include "common/dsp/pll/costas_loop.h"
#include "common/dsp/pll/pll_carrier_tracking.h"
#include "module_demod_base.h"
#include "nadir_demod.h"

namespace satdump
{
    namespace pipeline
    {
        namespace demod
        {
            class PSKDemodModule : public BaseDemodModule
            {
            protected:
                std::shared_ptr<dsp::FIRBlock<complex_t>> rrc;
                std::shared_ptr<dsp::PLLCarrierTrackingBlock> carrier_pll;
                std::shared_ptr<dsp::CorrectIQBlock<complex_t>> carrier_dc;
                std::shared_ptr<dsp::CostasLoopBlock> pll;
                // Optional DD phase loop after timing recovery (ISI-free symbols, SNR
                // adaptive bandwidth). 0 = disabled.
                std::shared_ptr<dsp::CostasLoopBlock> sym_pll;
                std::shared_ptr<dsp::stream<complex_t>> sym_stream; // rec or sym_pll output
                float d_sym_pll_bw = 0.05f; // symbol-rate loop nominal bw (16APSK only), 0 = off
                std::shared_ptr<dsp::CorrectIQBlock<complex_t>> post_pll_dc;
                std::shared_ptr<dsp::DelayOneImagBlock> delay;
                std::shared_ptr<dsp::MMClockRecoveryBlock<complex_t>> rec;

                std::string constellation_type;
                bool is_bpsk, is_oqpsk;
                bool is_apsk16 = false; // 16APSK: decision-directed carrier loop + APSK TED
                float d_gamma = 2.60f;  // 16APSK ring ratio
                bool d_apsk_ted = true; // nearest-point M&M slicer (A/B testable)
                std::unique_ptr<dsp::constellation_t> apsk16_const;
                std::unique_ptr<dsp::constellation_t> psk8_sym_const; // table for the symbol-rate loop on 8PSK

                float d_rrc_alpha;
                int d_rrc_taps = 31;
                float d_loop_bw;
                bool d_post_costas_dc_blocking = false;
                bool d_has_carrier = false;

                float d_sym_pow = 1.0f;

                float d_clock_gain_omega = pow(8.7e-3, 2) / 4.0;
                float d_clock_mu = 0.5f;
                float d_clock_gain_mu = 8.7e-3;
                float d_clock_omega_relative_limit = 0.005f;

                int8_t *sym_buffer;

                // Optional alternate demod engine ("demod_engine": "nadir"): NadirStation's PskDemod /
                // QpskDemod, which does its own resampling, matched filtering, carrier acquisition and
                // symbol-rate tracking. Only bpsk / qpsk / oqpsk; everything else falls back to the
                // standard SatDump block chain.
                bool d_nadir_engine = false;
                float d_nadir_timing_bw = 0.0f; // QPSK/OQPSK timing loop bandwidth, 0 = use pll_bw
                std::unique_ptr<nadirstation::dsp::PskDemod> nadir_psk;
                std::unique_ptr<nadirstation::dsp::QpskDemod> nadir_qpsk;

            public:
                PSKDemodModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
                ~PSKDemodModule();
                void init();
                void stop();
                void process();
                void processNadir();

                nlohmann::json getModuleStats();

            public:
                static std::string getID();
                virtual std::string getIDM() { return getID(); };
                static nlohmann::json getParams()
                {
                    nlohmann::json v = BaseDemodModule::getParams();
                    v["constellation"] = "bpsk";
                    v["gamma"] = 2.60;
                    v["apsk_ted"] = true;
                    v["sym_pll_bw"] = 0.05;
                    v["rrc_alpha"] = 0.35;
                    v["rrc_taps"] = 31;
                    v["pll_bw"] = 0.005;
                    v["post_costas_dc"] = false;
                    v["has_carrier"] = false;
                    v["clock_alpha"] = 0;
                    v["clock_gain_omega"] = 0;
                    v["clock_mu"] = 0;
                    v["clock_gain_mu"] = 0;
                    v["clock_omega_relative_limit"] = 0;
                    v["carrier_pll_bw"] = 0;
                    v["carrier_pll_max_offset"] = 3.14;
                    v["costas_max_offset"] = 1.0;
                    v["demod_engine"] = "satdump";
                    v["timing_bw"] = 0.0;
                    return v;
                } // TODOREWORK
                static std::shared_ptr<ProcessingModule> getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
            };
        } // namespace demod
    } // namespace pipeline
} // namespace satdump