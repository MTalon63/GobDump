#pragma once

#include "common/colormaps.h"
#include "imgui/imgui.h"
#include <cstdint>
#include <mutex>
#include <vector>

namespace satdump
{
    namespace widgets
    {
        class WaterfallPlot
        {
        private:
            int fft_max_size;
            int fft_size;
            int fft_lines;
            const int resolution = 2000; // Number of colors
            unsigned int texture_id = 0;
            uint32_t *raw_img_buffer = nullptr;

            std::vector<uint32_t> palette;

            std::mutex work_mtx;

            int last_curr_width = 0;
            int last_curr_height = 0;

            int curr_width;
            int curr_height;

            bool need_update = false;

            // Fractional lines per incoming FFT, so the average scroll rate is exact. An integer
            // divisor made 60 and 61 land on different quotients (120/60 = 2 but 120/61 = 1) and
            // doubled the waterfall speed across a single step of the setting.
            float waterfall_step = 1.0f;
            float waterfall_acc = 1.0f;

            bool buffer_alloc(size_t size);

        public:
            float scale_min, scale_max;

        public:
            WaterfallPlot(int size, int lines);
            ~WaterfallPlot();
            void draw(ImVec2 size, bool active = true);

            void set_size(int size)
            {
                work_mtx.lock();
                if (size <= fft_max_size)
                    fft_size = size;
                work_mtx.unlock();
            }

            void push_fft(float *values);

            void set_rate(int input_rate, int output_rate);

            void set_palette(colormaps::Map palette, bool mtx = true);
        };
    } // namespace widgets
} // namespace satdump