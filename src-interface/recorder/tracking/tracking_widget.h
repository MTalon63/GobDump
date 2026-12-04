#pragma once

#include "common/geodetic/geodetic_coordinates.h"
#include "init.h"
#include "libs/predict/predict.h"
#include "nlohmann/json.hpp"
#include "nlohmann/json_utils.h"
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "common/tracking/obj_tracker/object_tracker.h"
#include "common/tracking/sat_finder/sat_finder_ui.h"
#include "common/tracking/scheduler/scheduler.h"
#include "import_export.h"

namespace satdump
{
    class TrackingWidget
    {
    private: // QTH Config
        double qth_lon = 0;
        double qth_lat = 0;
        double qth_alt = 0;

    private: // Config Exporter
        TrackingImportExport config_import_export;

    public: // Handlers
        std::function<void(AutoTrackCfg, SatellitePass, TrackedObject)> aos_callback = [](AutoTrackCfg, SatellitePass, TrackedObject) {};
        std::function<void(AutoTrackCfg, SatellitePass, TrackedObject)> los_callback = [](AutoTrackCfg, SatellitePass, TrackedObject) {};

    private:
        ObjectTracker object_tracker = ObjectTracker(true);
        AutoTrackScheduler auto_scheduler;

        SatFinder sat_finder;

        std::shared_ptr<rotator::RotatorHandler> rotator_handler;
        std::vector<rotator::RotatorHandlerOption> rotator_options;
        std::string rotator_options_str;
        int selected_rotator_handler = 0;

        bool config_window_was_asked = false, show_window_config = false;

        // True when the rotator address/port came from a CLI/autotrack config file. saveConfig()
        // then preserves the stored settings instead of overwriting them, so a headless run does
        // not clobber the GUI config (and concurrent instances do not fight over it).
        bool rotator_settings_from_cli = false;
        bool satellite_finder_was_asked = false, show_satellite_finder_window = false;

    private:
        void saveConfig()
        {
            nlohmann::ordered_json cfg;
            cfg["enabled_objects"] = auto_scheduler.getTracked();
            cfg["rotator_algo"] = object_tracker.getRotatorConfig();
            cfg["autotrack_cfg"] = auto_scheduler.getAutoTrackCfg();
            if (rotator_handler)
            {
                if (rotator_settings_from_cli)
                {
                    // Came from a CLI config file: keep whatever the GUI had stored, so multiple
                    // headless instances with different rotators do not overwrite each other.
                    nlohmann::json old_cfg = db->get_user_json("recorder_tracking");
                    if (!old_cfg.is_null() && old_cfg.contains("rotator_config"))
                        cfg["rotator_config"] = old_cfg["rotator_config"];
                }
                else
                    cfg["rotator_config"][rotator_handler->get_id()] = rotator_handler->get_settings();
            }

            db->set_user_json("recorder_tracking", cfg);
        }

        void loadConfig()
        {
            nlohmann::json cfg = db->get_user_json("recorder_tracking");
            if (!cfg.is_null())
            {
                auto enabled_satellites = getValueOrDefault(cfg["enabled_objects"], std::vector<TrackedObject>());
                nlohmann::json rotator_algo_cfg;
                if (cfg.contains("rotator_algo"))
                    rotator_algo_cfg = cfg["rotator_algo"];

                auto_scheduler.setTracked(enabled_satellites);
                object_tracker.setRotatorConfig(rotator_algo_cfg);
                auto_scheduler.setAutoTrackCfg(getValueOrDefault<AutoTrackCfg>(cfg["autotrack_cfg"], AutoTrackCfg()));
            }
        }

    public:
        TrackingWidget(nlohmann::json cli_set = {});
        ~TrackingWidget();

        void render();
        void renderConfig();
        void renderSatfinder();

        AutoTrackCfg getAutoTrackCfg() { return auto_scheduler.getAutoTrackCfg(); }
    };
} // namespace satdump
