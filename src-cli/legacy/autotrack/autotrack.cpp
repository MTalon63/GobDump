#include "autotrack.h"
#include "init.h"
#include "logger.h"
#include "common/tracking/scheduler/rdas_filler.h"
#include "common/utils.h"
#include "core/config.h"
#include "core/plugin.h"
#include "utils/time.h"
#include <cstdio>

AutoTrackApp::AutoTrackApp(nlohmann::json settings, nlohmann::json parameters, std::string output_folder)
    : d_settings(settings), d_parameters(parameters), d_output_folder(output_folder)
{
    satdump::eventBus->register_handler<satdump::events::RDASFillerEvent>(
        [this](const satdump::events::RDASFillerEvent &evt)
        { rdas_filler_detected.store(evt.filler); });

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// Initial settings parsing
    ///////////////////////////////////////////////////////////////////////////////////

    uint64_t samplerate;
    uint64_t initial_frequency;
    std::string handler_id;
    std::string hdl_dev_id;

    try
    {
        samplerate = parameters["samplerate"].get<uint64_t>();
        initial_frequency = parameters["initial_frequency"].get<uint64_t>();
        handler_id = parameters["source"].get<std::string>();
        if (parameters.contains("source_id"))
            hdl_dev_id = parameters["source_id"].get<std::string>();
    }
    catch (std::exception &e)
    {
        logger->error("Error parsing arguments! %s", e.what());
        exit(1);
    }

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// SDR Search
    ///////////////////////////////////////////////////////////////////////////////////

    dsp::registerAllSources();
    std::vector<dsp::SourceDescriptor> source_tr = dsp::getAllAvailableSources();

    for (dsp::SourceDescriptor src : source_tr)
        logger->debug("Device " + src.name);

    // Try to find it and check it's usable
    bool src_found = false;
    for (dsp::SourceDescriptor src : source_tr)
    {
        if (handler_id == src.source_type)
        {
            if (parameters.contains("source_id"))
            {
                if (hdl_dev_id == src.unique_id)
                {
                    selected_src = src;
                    src_found = true;
                }
            }
            else
            {
                selected_src = src;
                src_found = true;
            }
        }
    }

    if (!src_found)
    {
        logger->error("Could not find a handler for source type : %s!", handler_id.c_str());
        exit(1);
    }

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// SDR Open & Init, Main DSP Setup
    ///////////////////////////////////////////////////////////////////////////////////

    // SDR
    source_ptr = getSourceFromDescriptor(selected_src);
    source_ptr->open();

    set_frequency(initial_frequency);

    source_ptr->set_samplerate(samplerate);
    source_ptr->set_settings(parameters);

    // Splitter
    splitter = std::make_unique<dsp::SplitterBlock>(source_ptr->output_stream);
    splitter->set_main_enabled(false);
    splitter->add_output("record");
    splitter->add_output("live");

    // FFT resolution precedence: per-run parameters, then global "web_fft" config, then hardcoded defaults
    satdump::config::WebFFTSettings web_fft_cfg = satdump::satdump_cfg.getValueFromWebFFT();
    // Store the resolved flag on the member so the web layer gates on the SAME value as the constructor
    fft_enabled = parameters.contains("fft_enable") ? parameters["fft_enable"].get<bool>() : web_fft_cfg.enable;
    if (fft_enabled)
    {
        fft_size = parameters.contains("fft_size") ? parameters["fft_size"].get<int>() : web_fft_cfg.size;
        if (fft_size <= 0)
            fft_size = web_fft_cfg.size;
        fft_rate = parameters.contains("fft_rate") ? parameters["fft_rate"].get<int>() : web_fft_cfg.rate;
        fft_min = parameters.contains("fft_min") ? parameters["fft_min"].get<float>() : web_fft_cfg.scale_min;
        fft_max = parameters.contains("fft_max") ? parameters["fft_max"].get<float>() : web_fft_cfg.scale_max;
        fft_avg = parameters.contains("fft_avgn") ? parameters["fft_avgn"].get<float>() : web_fft_cfg.avg;

        splitter->add_output("fft");
        fft = std::make_unique<dsp::FFTPanBlock>(splitter->get_output("fft"));
        fft->set_fft_settings(fft_size, samplerate, fft_rate);
        fft->avg_num = fft_avg;

        fft_plot = std::make_unique<satdump::widgets::FFTPlot>(fft->output_stream->writeBuf, fft_size, fft_min, fft_max, 40);
        logger->critical("FFT GOOD!");
        fft->start();
    }

    file_sink = std::make_shared<dsp::FileSinkBlock>(splitter->get_output("record"));
    file_sink->start();

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// Tracking modules init
    ///////////////////////////////////////////////////////////////////////////////////

    double qth_lon = settings["qth"]["lon"];
    double qth_lat = settings["qth"]["lat"];
    double qth_alt = settings["qth"]["alt"];

    // That QTH governs: a headless station may point from somewhere other than the machine running
    // the GUI. But 0, 0 is never usable, and a config exported before the position was entered
    // leaves exactly that, so fall back to the saved position instead of pointing from null island.
    if (qth_lat == 0.0 && qth_lon == 0.0)
    {
        double s_lon = satdump::satdump_cfg.getValueFromSatDumpGeneral<double>("qth_lon");
        double s_lat = satdump::satdump_cfg.getValueFromSatDumpGeneral<double>("qth_lat");
        double s_alt = satdump::satdump_cfg.getValueFromSatDumpGeneral<double>("qth_alt");

        if (s_lat != 0.0 || s_lon != 0.0)
        {
            qth_lon = s_lon;
            qth_lat = s_lat;
            qth_alt = s_alt;
            printf("QTH is 0, 0 in this config file - using the position saved in settings.json.\n");
            logger->trace("QTH is 0, 0 in the config; using the one from settings instead");
        }
    }

    // The coordinates go to the console only, never through the logger. A headless autotrack run
    // needs to be able to confirm which QTH it is actually pointing from, but a station position is
    // personal data and must not travel inside the log file that users attach to bug reports.
    // The log keeps the non-identifying part: whether it was set at all.
    if (qth_lat == 0.0 && qth_lon == 0.0)
    {
        printf("WARNING: QTH is 0, 0 both in this config file and in settings.json - pass predictions "
               "and pointing will be wrong.\n");
        logger->warn("QTH is not set (0, 0) in the config nor in settings - pass predictions and pointing "
                     "will be wrong");
    }
    else
    {
        printf("Using QTH lon %.6f lat %.6f alt %.1f m\n", qth_lon, qth_lat, qth_alt);
        logger->trace("QTH loaded from settings");
    }

    // Init Obj Tracker & scheduler
    object_tracker.setQTH(qth_lon, qth_lat, qth_alt);
    auto_scheduler.setQTH(qth_lon, qth_lat, qth_alt);

    // Other config for the tracker and scheduler
    std::vector<satdump::TrackedObject> enabled_satellites = settings["tracked_objects"];
    nlohmann::json rotator_algo_cfg;
    if (settings["tracking"].contains("rotator_algo"))
        rotator_algo_cfg = settings["tracking"]["rotator_algo"];

    auto_scheduler.setTracked(enabled_satellites);
    object_tracker.setRotatorConfig(rotator_algo_cfg);
    auto_scheduler.setAutoTrackCfg(getValueOrDefault<satdump::AutoTrackCfg>(settings["tracking"]["autotrack_cfg"], satdump::AutoTrackCfg()));

    setup_schedular_callbacks();

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// Optional source start
    ///////////////////////////////////////////////////////////////////////////////////

    if (!auto_scheduler.getAutoTrackCfg().stop_sdr_when_idle)
        start_device();

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// Rotator Setup & Start autotrack
    ///////////////////////////////////////////////////////////////////////////////////

    rotator_handler = std::make_shared<rotator::RotctlHandler>();

    if (settings["tracking"].contains("rotator_type"))
    {
        auto options = rotator::getRotatorHandlerOptions();
        for (auto &opt : options)
            if (opt.name == settings["tracking"]["rotator_type"].get<std::string>())
                rotator_handler = opt.construct();
    }

    if (rotator_handler)
    {
        try
        {
            // The rotator endpoint may appear in three places; the GUI's own export writes the
            // first one. This used to look only for "rotator_cfg", so a config produced by the
            // GUI export was silently ignored and the handler fell back to its built-in default
            // of 127.0.0.1:4533 (the catch below swallowed the resulting exception).
            //   tracking.rotator_config.<handler_id>.{address,port}
            //   tracking.rotator_config.{address,port}
            //   tracking.rotator_cfg.{address,port}   (older spelling, still accepted)
            nlohmann::json rotator_cfg;

            if (settings["tracking"].contains("rotator_config"))
            {
                rotator_cfg = settings["tracking"]["rotator_config"];
                if (rotator_cfg.contains(rotator_handler->get_id()))
                    rotator_cfg = rotator_cfg[rotator_handler->get_id()];
            }
            else if (settings["tracking"].contains("rotator_cfg"))
                rotator_cfg = settings["tracking"]["rotator_cfg"];

            if (rotator_cfg.is_object())
            {
                rotator_handler->set_settings(rotator_cfg);
                nlohmann::json applied = rotator_handler->get_settings();
                logger->info("Rotator: %s:%d", applied["address"].get<std::string>().c_str(), applied["port"].get<int>());
            }
            else
                logger->warn("No rotator_config found in tracking settings, using defaults");
        }
        catch (std::exception &e)
        {
            logger->error("Error applying rotator settings: %s", e.what());
        }

        rotator_handler->connect();
        // rotator_handler->set_pos(0, 0);
        object_tracker.setRotator(rotator_handler);
        // object_tracker.setRotatorReqPos(0, 0);
        object_tracker.setRotatorEngaged(true);
        object_tracker.setRotatorTracking(true);
    }

    // Finally, start
    auto_scheduler.start();
    auto_scheduler.setEngaged(true, satdump::getTime());

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// WebServer
    ///////////////////////////////////////////////////////////////////////////////////

    setup_webserver();

    ///////////////////////////////////////////////////////////////////////////////////
    ///////////////// Experimental - Net Forward
    ///////////////////////////////////////////////////////////////////////////////////

    if (parameters.contains("net_fwd_address") && parameters.contains("net_fwd_port"))
    {
        std::string mode = "udp";
        if (parameters.contains("net_fwd_mode"))
            mode = parameters["net_fwd_mode"];
        std::string address = parameters["net_fwd_address"];
        int port = parameters["net_fwd_port"];
        splitter->add_output("net_fwd");
        udp_sink = std::make_shared<dsp::NetSinkBlock>(splitter->get_output("net_fwd"), mode, (char *)address.c_str(), port);
        udp_sink->start();
        splitter->set_enabled("net_fwd", true);
    }
}

AutoTrackApp::~AutoTrackApp()
{
    stop_webserver();

retry_vfo:
    for (auto &vfo : vfo_list)
    {
        del_vfo(vfo.id);
        goto retry_vfo;
    }

    stop_processing();
    stop_device();
    source_ptr->close();
    splitter->input_stream = std::make_shared<dsp::stream<complex_t>>();
    splitter->stop();
    if (fft)
        fft->stop();
    if (file_sink)
        file_sink->stop();

    // Experimental
    if (udp_sink)
        udp_sink->stop();
}

void AutoTrackApp::setup_schedular_callbacks()
{
    auto_scheduler.eng_callback = [this](satdump::AutoTrackCfg, satdump::SatellitePass, satdump::TrackedObject obj)
    {
        // logger->critical(obj.norad);
        object_tracker.setObject(object_tracker.TRACKING_SATELLITE, obj.norad);
    };

    auto_scheduler.aos_callback = [this](satdump::AutoTrackCfg autotrack_cfg, satdump::SatellitePass, satdump::TrackedObject obj)
    {
        rdas_filler_detected.store(false);
        object_tracker.setObject(object_tracker.TRACKING_SATELLITE, obj.norad);

        if (autotrack_cfg.multi_mode || obj.downlinks.size() > 1)
        {
            for (auto &dl : obj.downlinks)
            {
                if (dl.live || dl.record)
                    if (!is_started)
                        start_device();

                if (dl.live)
                {
                    std::string id = std::to_string(obj.norad) + "_" + std::to_string(dl.frequency) + "_live";
                    std::string name = std::to_string(obj.norad);
                    if (satdump::db_keplers->get_from_norad(obj.norad).has_value())
                        name = satdump::db_keplers->get_from_norad(obj.norad)->name;
                    name += " - " + format_notated(dl.frequency, "Hz");
                    add_vfo_live(id, name, dl.frequency, dl.pipeline_selector->selected_pipeline, dl.pipeline_selector->getParameters());
                }

                if (dl.record)
                {
                    std::string id = std::to_string(obj.norad) + "_" + std::to_string(dl.frequency) + "_record";
                    std::string name = std::to_string(obj.norad);
                    if (satdump::db_keplers->get_from_norad(obj.norad).has_value())
                        name = satdump::db_keplers->get_from_norad(obj.norad)->name;
                    name += " - " + format_notated(dl.frequency, "Hz");
                    add_vfo_reco(id, name, dl.frequency, dl.baseband_format, dl.baseband_decimation);
                }
            }
        }
        else
        {
            if (obj.downlinks[0].live)
                stop_processing();
            if (obj.downlinks[0].record)
                stop_recording();

            if (obj.downlinks[0].live || obj.downlinks[0].record)
            {
                frequency_hz = obj.downlinks[0].frequency;
                if (is_started)
                    set_frequency(frequency_hz);
                else
                    start_device();

                // Catch situations where source could not start
                if (!is_started)
                {
                    logger->error("Could not start recorder/processor since the source could not be started!");
                    return;
                }
            }

            if (obj.downlinks[0].live)
            {
                pipeline_params = obj.downlinks[0].pipeline_selector->getParameters();
                selected_pipeline = obj.downlinks[0].pipeline_selector->selected_pipeline;
                start_processing();
            }

            if (obj.downlinks[0].record)
            {
                file_sink->set_output_sample_type(obj.downlinks[0].baseband_format);
                start_recording();
            }
        }
    };

    auto_scheduler.los_callback = [this](satdump::AutoTrackCfg autotrack_cfg, satdump::SatellitePass, satdump::TrackedObject obj)
    {
        if (autotrack_cfg.multi_mode || obj.downlinks.size() > 1)
        {
            for (auto &dl : obj.downlinks)
            {
                if (dl.live)
                {
                    std::string id = std::to_string(obj.norad) + "_" + std::to_string(dl.frequency) + "_live";
                    del_vfo(id);
                }

                if (dl.record)
                {
                    std::string id = std::to_string(obj.norad) + "_" + std::to_string(dl.frequency) + "_record";
                    del_vfo(id);
                }

                if (dl.live || dl.record)
                    if (is_started && vfo_list.size() == 0 && autotrack_cfg.stop_sdr_when_idle)
                        stop_device();
            }
        }
        else
        {
            if (obj.downlinks[0].record)
                stop_recording();
            if (obj.downlinks[0].live)
                stop_processing();
            if (autotrack_cfg.stop_sdr_when_idle)
                stop_device();
        }
    };
}
