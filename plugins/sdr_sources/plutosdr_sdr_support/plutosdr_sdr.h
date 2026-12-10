#pragma once
#include "common/dsp_source_sink/dsp_sample_source.h"
#ifdef __ANDROID__
#include "ad9361.h"
#include "iio.h"
#include <dlfcn.h>
#include <sys/resource.h> // for testing live RDAS on android
#include <sys/syscall.h>
#include <unistd.h>
#else
#include <ad9361.h>
#include <iio.h>
#endif
#include "core/config.h"
#include "common/rimgui.h"
#include "common/widgets/double_list.h"
#include "logger.h"
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <memory>

class PlutoSDRSource : public dsp::DSPSampleSource
{
protected:
    bool is_open = false, is_started = false;

    iio_context *ctx = NULL;
    iio_device *phy = NULL;
    iio_device *dev = NULL;

    satdump::widgets::DoubleList samplerate_widget;
    satdump::widgets::DoubleList bandwidth_widget;

    bool is_usb = false;
    bool manual_bandwidth = false;

    int gain = 0;
    int gain_mode = 0;
    int iq_mode = 0;
    int rf_input = 0;
    std::string ip_address = "192.168.2.1";
    int port = 30431; // Default iiod network port (Pluto's standard)

    void set_gains();
    void set_rfinput();
    void set_bandwidth();
    std::thread work_thread;
    bool thread_should_run = false;
    std::mutex work_thread_mtx;

    bool auto_reconnect = false;

    void mainThread()
    {
        work_thread_mtx.lock();
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, 0, -10); // Prevent WALT scheduler from starving IIO USB/TCP refills during heavy live demodulation

        // Hint to Qualcomm/OxygenOS PowerHAL via ADPF that DSP threads need sustained high clocks
        void *libandroid = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        void *hint_mgr = nullptr;
        void *hint_session = nullptr;
        typedef void *(*pfn_getManager)();
        typedef void *(*pfn_createSession)(void *, const int32_t *, size_t, int64_t);
        typedef int (*pfn_reportActual)(void *, int64_t);
        typedef void (*pfn_closeSession)(void *);
        pfn_reportActual report_actual = nullptr;
        pfn_closeSession close_session = nullptr;

        if (libandroid)
        {
            auto get_mgr = (pfn_getManager)dlsym(libandroid, "APerformanceHint_getManager");
            auto create_sess = (pfn_createSession)dlsym(libandroid, "APerformanceHint_createSession");
            report_actual = (pfn_reportActual)dlsym(libandroid, "APerformanceHint_reportActualWorkDuration");
            close_session = (pfn_closeSession)dlsym(libandroid, "APerformanceHint_closeSession");
            if (get_mgr && create_sess && report_actual)
            {
                hint_mgr = get_mgr();
                int32_t tid = (int32_t)syscall(SYS_gettid);
                if (hint_mgr)
                    hint_session = create_sess(hint_mgr, &tid, 1, 10000000LL); // 10 ms target
            }
        }
#endif

    restart:
        int blockSize = dsp::STREAM_BUFFER_SIZE;
        if (iq_mode == 0) // CS16
            blockSize = std::min<int>(samplerate_widget.get_value() / 20.0, dsp::STREAM_BUFFER_SIZE);
        else
            blockSize = std::min<int>(samplerate_widget.get_value() / (20.0 * 2), dsp::STREAM_BUFFER_SIZE);
        // Queued IIO kernel buffers. 16 is ~333 ms of slack at 48 MSPS CS8, which is what keeps
        // DMA/TCP from underflowing on mobile schedulers, at the cost of latency and kernel memory.
        // Overridable from Settings -> Advanced (advanced_settings), since the right value depends
        // on the host and the link: fewer buffers means lower latency, more means more slack.
        int kernel_buffer_cnt = 16;
        if (satdump::satdump_cfg.main_cfg.contains("advanced_settings"))
            kernel_buffer_cnt = satdump::satdump_cfg.main_cfg["advanced_settings"]
                                   .value("plutosdr_iio_buffer_count", 16);
        if (kernel_buffer_cnt < 1)
            kernel_buffer_cnt = 16;
        struct iio_channel *rx0_i, *rx0_q;
        struct iio_buffer *rxbuf;

        rx0_i = iio_device_find_channel(dev, "voltage0", 0);
        rx0_q = iio_device_find_channel(dev, "voltage1", 0);

        iio_device_set_kernel_buffers_count(dev, kernel_buffer_cnt);

        logger->trace("PlutoSDR stream with %d buffers of size %d", kernel_buffer_cnt, blockSize);
        iio_channel_enable(rx0_i);
        if (iq_mode == 0) // CS16
        {
            iio_channel_enable(rx0_q);
            logger->trace("PlutoSDR stream in CS16");
        }
        else
        {
            iio_channel_disable(rx0_q);
            logger->trace("PlutoSDR stream in CS8");
        }
        rxbuf = iio_device_create_buffer(dev, blockSize, false);
        if (!rxbuf)
        {
            logger->error("Could not create RX buffer");
#ifdef __ANDROID__
            if (hint_session && close_session)
                close_session(hint_session);
            if (libandroid)
                dlclose(libandroid);
#endif
            work_thread_mtx.unlock();
            return;
        }

        uint32_t val = 0;
        // Reset underflow to avoid false flag
        iio_device_reg_write(dev, 0x80000088, val);
        while (thread_should_run)
        {
            if (iio_buffer_refill(rxbuf) < 0)
                break;

            iio_device_reg_read(dev, 0x80000088, &val);
            if (val & 4)
            {
                logger->warn("PlutoSDR underflow!");
                iio_device_reg_write(dev, 0x80000088, val);
            }
            if (iq_mode == 0)
            {
                int16_t *buf = (int16_t *)iio_buffer_first(rxbuf, rx0_i);
                volk_16i_s32f_convert_32f((float *)output_stream->writeBuf, buf, 2048.0f, blockSize * 2);
            }
            else
            {
                int8_t *buf = (int8_t *)iio_buffer_first(rxbuf, rx0_i);
                volk_8i_s32f_convert_32f((float *)output_stream->writeBuf, buf, 128.0f, blockSize * 2);
            }
            output_stream->swap(blockSize);
#ifdef __ANDROID__
            if (hint_session && report_actual)
                report_actual(hint_session, 12000000LL); // Signal sustained compute demand (> target)
#endif
        }

        iio_buffer_destroy(rxbuf);

        if (thread_should_run && auto_reconnect && !is_usb)
        {
            iio_context_destroy(ctx);
            is_started = false;
            while (thread_should_run)
            {
                logger->trace("Trying to reconnect PlutoSDR");
                try
                {
                    sdr_startup();
                    goto restart;
                }
                catch (std::runtime_error &e)
                {
                    logger->trace(e.what());
                }
            }
        }

#ifdef __ANDROID__
        if (hint_session && close_session)
            close_session(hint_session);
        if (libandroid)
            dlclose(libandroid);
#endif
        work_thread_mtx.unlock();
    }

    void start_thread()
    {
        work_thread_mtx.lock();
        work_thread_mtx.unlock();

        if (!thread_should_run)
        {
            thread_should_run = true;
            work_thread = std::thread(&PlutoSDRSource::mainThread, this);
        }
    }

    void stop_thread()
    {
        thread_should_run = false;
        logger->info("Waiting for the thread...");
        if (is_started)
            output_stream->stopWriter();
        if (work_thread.joinable())
            work_thread.join();
        logger->info("Thread stopped");
    }

    void sdr_startup();

public:
    PlutoSDRSource(dsp::SourceDescriptor source) : DSPSampleSource(source), samplerate_widget("Samplerate"), bandwidth_widget("Bandwidth") { thread_should_run = false; }

    ~PlutoSDRSource()
    {
        stop();
        close();
    }

    void set_settings(nlohmann::json settings);
    nlohmann::json get_settings();

    void open();
    void start();
    void stop();
    void close();

    void set_frequency(uint64_t frequency);

    void drawControlUI();

    void set_samplerate(uint64_t samplerate);
    uint64_t get_samplerate();

    // Board identity and die temperatures are read by a worker thread, so a wedged USB/network
    // transport can stall at most that thread and never a frame. The Pluto's USB interface can only
    // be claimed once ("Unable to claim interface: Device or resource busy"), so the worker has to
    // use the streaming context rather than its own. That makes its lifetime the tricky part: the
    // worker holds iio_mutex while touching ctx/phy, and a stop that cannot get that lock in time
    // abandons the context instead of freeing it, so an in-flight read can never hit freed memory.
    struct TempState
    {
        std::mutex mutex;           // protects the cached values read by the UI
        std::timed_mutex iio_mutex; // held while touching ctx/phy
        iio_context *ctx = nullptr;
        iio_device *phy = nullptr;
        bool has_ad = false, has_zy = false;
        float ad = 0, zy = 0;
        // Recent AD936x readings, for the spike filter in plutosdr_sdr.cpp (ring buffer, oldest at
        // ad_hist_pos).
        float ad_hist[5] = {0};
        int ad_hist_n = 0, ad_hist_pos = 0;
        float ad_out = 0;           // last value we published to the UI
        bool ad_out_valid = false;
        float ad_raw_prev = 0;      // previous raw sample, before anything is published
        bool ad_raw_seen = false;

        // The AD936x occasionally latches a byte from an incomplete conversion, which reads 40-80 C
        // off for about a second (measured on an AD9364 and an AD9361 here, both directions). The
        // driver never starts or waits for a conversion, so the value cannot be trusted blindly:
        // hold the previous reading when a sample is nowhere near the median of the last five,
        // otherwise pass it through so a genuine warm-up is not delayed. Caller holds `mutex`.
        float filter_ad(float x, bool &ok)
        {
            ad_hist[ad_hist_pos] = x;
            ad_hist_pos = (ad_hist_pos + 1) % 5;
            if (ad_hist_n < 5)
                ad_hist_n++;

            float tmp[5];
            for (int i = 0; i < ad_hist_n; i++)
                tmp[i] = ad_hist[i];
            for (int i = 1; i < ad_hist_n; i++) // 5 elements: insertion sort beats std::sort here
                for (int j = i; j > 0 && tmp[j] < tmp[j - 1]; j--)
                {
                    float t = tmp[j];
                    tmp[j] = tmp[j - 1];
                    tmp[j - 1] = t;
                }

            // Until a few samples are in, the "median" is meaningless (for two values it is just
            // the larger one), so do not trust a lone reading at connect time: publish only once two
            // consecutive samples agree. Costs about a second before the temperature appears, and
            // in exchange a bad first conversion never reaches the UI.
            if (!ad_out_valid)
            {
                if (ad_raw_seen && fabsf(x - ad_raw_prev) <= 15.0f)
                {
                    ad_out = x;
                    ad_out_valid = true;
                }
                ad_raw_prev = x;
                ad_raw_seen = true;
                ok = ad_out_valid;
                return ad_out;
            }

            float med = tmp[ad_hist_n / 2];
            if (fabsf(x - med) > 15.0f)
            {
                ok = true; // a bad conversion: keep showing the last sane value
                return ad_out;
            }

            ad_out = x;
            ok = true;
            return x;
        }
        bool identity_done = false;
        bool read_error_logged = false; // log the link going away once, not once per second
        std::string hw_model, fw_version, ad_model, fpga_model;
        std::atomic<bool> enabled{false}, stop{false}, done{false};
        std::condition_variable cv;
    };
    std::shared_ptr<TempState> temp_state;
    std::thread temp_thread;

    void start_temp_worker();
    void stop_temp_worker();


    static std::string getID() { return "plutosdr"; }
    static std::shared_ptr<dsp::DSPSampleSource> getInstance(dsp::SourceDescriptor source) { return std::make_shared<PlutoSDRSource>(source); }
    static std::vector<dsp::SourceDescriptor> getAvailableSources();
};
