#include "fft_pan.h"
#include "common/dsp/block.h"
#include "common/dsp/window/window.h"
#include "logger.h"
#include <algorithm>
#include <cstdint>

namespace satdump
{
    namespace ndsp
    {
        FFTPanBlock::FFTPanBlock() : Block("fft_pan_cc", {{"in", DSP_SAMPLE_TYPE_CF32}}, {})
        {
            // Never reallocated (the flowgraph keeps this pointer), so it has to cover the largest size
            // the recorder can select. That is 524288, not get_cfg_list's old maximum of 131072:
            // emit_line() fills this with fft_size floats, so picking a bigger size wrote megabytes
            // past the end of the allocation.
            static constexpr int kMaxFftSize = 524288;
            output_fft_buff = new float[std::max<int>(dsp::STREAM_BUFFER_SIZE, kMaxFftSize)]();
            init();
        }

        FFTPanBlock::~FFTPanBlock()
        {
            if (fft_output_buffer != nullptr)
                destroy_fft();
            delete[] output_fft_buff;
        }

        void FFTPanBlock::set_fft_settings(int size, uint64_t samplerate, int rate)
        {
            fft_mutex.lock();

            if (rate < 1)
                rate = 1;

            p_size = size;
            p_samplerate = samplerate;
            p_rate = rate;

            fft_size = size;

            if (fft_output_buffer != nullptr)
                destroy_fft();

            // Compute FFT settings. One line is produced per rbuffer_rate input samples and
            // uses only the leading rbuffer_size of them.
            // A rate above the sample rate makes this 0, which left work() spinning forever in its
            // decimation loop (take = 0, no samples consumed, the line never completes). Clamp to one
            // sample per line - absurd, but bounded, and the trace line below shows it.
            rbuffer_rate = std::max<int>(1, (int)(samplerate / (uint64_t)rate));
            rbuffer_size = std::max<int>(1, std::min<int>(rbuffer_rate, fft_size));
            line_pos = 0;
            line_fill = 0;
            logger->trace("FFT Rate %d, Samplerate %d, Final Size %d, Skip %d", rbuffer_rate, samplerate, rbuffer_size, rbuffer_rate - rbuffer_size);

            // An FFT much larger than the per-line window transforms mostly zeros: it adds no
            // resolution, only cost. At a few hundred lines per second a 524288-point transform pins
            // a core and stalls the waterfall, so cap the transform at 4x the window (rounded up to a
            // power of two, which FFTW likes) and stretch the result to the requested bin count.
            fft_plan_size = fft_size;
            if (rbuffer_size > 0 && fft_size > rbuffer_size * 4)
            {
                int p = 1;
                while (p < rbuffer_size * 4)
                    p <<= 1;
                fft_plan_size = std::min(p, fft_size);
                logger->trace("FFT padding limited: transforming %d of %d requested bins (window %d)",
                              fft_plan_size, fft_size, rbuffer_size);
            }

            // Init taps, rectangular window
            fft_taps.resize(rbuffer_size);
            for (int i = 0; i < rbuffer_size; i++)
                fft_taps[i] = dsp::window::nuttall(i, rbuffer_size - 1) * ((i % 2) ? 1.0f : -1.0f);

            // Init FFTW
            fftw_in = (fftwf_complex *)fftwf_malloc(sizeof(fftwf_complex) * fft_plan_size);
            fftw_out = (fftwf_complex *)fftwf_malloc(sizeof(fftwf_complex) * fft_plan_size);
            fftw_plan = fftwf_plan_dft_1d(fft_plan_size, fftw_in, fftw_out, FFTW_FORWARD, FFTW_ESTIMATE);

            memset(fftw_in, 0, sizeof(fftwf_complex) * fft_plan_size);
            memset(fftw_out, 0, sizeof(fftwf_complex) * fft_plan_size);

            // Output buffer. fft_input_buffer holds a single line only (rbuffer_size is at
            // most fft_size), so it is allocated once and reused for every line.
            fft_input_buffer = dsp::create_volk_buffer<complex_t>(fft_plan_size);
            fft_output_buffer = dsp::create_volk_buffer<float>(fft_plan_size);

            fft_mutex.unlock();
        }

        void FFTPanBlock::destroy_fft()
        {
            fftwf_free(fftw_in);
            fftwf_free(fftw_out);
            fftwf_destroy_plan(fftw_plan);
            volk_free(fft_input_buffer);
            volk_free(fft_output_buffer);
        }

        void FFTPanBlock::emit_line()
        {
            volk_32fc_32f_multiply_32fc((lv_32fc_t *)fftw_in, (lv_32fc_t *)fft_input_buffer, fft_taps.data(), rbuffer_size);

            fftwf_execute(fftw_plan);

            volk_32fc_s32f_power_spectrum_32f(fft_output_buffer, (lv_32fc_t *)fftw_out, fft_plan_size, fft_plan_size);

            if (avg_num < 1)
                avg_num = 1;
            float avg_rate = 1.0 / avg_num;

            if (fft_plan_size == fft_size)
            {
                for (int i = 0; i < fft_size; i++)
                    output_fft_buff[i] = output_fft_buff[i] * (1.0f - avg_rate) + fft_output_buffer[i] * avg_rate;
            }
            else
            {
                // The padding cap above means fewer bins were computed than the display wants.
                // Interpolate between them; the extra bins carried no information anyway.
                const float step = (float)(fft_plan_size - 1) / (float)(fft_size - 1);
                for (int i = 0; i < fft_size; i++)
                {
                    const float pos = i * step;
                    const int i0 = std::min((int)pos, fft_plan_size - 1);
                    const int i1 = std::min(i0 + 1, fft_plan_size - 1);
                    const float frac = pos - i0;
                    const float v = fft_output_buffer[i0] * (1.0f - frac) + fft_output_buffer[i1] * frac;
                    output_fft_buff[i] = output_fft_buff[i] * (1.0f - avg_rate) + v * avg_rate;
                }
            }

            on_fft(output_fft_buff, fft_size);
        }

        bool FFTPanBlock::work()
        {
            DSPBuffer iblk = inputs[0].fifo->wait_dequeue();

            if (iblk.isTerminator())
            {
                inputs[0].fifo->free(iblk);
                return true;
            }

            int nsamples = iblk.size;

            fft_mutex.lock();

            // Decimate by counting rather than by buffering. At low FFT rates rbuffer_rate is
            // samplerate/rate and can be millions of samples while only rbuffer_size of them
            // are ever transformed; the old code stored every skipped sample in a reshape
            // buffer sized (samplerate/rate) * 10 and memmoved its remainder on every call.
            // See src-core/common/dsp/fft/fft_pan.cpp for the same change with more detail.
            complex_t *in = iblk.getSamples<complex_t>();
            int remaining = nsamples;

            while (remaining > 0)
            {
                int take = std::min<int>(remaining, rbuffer_rate - line_pos);
                int copy = std::min<int>(take, rbuffer_size - line_fill);

                if (copy > 0)
                {
                    memcpy(&fft_input_buffer[line_fill], in, copy * sizeof(complex_t));
                    line_fill += copy;
                }

                in += take;
                remaining -= take;
                line_pos += take;

                if (line_pos >= rbuffer_rate)
                {
                    if (line_fill == rbuffer_size)
                        emit_line();

                    line_pos = 0;
                    line_fill = 0;
                }
            }

            inputs[0].fifo->free(iblk);

            fft_mutex.unlock();
            return false;
        }
    } // namespace ndsp
} // namespace satdump
