#pragma once

#include "msu_ir_reader.h"
#include "msu_vis_reader.h"
#include "pipeline/modules/base/filestream_to_filestream.h"
#include "pipeline/modules/instrument_utils.h"

#include <atomic>
#include <ctime>
#include <memory>

namespace elektro_arktika
{
    namespace msugs
    {
        class MSUGSDecoderModule : public satdump::pipeline::base::FileStreamToFileStreamModule
        {
        protected:
            // Readers
            MSUVISReader vis1_reader;
            MSUVISReader vis2_reader;
            MSUVISReader vis3_reader;
            std::unique_ptr<MSUIRReader> infr_reader;

            // Statuses
            instrument_status_t channels_statuses[10] = {DECODING, DECODING, DECODING, DECODING, DECODING, DECODING, DECODING, DECODING, DECODING, DECODING};

            // For counter correction
            bool apply_correction;

            bool is_arktika = false;
            int sat_num = 0;

            bool decode_ir = false;
            bool project_vis2 = false;
            bool fill_missing = false;
            bool flip_180 = false;
            bool trim_calibration_stripes = false;
            int filler_timeout = -1;
            std::atomic<time_t> last_valid_frame_time{0};
            std::atomic<bool> filler_reported{false};
            size_t max_fill_lines = 50;
            std::atomic<bool> recalibrate_aligner{false};

        public:
            MSUGSDecoderModule(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
            void process();
            void drawUI(bool window);

        public:
            static std::string getID();
            virtual std::string getIDM() { return getID(); };
            static nlohmann::json getParams() { return {}; } // TODOREWORK
            static std::shared_ptr<ProcessingModule> getInstance(std::string input_file, std::string output_file_hint, nlohmann::json parameters);
        };
    } // namespace msugs
} // namespace elektro_arktika