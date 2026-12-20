#pragma once

#include "core/config.h"
#include "handlers/handler.h"
#include "i18n.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include "common/dsp/fft/fft_pan.h"
#include "common/dsp/io/file_sink.h"
#include "common/dsp/path/splitter.h"
#include "common/dsp/resamp/smart_resampler.h"
#include "common/dsp_source_sink/dsp_sample_source.h"
#include "common/widgets/constellation.h"
#include "common/widgets/fft_plot.h"
#include "common/widgets/timed_message.h"
#include "common/widgets/waterfall_plot.h"

#include "common/widgets/pipeline_selector.h"
#include "init.h"

#include <atomic>
#include <mutex>
#include <thread>
#include "pipeline/live_pipeline.h"

#include "tracking/tracking_widget.h"

namespace satdump
{
    struct RecorderDrawPanelEvent
    {
    };

    struct RecorderSetFrequencyEvent
    {
        double frequency;
    };

    struct RecorderStartDeviceEvent
    {
    };

    struct RecorderStopDeviceEvent
    {
    };

    struct RecorderSetDeviceSamplerateEvent
    {
        uint64_t samplerate;
    };

    struct RecorderSetDeviceDecimationEvent
    {
        int decimation;
    };

    struct RecorderSetDeviceLoOffsetEvent
    {
        double offset;
    };

    struct RecorderStartProcessingEvent
    {
        std::string pipeline_id;
    };

    struct RecorderStopProcessingEvent
    {
    };

    struct RecorderSetFFTSettingsEvent
    {
        int fft_size = -1;
        int fft_rate = -1;
        int waterfall_rate = -1;
        float fft_max = -1;
        float fft_min = -1;
        float fft_avgn = -1;
    };
    // Raised by Android's USB-permission callback to ask the recorder to re-scan SDR sources.
    // Functions rather than an exported variable: MSVC refuses to define imported data (C2491).
    void request_sdr_refresh();
    bool take_sdr_refresh_request();
    class RecorderApplication : public handlers::Handler
    {
    public:
        void drawMenu();
        void drawContents(ImVec2 win_size);

    protected:
        uint64_t frequency_hz = 100000000;
        bool show_waterfall = true;
        bool is_started = false, is_recording = false, is_processing = false;
        std::atomic<bool> is_stopping_processing{false};
        std::atomic<bool> rdas_filler_detected{false};
        bool is_destroying = false; // Set in the destructor to prevent firing events back into the explorer during teardown

        double xconverter_frequency = 0;

        // The pan block clamps a padded size it cannot afford (see set_fft_settings). Apply through
        // here so the combo, the local size and both plots all show the size actually in use.
        void apply_fft_settings()
        {
            fft->set_fft_settings(fft_size, get_samplerate(), fft_rate);
            fft_size = fft->get_fft_size();
            for (size_t i = 0; i < fft_sizes_lut.size(); i++)
                if (fft_sizes_lut[i] == fft_size)
                    selected_fft_size = (int)i;
            // The constructor applies the settings before the plots are created, so both can be null
            // here; it sets their size itself once they exist.
            if (fft_plot)
                fft_plot->set_size(fft_size);
            if (waterfall_plot)
                waterfall_plot->set_size(fft_size);
        }

        int selected_fft_size = 6; // mirrors fft_size below; kept in step in the constructor
        std::vector<int> fft_sizes_lut = {524288, 262144, 131072, 65536, 32768, 16384, 8192, 4096, 2048, 1024};
        // 8192 samples per line at the default 120 fps - well inside the window (samplerate/rate),
        // so nothing is zero padded. The bug here was never the size itself but that the combo
        // defaulted to index 0 (524288) while this ran 8192, so the UI claimed the largest size and
        // the first rate edit silently switched the block to it.
        int fft_size = 8192;
        int fft_rate = 120;
        int waterfall_rate = 60;

        std::vector<colormaps::Map> waterfall_palettes;
        std::string waterfall_palettes_str;
        int selected_waterfall_palette = 0;

        bool dragging_waterfall = false;
        float waterfall_ratio = 0.7;

        bool dragging_panel = false;
        float panel_ratio = 0.2;
        float last_width = -1.0f;
        float last_wf_size = -1.0f; // previous panel height; used to refit the #fft child on resize/orientation change
        bool last_show_waterfall = true; // previous Show Waterfall state; refits the #fft child when it toggles

        std::string recording_path;
        std::string recorder_filename;
        dsp::BasebandType baseband_format;

        widgets::TimedMessage sdr_error;
        widgets::TimedMessage error;

        std::shared_ptr<dsp::DSPSampleSource> source_ptr;
        std::shared_ptr<dsp::SmartResamplerBlock<complex_t>> decim_ptr;
        std::shared_ptr<dsp::SplitterBlock> splitter;
        std::shared_ptr<dsp::FFTPanBlock> fft;
        std::shared_ptr<dsp::FileSinkBlock> file_sink;
        std::shared_ptr<widgets::FFTPlot> fft_plot;
        std::shared_ptr<widgets::WaterfallPlot> waterfall_plot;

        std::vector<dsp::SourceDescriptor> sources;

        int sdr_select_id = -1;
        std::string sdr_select_string;

        // Enumerating and opening an SDR talks to the hardware, and on Android libusb
        // pops a USB permission dialog and blocks until it is answered. Both therefore
        // run on a worker thread and the UI only ever picks up the finished result;
        // doing either inline stalls the frame loop long enough to be killed by ANR.
        std::thread sdr_worker;
        std::mutex sdr_worker_mtx;
        std::atomic<int> sdr_worker_state{0}; // 0 idle, 1 running probe, 2 probe done, 3 running open, 4 open done
        std::vector<dsp::SourceDescriptor> sdr_worker_sources;
        std::shared_ptr<dsp::DSPSampleSource> sdr_worker_source;
        std::string sdr_worker_error;
        std::string sdr_worker_name;
        std::string sdr_wanted_name;
        std::string sdr_opened_name;
        bool sdr_auto_open_pending = false;

        // A probe asked for while one is already running (the usual case: a USB permission
        // grant arrives mid-enumeration) is remembered rather than dropped, so the list is
        // re-read once the running probe returns and the device that just appeared is seen.
        bool sdr_probe_pending = false;

        void start_sdr_probe();
        void start_sdr_open(int id);
        void poll_sdr_worker();

        bool processing_modules_floating_windows = false;
        int remaining_disk_space_time = 0;
        uint64_t disk_available = 0;
        bool been_warned = false;

        // Recording-panel write-rate display: instant rate (smoothed across UI frames) plus the
        // average since the recording started. Averaged vs instant is the point: a disk that is
        // slowly failing shows a healthy average with a stalled instant rate, and a backlog shows
        // the reverse, neither of which is visible from the file size alone.
        uint64_t write_rate_last_bytes = 0;
        double write_rate_last_time = 0;
        double write_rate_start_time = 0;
        uint64_t write_rate_start_bytes = 0;
        float write_rate_now = 0;
        // Cumulative average is computed from total/elapsed, which is extremely noisy while elapsed
        // is small (one block on a sub-second denominator swings it wildly). Recompute at 1 Hz and
        // display it only after a couple of seconds, otherwise the digits churn faster than they
        // can be read.
        float write_rate_avg_shown = 0;
        double write_rate_avg_time = 0;

        bool automated_live_output_dir = false;
        PipelineUISelector pipeline_selector;
        std::unique_ptr<pipeline::LivePipeline> live_pipeline;
        std::mutex live_pipeline_mtx; // Guards live_pipeline access between UI draw (main thread) and stop_processing (worker thread)
        std::string pipeline_output_dir;
        nlohmann::json pipeline_params;

        int pipeline_preset_id = 0;

        uint64_t current_samplerate = 1e6;
        int current_decimation = 1;

        nlohmann::json serialize_config();
        void deserialize_config(nlohmann::json in);
        void try_load_sdr_settings();

        TrackingWidget *tracking_widget = nullptr;
        bool show_tracking = false;
        bool tracking_started_cli = false;

        // Debug
        widgets::ConstellationViewer *constellation_debug = nullptr;

    private: // VFO Stuff
        struct VFOInfo
        {
            ////
            std::string id;
            std::string name;
            double freq;

            //// Live
            pipeline::Pipeline selected_pipeline;
            nlohmann::json pipeline_params;
            std::string output_dir;
            std::shared_ptr<ctpl::thread_pool> lpool;
            std::shared_ptr<pipeline::LivePipeline> live_pipeline;

            //// Recording
            std::shared_ptr<dsp::SmartResamplerBlock<complex_t>> decim_ptr;
            std::shared_ptr<dsp::FileSinkBlock> file_sink;
        };

        std::mutex vfos_mtx;
        std::vector<VFOInfo> vfo_list;

        // Pending "show this processing tab" request, filled by Autotrack when it starts a
        // pipeline and consumed by the next draw. "##live" selects the main Live Processing tab.
        std::mutex focus_tab_mtx;
        std::string focus_tab;

        std::vector<uint64_t> event_handler_ids;

        void requestFocusTab(std::string id);
        std::string takeFocusTab();

        void add_vfo_live(std::string id, std::string name, double freq, pipeline::Pipeline vpipeline, nlohmann::json vpipeline_params, bool focus = false);
        void add_vfo_reco(std::string id, std::string name, double freq, dsp::BasebandType type, int decimation = -1);
        void del_vfo(std::string id);

    private:
        void start();
        void stop();

        void start_processing();
        void stop_processing();

        void start_recording();
        void stop_recording();
        void load_rec_path_data();

        void try_init_tracking_widget(nlohmann::json cli_set = {});

        uint64_t get_samplerate()
        {
            if (current_decimation > 0)
                return current_samplerate / current_decimation;
            else
                return current_samplerate;
        }

        void set_frequency(uint64_t freq_hz)
        {
            double xconv_freq = frequency_hz = freq_hz;
            if (xconv_freq > xconverter_frequency * 1e6)
                xconv_freq -= xconverter_frequency * 1e6;
            else
                xconv_freq = xconverter_frequency * 1e6 - xconv_freq;

            source_ptr->set_frequency(xconv_freq);
            if (fft_plot)
            {
                fft_plot->frequency = freq_hz;
                if (xconverter_frequency == 0)
                    fft_plot->actual_sdr_freq = -1;
                else
                    fft_plot->actual_sdr_freq = xconv_freq;
            }
        }

    public:
        RecorderApplication(nlohmann::json cli_set = {});
        ~RecorderApplication();

        void save_settings() { db->set_user_json("recorder_state", serialize_config()); }

    public:
        std::string getID() { return "recorder"; }
        std::string getName() { return _("Recorder"); }
    };
}; // namespace satdump
