#pragma once

#include "common/dsp/clock_recovery/clock_recovery_mm.h"
#include "common/dsp/filter/fir.h"
#include "pipeline/modules/demod/module_demod_base.h"

#include "common/dsp/utils/freq_shift.h"

#include "dvbs2_bb_to_soft.h"
#include "dvbs2_pl_sync.h"
#include "dvbs2_pll.h"

#include "codings/dvb-s2/bbframe_bch.h"
#include "codings/dvb-s2/bbframe_descramble.h"
#include "codings/dvb-s2/bbframe_ldpc.h"

#include "common/dsp/demod/constellation.h"

#include "common/widgets/constellation_s2.h"
#include "common/widgets/value_plot.h"
#include <atomic>
#include <array>
#include <vector>

namespace satdump
{
    namespace pipeline
    {
        namespace dvb
        {
            class DVBS2DemodModule : public demod::BaseDemodModule
            {
            protected:
                std::shared_ptr<dsp::FIRBlock<complex_t>> rrc;
                std::shared_ptr<dsp::MMClockRecoveryBlock<complex_t>> rec;

                std::shared_ptr<dsp::FreqShiftBlock> freq_sh;

                std::shared_ptr<dvbs2::S2PLSyncBlock> pl_sync;
                std::shared_ptr<dvbs2::S2PLLBlock> s2_pll;
                std::shared_ptr<dvbs2::S2BBToSoft> s2_bb_to_soft;

                std::unique_ptr<dsp::RingBuffer<int8_t>> ring_buffer;
                std::unique_ptr<dsp::RingBuffer<uint8_t>> ring_buffer2;

                float d_rrc_alpha;
                int d_rrc_taps = 31;
                float d_loop_bw;
                float freq_propagation_factor = 0.01;

// This default will NOT work for 32-APSK, maybe we should tune per-requirements?
#define REC_ALPHA 1.7e-3
                float d_clock_gain_omega = pow(REC_ALPHA, 2) / 4.0;
                float d_clock_mu = 0.5f;
                float d_clock_gain_mu = REC_ALPHA;
                float d_clock_omega_relative_limit = 0.005f;

                int d_modcod = 0;
                bool d_vcm = false;
                bool d_shortframes = false;
                bool d_pilots = false;
                float d_sof_thresold = 0.6;
                int d_max_ldpc_trials = 10;
                bool d_ldpc_early_term = false;
                int d_ldpc_min_iterations = 1;
                bool d_multithread_bch = false;
                // Adaptive LDPC iteration cap. The iteration count that is "plenty" scales
                // with SNR: a clean signal converges in a couple of passes, a faded one
                // needs the full cap. Set d_ldpc_adaptive=false to pin d_max_ldpc_trials.
                bool d_ldpc_adaptive = true;
                int d_ldpc_trials_good = 3;    // cap at/above this SNR
                int d_ldpc_trials_bad = 20;    // cap at/below this SNR
                float d_ldpc_snr_good = 12.0f; // dB
                float d_ldpc_snr_bad = 8.0f;   // dB

                // Running stuff
                bool should_stop = false;
                float current_freq = 0;

                // UI
                widgets::ConstellationViewerDVBS2 constellation_s2;
                int detected_modcod = -1;
                bool detected_shortframes = false;
                bool detected_pilots = false;
                float ldpc_trials = 0;
                std::atomic<float> d_snr_shared{0.0f}; // SNR published by process() for process_s2()
                float bch_corrections = 0;
                widgets::ValuePlotViewer ldpc_viewer;
                widgets::ValuePlotViewer bch_viewer;

                // Threads
                std::thread process_s2_th;
                std::thread process_bch_th;

                // DVB-S2 Stuff
                int frame_slot_count;
                dvbs2::dvbs2_constellation_t s2_constellation;
                dsp::constellation_type_t s2_constel_obj_type;
                dvbs2::dvbs2_framesize_t s2_framesize;
                dvbs2::dvbs2_code_rate_t s2_coderate;

                std::unique_ptr<dvbs2::BBFrameLDPC> ldpc_decoder;
                std::unique_ptr<dvbs2::BBFrameBCH> bch_decoder;
                std::unique_ptr<dvbs2::BBFrameDescrambler> descramber;

                struct VcmFecConfig
                {
                    int code = -1;
                    int frame_bits = 0;
                    int frame_bytes = 0;
                    int llr_bits = 0;
                    std::unique_ptr<dvbs2::BBFrameLDPC> ldpc;
                    std::unique_ptr<dvbs2::BBFrameBCH> bch;
                    std::unique_ptr<dvbs2::BBFrameDescrambler> descrambler;
                };
                std::array<std::unique_ptr<VcmFecConfig>, 128> vcm_fec;
                std::array<bool, 128> vcm_seen = {};
                uint64_t frames_total = 0;
                int vcm_batch_code = -1;
                int vcm_batch_count = 0;
                std::vector<int8_t> vcm_batch;
                void process_vcm_frame(const int8_t *llr, int llr_count, int pls_code);
                void flush_vcm_batch();

                // Adaptive LLR scaling
                int frame_counter = 0;
                static constexpr int LLR_UPDATE_INTERVAL = 100; // Update LUT every N frames

            public:
                DVBS2DemodModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
                ~DVBS2DemodModule();
                void init();
                void stop();
                void process();
                void process_s2();
                void process_s2_bch();
                void drawUI(bool window);

                nlohmann::json getModuleStats();

            public:
                static std::string getID();
                virtual std::string getIDM() { return getID(); };
                static nlohmann::json getParams()
                {
                    nlohmann::json params = BaseDemodModule::getParams();
                    params["rrc_alpha"] = 0.25;
                    params["pll_bw"] = 0.005;
                    params["modcod"] = 1;
                    params["shortframes"] = false;
                    params["pilots"] = false;
                    params["vcm"] = false;
                    params["freq_prop_factor"] = 0.01;
                    params["clock_alpha"] = REC_ALPHA;
                    return params;
                }
                static std::shared_ptr<ProcessingModule> getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
            };
        } // namespace dvb
    } // namespace pipeline
} // namespace satdump
