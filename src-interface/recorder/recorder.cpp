#include "recorder.h"
#include "../settings.h"
#include "common/tracking/scheduler/rdas_filler.h"
#include "common/utils.h"
#include "common/widgets/frequency_input.h"
#include "common/widgets/stepped_slider.h"
#include "core/config.h"
#include "core/plugin.h"
#include "core/style.h"
#include "handlers/handler.h"
#include "imgui/imgui.h"
#include "imgui/imgui_stdlib.h"
#include "logger.h"
#include <algorithm>
#include <math.h>

#include "main_ui.h"

#include "imgui/imgui_internal.h"

#include "core/resources.h"
#include "pipeline/pipeline.h"

namespace satdump
{
    static std::atomic<bool> sdr_refresh_requested{false};

    void request_sdr_refresh() { sdr_refresh_requested.store(true); }

    bool take_sdr_refresh_request() { return sdr_refresh_requested.exchange(false); }

    RecorderApplication::RecorderApplication(nlohmann::json cli_set) : handlers::Handler(), pipeline_selector(true)
    {
        automated_live_output_dir = satdump_cfg.main_cfg["satdump_directories"]["live_processing_autogen"]["value"].get<bool>();
        processing_modules_floating_windows = satdump_cfg.main_cfg["user_interface"]["recorder_floating_windows"]["value"].get<bool>();
        remaining_disk_space_time = satdump_cfg.main_cfg["user_interface"]["remaining_disk_space_time"]["value"].get<int>();

        load_rec_path_data();
        dsp::registerAllSources();
        sources = dsp::getAllAvailableSources();

        for (dsp::SourceDescriptor src : sources)
        {
            logger->debug("Device " + src.name);
            sdr_select_string += src.name + '\0';
        }

        // First, check to see if a source was passed via command line
        if (satdump::satdump_cfg.main_cfg.contains("cli") && satdump::satdump_cfg.main_cfg["cli"].contains("source"))
        {
            auto &cli_settings = satdump::satdump_cfg.main_cfg["cli"];
            std::string source = cli_settings["source"];
            for (int i = 0; i < (int)sources.size(); i++)
            {
                if (sources[i].source_type == source)
                {
                    if (cli_settings.contains("source_id") && cli_settings["source_id"].get<std::string>() != sources[i].unique_id)
                        continue;

                    try
                    {
                        source_ptr = dsp::getSourceFromDescriptor(sources[i]);
                        source_ptr->open();
                        sdr_select_id = i;
                        break;
                    }
                    catch (std::runtime_error &e)
                    {
                        logger->error(e.what());
                    }
                }
            }
        }

        // If not, or it failed to open, revert to last used SDR
        auto dcfg = db->get_user_json("recorder_sdr_settings");
        if (sdr_select_id == -1 && dcfg.contains("last_used_sdr"))
        {
            std::string last_used_sdr = dcfg["last_used_sdr"].get<std::string>();
            for (int i = 0; i < (int)sources.size(); i++)
            {
                if (sources[i].name != last_used_sdr)
                    continue;
                try
                {
                    source_ptr = dsp::getSourceFromDescriptor(sources[i]);
                    source_ptr->open();
                    sdr_select_id = i;
                    break;
                }
                catch (std::runtime_error &e)
                {
                    logger->error(e.what());
                    break;
                }
            }
        }

        // If no source has been opened yet, open the first possible one. Synthetic manual entries
        // (PlutoSDR IP / RTL-TCP / ...) are skipped, and a real detected device is preferred over the
        // File Source; the File Source is only used as a last resort (pass 1). A previously saved
        // last-used source -- including the File Source -- is honoured above and never reaches here.
        for (int pass = 0; pass < 2 && sdr_select_id == -1; pass++)
        {
            for (int i = 0; sdr_select_id == -1 && i < (int)sources.size(); i++)
            {
                if (!sources[i].auto_select_ok)
                    continue;
                if (pass == 0 && sources[i].source_type == "file")
                    continue; // prefer a real device; fall back to the File Source only if nothing else opens
                try
                {
                    source_ptr = dsp::getSourceFromDescriptor(sources[i]);
                    source_ptr->open();
                    sdr_select_id = i;
                }
                catch (std::runtime_error &e)
                {
                    logger->error(e.what());
                }
            }
        }

        // Remember the source opened above so a later probe does not treat the same source as
        // a newly selected one and re-open (and tear down) it unnecessarily.
        if (sdr_select_id >= 0 && sdr_select_id < (int)sources.size())
            sdr_opened_name = sources[sdr_select_id].name;

        // Load waterfall palettes
        {
            waterfall_palettes_str = "";
            std::filesystem::recursive_directory_iterator paletteIterator(resources::getResourcePath("waterfall"));
            std::error_code iteratorError;
            while (paletteIterator != std::filesystem::recursive_directory_iterator())
            {
                if (!std::filesystem::is_directory(paletteIterator->path()))
                {
                    auto map = colormaps::loadMap(paletteIterator->path().string());
                    waterfall_palettes.push_back(map);
                    waterfall_palettes_str += map.name + '\0';
                }

                paletteIterator.increment(iteratorError);
                if (iteratorError)
                    logger->critical(iteratorError.message());
            }
        }

        set_frequency(frequency_hz);
        try_load_sdr_settings();

        splitter = std::make_shared<dsp::SplitterBlock>(source_ptr->output_stream);
        splitter->add_output("record");
        splitter->add_output("live");

        fft = std::make_shared<dsp::FFTPanBlock>(splitter->output_stream);
        apply_fft_settings();
        fft->avg_num = 10;
        fft->start();

        file_sink = std::make_shared<dsp::FileSinkBlock>(splitter->get_output("record"));
        file_sink->start();

        fft_plot = std::make_shared<widgets::FFTPlot>(fft->output_stream->writeBuf, fft_size, -150, 150, 10);
        fft_plot->frequency = frequency_hz;
        waterfall_plot = std::make_shared<widgets::WaterfallPlot>(fft_sizes_lut[0], 500);

        fft->on_fft = [this](float *v) { waterfall_plot->push_fft(v); };

        // Load config
        auto cfg = db->get_user_json("recorder_state");
        if (!cfg.is_null())
            deserialize_config(cfg);

        // Keep the combo in step with the block's actual size. With no saved config these two used
        // to disagree (the combo showed 524288 while fft_size was 8192), and since the rate handler
        // re-derives fft_size from the combo, the first rate edit silently applied the largest and
        // most expensive size without the user ever selecting it.
        for (int i = 0; i < (int)fft_sizes_lut.size(); i++)
            if (fft_sizes_lut[i] == fft_size)
                selected_fft_size = i;

        file_sink->set_output_sample_type(baseband_format);
        fft_plot->set_size(fft->get_fft_size());
        waterfall_plot->set_size(fft->get_fft_size());
        waterfall_plot->set_rate(fft_rate, waterfall_rate);

        // Attempt to apply provided CLI settings
        if (!cli_set.is_null())
        {
            auto &cli_settings = cli_set;
            if (source_ptr)
            {
                if (cli_settings.contains("samplerate"))
                    source_ptr->set_samplerate(cli_settings["samplerate"].get<uint64_t>());
                source_ptr->set_settings(cli_settings);
            }

            if (cli_settings.contains("start_recorder_device") && cli_settings["start_recorder_device"].get<bool>())
            {
                logger->warn("Recorder was asked to autostart!");
                start();
            }

            if (cli_settings.contains("engage_autotrack") && cli_settings["engage_autotrack"].get<bool>())
            {
                tracking_started_cli = true;
                try_init_tracking_widget(cli_set);
            }
        }

        //////////////////////////////////////////////////////////////////////////////////////////////////////////
        event_handler_ids.push_back(eventBus->register_handler<RecorderSetFrequencyEvent>([this](const RecorderSetFrequencyEvent &evt) { set_frequency(evt.frequency); }));

        event_handler_ids.push_back(eventBus->register_handler<RecorderStartDeviceEvent>([this](const RecorderStartDeviceEvent &) { start(); }));
        event_handler_ids.push_back(eventBus->register_handler<RecorderStopDeviceEvent>([this](const RecorderStopDeviceEvent &) { stop(); }));
        event_handler_ids.push_back(eventBus->register_handler<RecorderSetDeviceSamplerateEvent>([this](const RecorderSetDeviceSamplerateEvent &evt) { source_ptr->set_samplerate(evt.samplerate); }));
        event_handler_ids.push_back(eventBus->register_handler<RecorderSetDeviceDecimationEvent>([this](const RecorderSetDeviceDecimationEvent &evt) { current_decimation = evt.decimation; }));
        event_handler_ids.push_back(eventBus->register_handler<RecorderSetDeviceLoOffsetEvent>([this](const RecorderSetDeviceLoOffsetEvent &evt) { xconverter_frequency = evt.offset; }));

        event_handler_ids.push_back(eventBus->register_handler<RecorderStartProcessingEvent>(
            [this](const RecorderStartProcessingEvent &evt)
            {
                pipeline_selector.select_pipeline(evt.pipeline_id);
                start_processing();
            }));
        event_handler_ids.push_back(eventBus->register_handler<RecorderStopProcessingEvent>([this](const RecorderStopProcessingEvent &) { stop_processing(); }));
        event_handler_ids.push_back(eventBus->register_handler<events::RDASFillerEvent>([this](const events::RDASFillerEvent &evt) { rdas_filler_detected.store(evt.filler); }));

        event_handler_ids.push_back(eventBus->register_handler<RecorderSetFFTSettingsEvent>(
            [this](const RecorderSetFFTSettingsEvent &evt)
            {
                if (evt.fft_min != -1)
                    fft_plot->scale_min = waterfall_plot->scale_min = evt.fft_min;
                if (evt.fft_max != -1)
                    fft_plot->scale_max = waterfall_plot->scale_max = evt.fft_max;
                if (evt.fft_avgn != -1)
                    fft->avg_num = evt.fft_avgn;
                if (evt.fft_size != -1 || evt.fft_rate != -1 || evt.waterfall_rate != -1)
                {
                    if (evt.fft_size != -1)
                        fft_size = evt.fft_size;
                    if (evt.fft_rate != -1)
                        fft_rate = evt.fft_rate;
                    if (evt.waterfall_rate != -1)
                        waterfall_rate = evt.waterfall_rate;
                    apply_fft_settings();
                    waterfall_plot->set_rate(fft_rate, waterfall_rate);
                    for (int i = 0; i < (int)fft_sizes_lut.size(); i++)
                        if (fft_sizes_lut[i] == fft_size)
                            selected_fft_size = i;
                }
            }));
    }

    RecorderApplication::~RecorderApplication()
    {
        // A probe or open may still be in flight (it can be sitting in a permission
        // dialog); joining is required, otherwise the thread outlives the object.
        if (sdr_worker.joinable())
            sdr_worker.join();

        for (uint64_t id : event_handler_ids)
            eventBus->unregister_handler(id);
        event_handler_ids.clear();

        is_destroying = true; // Prevent stop_processing() from firing events back into the explorer during teardown
        save_settings();

    retry_vfo:
        for (auto &vfo : vfo_list)
        {
            del_vfo(vfo.id);
            goto retry_vfo;
        }

        stop_processing();
        stop_recording(); // must precede file_sink->stop(); it is what writes the final WAV header
        if (is_started)
            stop();
        source_ptr->close();
        splitter->input_stream = std::make_shared<dsp::stream<complex_t>>();
        splitter->stop();
        fft->stop();
        file_sink->stop();

        if (tracking_widget != nullptr)
            delete tracking_widget;
        if (constellation_debug != nullptr)
            delete constellation_debug;
    }

    // Runs the blocking part of enumeration on a worker, so a slow USB probe (or a
    // permission dialog waiting for the user) never stalls the frame loop.
    void RecorderApplication::start_sdr_probe()
    {
        if (sdr_worker_state.load() != 0)
        {
            // Do not drop it: on Android the refresh that follows a USB permission grant lands
            // while the probe that popped the dialog is still in flight, and losing it leaves
            // the device that just became usable out of the list until the user refreshes again.
            sdr_probe_pending = true;
            return;
        }

        if (sdr_worker.joinable())
            sdr_worker.join();

        sdr_worker_state = 1;
        sdr_worker = std::thread([this]() {
            try
            {
                auto probed = dsp::getAllAvailableSources();
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                sdr_worker_sources = std::move(probed);
                sdr_worker_error.clear();
            }
            catch (std::exception &e)
            {
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                sdr_worker_error = e.what();
            }
            sdr_worker_state = 2;
        });
    }

    void RecorderApplication::start_sdr_open(int id)
    {
        if (sdr_worker_state.load() != 0 || id < 0 || id >= (int)sources.size())
            return;

        if (sdr_worker.joinable())
            sdr_worker.join();

        const dsp::SourceDescriptor descriptor = sources[id];
        sdr_worker_state = 3;
        sdr_worker = std::thread([this, descriptor]() {
            try
            {
                auto opened = getSourceFromDescriptor(descriptor);
                opened->open();
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                sdr_worker_source = opened;
                sdr_worker_name = descriptor.name;
                sdr_worker_error.clear();
            }
            catch (std::runtime_error &e)
            {
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                sdr_worker_source.reset();
                sdr_worker_error = e.what();
            }
            sdr_worker_state = 4;
        });
    }

    // Picks up a finished probe or open on the UI thread and applies it.
    void RecorderApplication::poll_sdr_worker()
    {
        const int state = sdr_worker_state.load();

        if (state == 2)
        {
            std::vector<dsp::SourceDescriptor> probed;
            std::string err;
            {
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                probed = std::move(sdr_worker_sources);
                err = sdr_worker_error;
            }
            if (sdr_worker.joinable())
                sdr_worker.join();
            sdr_worker_state = 0;

            if (!err.empty())
            {
                logger->error("Could not enumerate SDRs: %s", err.c_str());
                return;
            }

            sources = std::move(probed);

            sdr_select_string.clear();
            for (dsp::SourceDescriptor src : sources)
            {
                logger->debug("Device " + src.name);
                sdr_select_string += src.name + '\0';
            }

            // Re-select the SDR last used so a hot-plug refresh keeps the user's device.
            auto dcfg = db->get_user_json("recorder_sdr_settings");
            if (sdr_wanted_name.empty() && dcfg.contains("last_used_sdr"))
                sdr_wanted_name = dcfg["last_used_sdr"].get<std::string>();

            // UHD only reports a B2xx once the FX3 firmware has been loaded, so the board is
            // missing from the first enumeration and turns up in a later one, under the same
            // name. Keep the wanted name rather than settling for whatever sits at index 0 -
            // that fallback is what made a first open land on "File Source" and load no FPGA.
            if (!sdr_wanted_name.empty())
                for (int i = 0; i < (int)sources.size(); i++)
                    if (sources[i].name == sdr_wanted_name)
                        sdr_select_id = i;

            while (sdr_select_id >= (int)sources.size())
                sdr_select_id--;
            if (sdr_select_id < 0 && !sources.empty())
                sdr_select_id = 0;

            // The selection does not fire the combo's change event, so nothing would open
            // it - and opening is what loads the firmware and FPGA image. Re-open whenever
            // the selection is not the device that is already open, which also covers the
            // board appearing a few seconds after the first enumeration.
            sdr_auto_open_pending = !sources.empty() && sources[sdr_select_id].name != sdr_opened_name;

            // A probe was asked for while this one was running - run it now, so a device that
            // appeared during the previous enumeration is picked up without a manual refresh.
            if (sdr_probe_pending)
            {
                sdr_probe_pending = false;
                start_sdr_probe();
            }
        }
        else if (state == 4)
        {
            std::shared_ptr<dsp::DSPSampleSource> opened;
            std::string err;
            {
                std::lock_guard<std::mutex> lock(sdr_worker_mtx);
                opened = std::move(sdr_worker_source);
                err = sdr_worker_error;
            }
            if (sdr_worker.joinable())
                sdr_worker.join();
            sdr_worker_state = 0;

            if (!opened)
            {
                sdr_error.set_message(style::theme.red, _("Could not open device!"));
                logger->error("Could not open device! %s", err.c_str());
                return;
            }

            sdr_opened_name = sdr_worker_name;
            source_ptr = std::move(opened);
            set_frequency(frequency_hz);
            try_load_sdr_settings();
        }
    }

    void RecorderApplication::drawMenu()
    {
        poll_sdr_worker();

        // A probe can reveal a device (notably a USRP on Android after its USB permission is
        // granted) while another source, usually the File Source, is still open. Replacing the
        // open source has to happen here too; requiring an empty source_ptr left the new device
        // selected but unopened until the user switched sources by hand.
        if (sdr_auto_open_pending && sdr_worker_state.load() == 0)
        {
            sdr_auto_open_pending = false;
            logger->debug("Auto-opening selected SDR " + sources[sdr_select_id].name);
            start_sdr_open(sdr_select_id);
        }

        bool assume_started = is_started;
        if (ImGui::CollapsingHeader(_("Source"), tracking_started_cli ? ImGuiTreeNodeFlags_None : ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Spacing();
            if (assume_started)
                style::beginDisabled();
            if (ImGui::Combo("##Source", &sdr_select_id, sdr_select_string.c_str()))
            {
                sdr_wanted_name = (sdr_select_id >= 0 && sdr_select_id < (int)sources.size()) ? sources[sdr_select_id].name : "";
                // Opening has to happen off the frame loop: it talks to the hardware, and
                // on Android libusb blocks in a USB permission dialog until it is answered.
                start_sdr_open(sdr_select_id);
            }
            ImGui::SameLine();
            // Refresh on button press, or when the Android USB-permission callback flagged it (the
            // one-shot flag is cleared here via exchange, so it triggers exactly once).
            if (ImGui::Button(u8" \uead2 ") || (!assume_started && take_sdr_refresh_request()))
            {
                // Same reason: enumeration probes every plugin and blocks on the hardware.
                start_sdr_probe();
            }
            /*
            if (ImGui::IsItemHovered())
                {
                    ImGui::BeginTooltip();
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                    ImGui::TextUnformatted("Refresh source list");
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
            */

            ImGui::InputInt(_("Decimation##recorderdecimation"), &current_decimation);
            if (current_decimation < 1)
                current_decimation = 1;

            bool disableLO = satdump_cfg.main_cfg["user_interface"]["lock_xconverter_input"]["value"];
            if (assume_started && !disableLO)
                style::endDisabled();

            bool pushed_color_xconv = xconverter_frequency != 0;
            if (pushed_color_xconv)
                ImGui::PushStyleColor(ImGuiCol_Text, style::theme.green.Value);

            if (ImGui::InputDouble(_("MHz (LO offset)##downupconverter"), &xconverter_frequency))
                set_frequency(frequency_hz);

            if (pushed_color_xconv)
                ImGui::PopStyleColor();

            if (assume_started && disableLO)
                style::endDisabled();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (widgets::FrequencyInput("Hz##mainfreq", &frequency_hz))
                set_frequency(frequency_hz);

            ImGui::Spacing();
            source_ptr->drawControlUI();

            if (!assume_started)
            {
                if (ImGui::Button(_("Start")))
                    start();
            }
            else
            {
                if (ImGui::Button(_("Stop")))
                    stop();
            }

            sdr_error.draw();
        }

        if (ImGui::CollapsingHeader(_("FFT"), tracking_started_cli ? ImGuiTreeNodeFlags_None : ImGuiTreeNodeFlags_DefaultOpen))
        {
            // An FFT larger than the per-line window is pure zero padding: beyond rbuffer_rate the
            // input buffer is never written, so FFTW transforms zeros. It costs proportionally more
            // CPU for no extra resolution, and picking it by accident is what makes a 30 fps / 7.5 MSPS
            // setup stutter. So show the cost in the list itself, before it can be selected.
            const uint64_t cur_samplerate = get_samplerate();
            const int cur_window = (cur_samplerate > 0 && fft_rate > 0) ? (int)(cur_samplerate / fft_rate) : 0;

            std::string fft_size_items;
            for (int s : fft_sizes_lut)
            {
                char entry[64];
                // 15% headroom: at 7.5 MSPS / 30 fps the window is 250000, so 262144 is only 5%
                // padded and labelling it "x1.0" would be noise, while 524288 (x2.1) is not.
                if (cur_window > 0 && (double)s / cur_window >= 1.15)
                    snprintf(entry, sizeof(entry), "%d  (padded x%.1f)", s, (double)s / cur_window);
                else
                    snprintf(entry, sizeof(entry), "%d", s);
                fft_size_items += entry;
                fft_size_items += '\0';
            }

            if (ImGui::Combo(_("FFT Size"), &selected_fft_size, fft_size_items.c_str()))
            {
                fft_size = fft_sizes_lut[selected_fft_size];

                apply_fft_settings();

                logger->info("Set FFT size to %d", fft->get_fft_size());
            }

            int old_rate = fft_rate;
            ImGui::InputInt(_("FFT Rate"), &fft_rate);
            if (fft_rate <= 0)
                fft_rate = old_rate;
            // set_fft_settings tears down and reallocates the whole transform while holding fft_mutex,
            // so applying it per keystroke made typing a rate freeze the UI for seconds at large sizes.
            // Apply once the edit is committed instead.
            else if (ImGui::IsItemDeactivatedAfterEdit())
            {
                fft_size = fft_sizes_lut[selected_fft_size];
                apply_fft_settings();
                waterfall_plot->set_rate(fft_rate, waterfall_rate);
                logger->info("Set FFT rate to %d", fft_rate);
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && fft_rate < waterfall_rate)
            {
                waterfall_rate = fft_rate;
                waterfall_plot->set_rate(fft_rate, waterfall_rate);
                logger->info("Set Waterfall rate to %d", waterfall_rate);
            }
            old_rate = waterfall_rate;
            if (ImGui::InputInt(_("Waterfall Rate"), &waterfall_rate))
            {
                if (waterfall_rate <= 0)
                    waterfall_rate = old_rate;
                else
                {
                    waterfall_plot->set_rate(fft_rate, waterfall_rate);
                    logger->info("Set Waterfall rate to %d", waterfall_rate);
                }
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && waterfall_rate > fft_rate)
            {
                fft_rate = waterfall_rate;
                apply_fft_settings();
                waterfall_plot->set_rate(fft_rate, waterfall_rate);
                logger->info("Set FFT rate to %d", fft_rate);
            }
            widgets::SteppedSliderFloat(_("FFT Max"), &fft_plot->scale_max, -160, 150);
            widgets::SteppedSliderFloat(_("FFT Min"), &fft_plot->scale_min, -160, 150);
            widgets::SteppedSliderFloat(_("Avg Num"), &fft->avg_num, 1, 500, 1);
            if (ImGui::Combo(_("Palette"), &selected_waterfall_palette, waterfall_palettes_str.c_str()))
                waterfall_plot->set_palette(waterfall_palettes[selected_waterfall_palette]);
            ImGui::Checkbox(_("Show Waterfall"), &show_waterfall);
            ImGui::Checkbox(_("Frequency Scale"), &fft_plot->enable_freq_scale);
        }

        if (fft_plot->scale_max < fft_plot->scale_min)
        {
            fft_plot->scale_min = waterfall_plot->scale_min;
            fft_plot->scale_max = waterfall_plot->scale_max;
        }
        else if (fft_plot->scale_min > fft_plot->scale_max)
        {
            fft_plot->scale_min = waterfall_plot->scale_min;
            fft_plot->scale_max = waterfall_plot->scale_max;
        }
        else
        {
            waterfall_plot->scale_min = fft_plot->scale_min;
            waterfall_plot->scale_max = fft_plot->scale_max;
        }

        if (ImGui::CollapsingHeader(_("Processing")))
        {
            // Settings & Selection menu
            bool assume_processing = is_processing;
            if (assume_processing)
                style::beginDisabled();
            pipeline_selector.renderSelectionBox(ImGui::GetContentRegionAvail().x);
            if (!automated_live_output_dir)
                pipeline_selector.drawMainparamsLive();
            pipeline_selector.renderParamTable();
            if (assume_processing)
                style::endDisabled();

            // Preset Menu
            if (pipeline_selector.selected_pipeline.preset.frequencies.size() > 0)
            {
                if (ImGui::BeginCombo(_("Freq###presetscombo"), pipeline_selector.selected_pipeline.preset.frequencies[pipeline_preset_id].second == frequency_hz
                                                                    ? pipeline_selector.selected_pipeline.preset.frequencies[pipeline_preset_id].first.c_str()
                                                                    : ""))
                {
                    for (int n = 0; n < (int)pipeline_selector.selected_pipeline.preset.frequencies.size(); n++)
                    {
                        const bool is_selected = (pipeline_preset_id == n);
                        if (ImGui::Selectable(pipeline_selector.selected_pipeline.preset.frequencies[n].first.c_str(), is_selected))
                        {
                            pipeline_preset_id = n;

                            if (pipeline_selector.selected_pipeline.preset.frequencies[pipeline_preset_id].second != 0)
                            {
                                frequency_hz = pipeline_selector.selected_pipeline.preset.frequencies[pipeline_preset_id].second;
                                set_frequency(frequency_hz);
                            }
                        }

                        if (is_selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
            }

            if (!assume_started)
                style::beginDisabled();

            bool assume_stopping_processing = is_stopping_processing;
            if (!assume_processing)
            {
                if (ImGui::Button(_("Start###startprocessing")))
                    start_processing();
            }
            else if (assume_stopping_processing)
            {
                style::beginDisabled();
                ImGui::Button(_("Stopping...##stoppingprocessing"));
                style::endDisabled();
            }
            else
            {
                if (ImGui::Button(_("Stop##stopprocessing")))
                    ui_thread_pool.push([=](int) { stop_processing(); });
            }

            error.draw();

            if (!assume_started)
                style::endDisabled();
        }

        if (ImGui::CollapsingHeader(_("Recording")))
        {
            bool assume_recording = is_recording;
            if (assume_recording)
                style::beginDisabled();

            if (baseband_format.draw_record_combo(_("Format##basebandrecordformat")))
                file_sink->set_output_sample_type(baseband_format);

            if (assume_recording)
                style::endDisabled();

            uint64_t file_written = file_sink->get_written();
            uint64_t estimated_available = 0;
            if (file_written <= disk_available)
                estimated_available = disk_available - file_written;

            if (file_written < 1e9)
                ImGui::Text(_("Size : %.2f MB"), file_written / 1e6);
            else
                ImGui::Text(_("Size : %.2f GB"), file_written / 1e9);

            // Write rate: instant (smoothed over UI frames) and average since recording started.
            // Both, because they fail differently - a dying disk keeps a good average while the
            // instant rate collapses, and a driver backlog shows a big instant burst with a
            // lagging average. The file size alone shows neither. Advanced mode only: this is
            // diagnostic detail rather than something the panel needs to show everyone.
            if (!is_recording)
            {
                write_rate_start_time = 0.0;
                write_rate_now = 0;
                write_rate_avg_shown = 0;
                write_rate_avg_time = 0;
            }
            else if (satdump::settings::advanced_mode)
            {
                double now_t = ImGui::GetTime();
                if (write_rate_start_time == 0.0)
                {
                    write_rate_start_time = now_t;
                    write_rate_start_bytes = file_written;
                    write_rate_last_time = now_t;
                    write_rate_last_bytes = file_written;
                    write_rate_now = 0;
                    write_rate_avg_shown = 0;
                    write_rate_avg_time = now_t;
                }

                double dt = now_t - write_rate_last_time;
                if (dt >= 0.1)
                {
                    float instant = (file_written - write_rate_last_bytes) / dt;
                    // Light smoothing so the number is readable, but still reacts within ~1 frame.
                    write_rate_now = write_rate_now * 0.6f + instant * 0.4f;
                    write_rate_last_time = now_t;
                    write_rate_last_bytes = file_written;
                }

                double total_dt = now_t - write_rate_start_time;

                // Cumulative average on a 1 Hz refresh: per-frame it churns far faster than it can
                // be read (a single block over a sub-second denominator swings it wildly).
                if (now_t - write_rate_avg_time >= 1.0)
                {
                    write_rate_avg_shown = (file_written - write_rate_start_bytes) / total_dt;
                    write_rate_avg_time = now_t;
                }

                // Hold the average back for the first couple of seconds, before that it is noise.
                if (total_dt >= 2.0)
                    ImGui::Text(_("Write : %.2f MB/s (avg %.2f MB/s)"), write_rate_now / 1e6, write_rate_avg_shown / 1e6);
                else
                    ImGui::Text(_("Write : %.2f MB/s"), write_rate_now / 1e6);

                // What the selected format should sustain at the current samplerate, so the
                // difference between "disk is slower than the radio" and "all is well" is obvious.
                double expected_rate = 0;
                switch (baseband_format)
                {
                case dsp::CF_32:
                case dsp::CS_32:
                    expected_rate = 8.0 * get_samplerate();
                    break;
                case dsp::CS_16:
                case dsp::WAV_16:
                    expected_rate = 4.0 * get_samplerate();
                    break;
                case dsp::CS_8:
                case dsp::CU_8:
                    expected_rate = 2.0 * get_samplerate();
                    break;
                default:
                    break;
                }
                if (expected_rate > 0)
                    ImGui::Text(_("Expected: %.2f MB/s"), expected_rate / 1e6);
            }

            ImGui::Text(_("Free Space: %.2f GB"), estimated_available / pow(1024, 3));

            int timeleft;
            switch (baseband_format)
            {
            case dsp::CF_32:
            case dsp::CS_32:
                timeleft = estimated_available / (8 * get_samplerate());
                break;
            case dsp::CS_16:
            case dsp::WAV_16:
                timeleft = estimated_available / (4 * get_samplerate());
                break;
            case dsp::CS_8:
            case dsp::CU_8:
                timeleft = estimated_available / (2 * get_samplerate());
                break;
            default:
                // Silence GCC warns
                timeleft = 0;
                break;
            }
#ifdef BUILD_ZIQ
            if (baseband_format != dsp::ZIQ)
#endif
            {
#ifdef BUILD_ZIQ2
                if (baseband_format != dsp::ZIQ2)
#endif
                {
                    if (is_recording && remaining_disk_space_time > timeleft && !been_warned)
                    {
                        logger->warn(_("!!!!WARNING - LOW AMOUNT OF FREE DISK SPACE!!!!"));
                        been_warned = true;
                    }

                    int day = timeleft / (24 * 3600);

                    timeleft = timeleft % (24 * 3600);
                    int hour = timeleft / 3600;

                    timeleft %= 3600;
                    int minutes = timeleft / 60;

                    timeleft %= 60;
                    int seconds = timeleft;
                    ImGui::Text(_("Time left: %02d:%02d:%02d:%02d"), day, hour, minutes, seconds);
                }
            }

#ifdef BUILD_ZIQ
            if (baseband_format == dsp::ZIQ)
            {
                if (file_sink->get_written_raw() < 1e9)
                    ImGui::Text(_("Size (raw) : %.2f MB"), file_sink->get_written_raw() / 1e6);
                else
                    ImGui::Text(_("Size (raw) : %.2f GB"), file_sink->get_written_raw() / 1e9);
            }
#endif

            ImGui::Text(_("File : %s"), recorder_filename.c_str());

            ImGui::Spacing();

            if (!assume_recording)
                ImGui::TextColored(style::theme.red, _("IDLE"));
            else
                ImGui::TextColored(style::theme.green, _("RECORDING"));

            ImGui::Spacing();

            if (!assume_recording)
            {
                if (ImGui::Button(_("Start###startrecording")))
                    start_recording();
            }
            else
            {
                if (ImGui::Button(_("Stop##stoprecording")))
                    stop_recording();
            }
        }

        show_tracking = ImGui::CollapsingHeader(_("Tracking"), tracking_started_cli ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
        if (show_tracking)
        {
            try_init_tracking_widget();
            tracking_widget->render();
        }

        if (ImGui::CollapsingHeader(_("VFOs")))
        {
            vfos_mtx.lock();
            std::string to_delete = "";
            if (vfo_list.size() == 0)
            {
                const char *no_vfo_text = _("No Active VFOs");
                ImGui::SetCursorPosX(ImGui::GetContentRegionAvail().x / 2 - ImGui::CalcTextSize(no_vfo_text).x / 2);
                ImGui::TextDisabled("%s", no_vfo_text);
            }
            else
            {
                for (auto &vfo : vfo_list)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, style::theme.green.Value);
                    ImGui::SeparatorText(vfo.name.c_str());
                    ImGui::PopStyleColor();
                    ImGui::BulletText(_("Frequency: %s"), format_notated(vfo.freq, "Hz").c_str());
                    if (vfo.selected_pipeline.id != "")
                    {
                        ImGui::BulletText(_("Pipeline: %s"), vfo.selected_pipeline.id.c_str());
                        ImGui::BulletText(_("Directory: %s"), vfo.output_dir.c_str());
                    }
                    else if (vfo.file_sink)
                    {
                        if (vfo.file_sink->get_written() < 1e9)
                            ImGui::BulletText(_("IQ Size: %.2f MB"), vfo.file_sink->get_written() / 1e6);
                        else
                            ImGui::BulletText(_("IQ Size: %.2f GB"), vfo.file_sink->get_written() / 1e9);
                    }
                    ImGui::Spacing();
                    if (ImGui::Button(std::string(_("Stop##") + vfo.id).c_str(), ImVec2(ImGui::GetContentRegionAvail().x, 0)))
                        to_delete = vfo.id;
                }
            }
            vfos_mtx.unlock();
            if (to_delete != "")
                del_vfo(to_delete);
#if 0
            if (ImGui::Button("Add Test"))
            {
                int idp = 0;
                for (int n = 0; n < (int)pipeline::pipelines.size(); n++)
                {
                    if ("meteor_m2-x_lrpt" == pipeline::pipelines[n].id)
                        idp = n;
                }

                add_vfo_live("meteor_test", "Meteor Test", 137.9e6, pipeline::pipelines[idp], {});
            }

            if (ImGui::Button("Del Test"))
            {
                del_vfo("meteor_test");
            }
#endif
        }

        if (ImGui::CollapsingHeader(_("Debug")))
        {
            if (constellation_debug == nullptr)
                constellation_debug = new widgets::ConstellationViewer();
            if (is_started)
                constellation_debug->pushComplex(source_ptr->output_stream->readBuf, 256);
            constellation_debug->draw();
        }

        eventBus->fire_event<RecorderDrawPanelEvent>({});
    }

    void RecorderApplication::drawContents(ImVec2 win_size)
    {
        if (rdas_filler_detected.exchange(false))
        {
            logger->warn("RDAS filler detected; stopping pass early");
            stop_processing();
            stop_recording();
        }

        float right_width = win_size.x;
        float wf_size = win_size.y;
        float left_width = ImGui::GetCursorPosX();

        float recorder_size_x = right_width;

        float _live_height = 250;

        float wf_size_offset = 0;
        if (is_processing && !processing_modules_floating_windows)
            wf_size_offset = _live_height * ui_scale;
        if (vfo_list.size() > 0)
        {
            wf_size_offset = 270 * ui_scale;
            _live_height = 270;
        }

        wf_size = win_size.y - wf_size_offset; // + 13 * ui_scale;

        // float wf_size_offset = 0;
        // if (is_processing && !processing_modules_floating_windows)
        //     wf_size_offset = 250 * ui_scale;
        // if (vfo_list.size() > 0)
        //     wf_size_offset = 270 * ui_scale;

        // ImVec2 recorder_size = ImGui::GetContentRegionAvail();
        // float wf_size_offset = 0;
        // if (is_processing && !processing_modules_floating_windows)
        //     wf_size_offset = 250 * ui_scale;
        // if (vfo_list.size() > 0)
        //     wf_size_offset = 270 * ui_scale;
        // float wf_size = recorder_size.y - wf_size_offset; // + 13 * ui_scale;

        {
            ImGui::BeginChild("RecorderFFT", {right_width, wf_size}, false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                waterfall_ratio = std::clamp(waterfall_ratio, 0.15f, 0.85f);

                float wf_height = std::max(1.0f, wf_size * (1.0f - waterfall_ratio) + 15 * ui_scale);
                float wfft_widht = right_width - 9 * ui_scale;
#ifdef __ANDROID__
                int offset = 8;
#else
                int offset = 30;
#endif
                // Keep #fft and waterfall horizontally aligned across all ui_scale factors
                float target_fft_win_h = show_waterfall ? waterfall_ratio * wf_size : wf_size;
                // Refit when the panel height changes (resize/orientation), and when Show Waterfall
                // toggles. Keying off the toggle rather than target_fft_win_h matters: during a
                // ResizeY drag the ratio changes every frame, so comparing heights would call
                // SetNextWindowSize continuously and cut the drag short (seen on Android touch).
                if (std::abs(wf_size - last_wf_size) > 1.0f || show_waterfall != last_show_waterfall)
                {
                    // Update ImGui's cached ResizeY window height when orientation or panel height changes
                    ImGui::SetNextWindowSize(ImVec2(right_width + offset * ui_scale, target_fft_win_h));
                    last_wf_size = wf_size;
                    last_show_waterfall = show_waterfall;
                }
                // Stop the ResizeY drag at the same ratio the plot and waterfall are laid out with.
                // Without this the child keeps growing past the clamp while the plot stays at 85%,
                // leaving a gap between the two.
                if (show_waterfall)
                    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0.15f * wf_size), ImVec2(FLT_MAX, 0.85f * wf_size));
                ImGui::SetCursorScreenPos(ImVec2(left_width + 8 * ui_scale, 25 * ui_scale));
                if (ImGui::BeginChild("#fft", ImVec2((right_width + offset * ui_scale), target_fft_win_h), ImGuiChildFlags_ResizeY,
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_NoScrollbar |
                                          ImGuiWindowFlags_NoScrollWithMouse))
                {
                    float fft_plot_x = ImGui::GetCursorScreenPos().x;
                    // Fill whatever height the child actually has, rather than recomputing it from
                    // waterfall_ratio: if the two ever disagree the plot would leave a gap.
                    float fft_draw_h = std::max(1.0f, ImGui::GetContentRegionAvail().y);
                    fft_plot->draw({float(wfft_widht), fft_draw_h});
                    if (show_waterfall && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                        waterfall_ratio = std::clamp(ImGui::GetWindowHeight() / wf_size, 0.15f, 0.85f);
                    if (ImGui::IsWindowHovered())
                    {
                        ImVec2 mouse_pos = ImGui::GetMousePos();
                        float ratio = (mouse_pos.x - fft_plot_x) / float(wfft_widht) - 0.5f;
                        ImGui::SetTooltip(
                            "%s",
                            ((ratio >= 0 ? "" : "- ") + format_notated(abs(ratio) * get_samplerate(), "Hz\n") + format_notated(source_ptr->get_frequency() + ratio * get_samplerate(), "Hz")).c_str());
                    }

                    ImGui::EndChild();
                }

                if (show_waterfall)
                {
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 8 * ui_scale);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4 * ui_scale);
                    waterfall_plot->draw({wfft_widht, wf_height}, is_started);
                }
            }
            ImGui::EndChild();
        }

        if (vfo_list.size() > 0)
        {
            const std::string focus_tab = takeFocusTab();
            if (ImGui::BeginTabBar("VFO TabBar", ImGuiTabBarFlags_None))
            {
                if (is_processing)
                {
                    if (ImGui::BeginTabItem(_("Live Processing"), nullptr, focus_tab == "##live" ? ImGuiTabItemFlags_SetSelected : 0))
                    {
                        float y_pos = ImGui::GetCursorPosY(); //+ 35 * ui_scale;
                        float live_width = recorder_size_x + 16 * ui_scale;
                        float live_height = _live_height * ui_scale;
                        std::vector<std::shared_ptr<pipeline::ProcessingModule>> live_modules;
                        {
                            std::lock_guard<std::mutex> lck(live_pipeline_mtx);
                            if (live_pipeline)
                                live_modules = live_pipeline->modules;
                        }
                        float winwidth = live_modules.size() > 0 ? live_width / live_modules.size() : live_width;
                        float currentPos = ImGui::GetCursorPosX();
                        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
                        for (std::shared_ptr<pipeline::ProcessingModule> &module : live_modules)
                        {
                            ImGui::SetNextWindowPos({currentPos, y_pos});
                            ImGui::SetNextWindowSize({(float)winwidth, (float)live_height});
                            module->drawUI(false);
                            currentPos += winwidth;

                            // if (ImGui::GetCurrentContext()->last_window != NULL)
                            //     currentPos += ImGui::GetCurrentContext()->last_window->Size.x;
                            //  logger->info(ImGui::GetCurrentContext()->last_window->Name);
                        }
                        ImGui::PopStyleColor();
                        ImGui::EndTabItem();
                    }
                }

                vfos_mtx.lock();
                for (auto &vfo : vfo_list)
                {
                    if (ImGui::BeginTabItem(vfo.name.c_str(), nullptr, vfo.id == focus_tab ? ImGuiTabItemFlags_SetSelected : 0))
                    {
                        if (vfo.selected_pipeline.id != "")
                        {
                            float y_pos = ImGui::GetCursorPosY(); //+ 35 * ui_scale;
                            float live_width = recorder_size_x + 16 * ui_scale;
                            float live_height = _live_height * ui_scale;
                            float winwidth = vfo.live_pipeline->modules.size() > 0 ? live_width / vfo.live_pipeline->modules.size() : live_width;
                            float currentPos = ImGui::GetCursorPosX();
                            ;
                            ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
                            for (std::shared_ptr<pipeline::ProcessingModule> &module : vfo.live_pipeline->modules)
                            {
                                ImGui::SetNextWindowPos({currentPos, y_pos});
                                ImGui::SetNextWindowSize({(float)winwidth, (float)live_height});
                                module->drawUI(false);
                                currentPos += winwidth;

                                // if (ImGui::GetCurrentContext()->last_window != NULL)
                                //     currentPos += ImGui::GetCurrentContext()->last_window->Size.x;
                                //  logger->info(ImGui::GetCurrentContext()->last_window->Name);
                            }
                            ImGui::PopStyleColor();
                        }
                        ImGui::EndTabItem();
                    }
                }
                vfos_mtx.unlock();

                ImGui::EndTabBar();
            }
        }
        else if (is_processing)
        {
            std::vector<std::shared_ptr<pipeline::ProcessingModule>> live_modules;
            {
                std::lock_guard<std::mutex> lck(live_pipeline_mtx);
                if (live_pipeline)
                    live_modules = live_pipeline->modules;
            }

            if (processing_modules_floating_windows)
            {
                for (std::shared_ptr<pipeline::ProcessingModule> &module : live_modules)
                    module->drawUI(true);
            }
            else
            {
                float y_pos = ImGui::GetCursorPosY(); //+ 35 * ui_scale;
                float live_width = recorder_size_x + 16 * ui_scale;
                float live_height = _live_height * ui_scale;
                float winwidth = live_modules.size() > 0 ? live_width / live_modules.size() : live_width;
                float currentPos = ImGui::GetCursorPosX();
                ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
                for (std::shared_ptr<pipeline::ProcessingModule> &module : live_modules)
                {
                    ImGui::SetNextWindowPos({currentPos, y_pos});
                    ImGui::SetNextWindowSize({(float)winwidth, (float)live_height});
                    module->drawUI(false);
                    currentPos += winwidth;

                    // if (ImGui::GetCurrentContext()->last_window != NULL)
                    //     currentPos += ImGui::GetCurrentContext()->last_window->Size.x;
                    //  logger->info(ImGui::GetCurrentContext()->last_window->Name);
                }
                ImGui::PopStyleColor();
            }
        }

        // Keyboard shortcuts
        {
            // FFT
            if (ImGui::IsKeyDown(ImGuiKey_ReservedForModShift) && ImGui::IsKeyDown(ImGuiKey_X))
            {
                if (ImGui::IsKeyDown(ImGuiKey_DownArrow))
                    fft_plot->scale_max -= 0.5;
                else if (ImGui::IsKeyDown(ImGuiKey_UpArrow))
                    fft_plot->scale_max += 0.5;
                else if (ImGui::IsKeyDown(ImGuiKey_LeftArrow))
                    fft_plot->scale_min -= 0.5;
                else if (ImGui::IsKeyDown(ImGuiKey_RightArrow))
                    fft_plot->scale_min += 0.5;
#if 0
                else if (ImGui::IsKeyDown(ImGuiKey_PageUp))
                    fft->avg_rate += 0.001;
                else if (ImGui::IsKeyDown(ImGuiKey_PageDown))
                    fft->avg_rate -= 0.001;

                if (fft->avg_rate > 0.99)
                    fft->avg_rate = 0.99;
                else if (fft->avg_rate < 0.01)
                    fft->avg_rate = 0.01;
#endif
            }
        }
    }
}; // namespace satdump
