#include "tracking_widget.h"
#include "common/imgui_utils.h"
#include "common/tracking/rotator/rotcl_handler.h"
#include "core/config.h"
#include "core/style.h"
#include "imgui/imgui.h"
#include "logger.h"
#include "main_ui.h"
#include "utils/time.h"

namespace satdump
{
    TrackingWidget::TrackingWidget(nlohmann::json cli_set)
    {
        try
        {
            qth_lon = satdump_cfg.getValueFromSatDumpGeneral<double>("qth_lon");
            qth_lat = satdump_cfg.getValueFromSatDumpGeneral<double>("qth_lat");
            qth_alt = satdump_cfg.getValueFromSatDumpGeneral<double>("qth_alt");
        }
        catch (std::exception &e)
        {
            logger->error("Could not get QTH lon/lat! %s", e.what());
        }

        // Deliberately not logging the coordinates: a station position is personal data, and the
        // trace level goes into the log file that users attach to bug reports. Whether it is set
        // at all is the diagnostically useful part (0,0,0 silently breaks pass predictions).
        logger->trace("QTH %s", (qth_lat == 0.0 && qth_lon == 0.0) ? "is not set (0, 0)" : "loaded from settings");

        rotator_options = rotator::getRotatorHandlerOptions();
        for (auto &st : rotator_options)
            rotator_options_str += st.name + '\0';

        rotator_handler = rotator_options[selected_rotator_handler].construct();

        if (rotator_handler)
        {
            try
            {
                nlohmann::json cfg = db->get_user_json("recorder_tracking");
                rotator_handler->set_settings(cfg["rotator_config"][rotator_handler->get_id()]);
            }
            catch (std::exception &)
            {
            }
        }

        // Init Obj Tracker
        object_tracker.setQTH(qth_lon, qth_lat, qth_alt);
        object_tracker.setRotator(rotator_handler);
        object_tracker.setObject(object_tracker.TRACKING_SATELLITE, 57166); // Phoenix replaced King for default sat
        object_tracker.rotator_target_pos_updated_callback = [this](double az, double el) { sat_finder.setTarget(az, el); };

        // Init Sat finder
        sat_finder.setQTH(qth_lon, qth_lat, qth_alt);

        // Init scheduler
        auto_scheduler.eng_callback = [this](AutoTrackCfg, SatellitePass, TrackedObject obj)
        {
            object_tracker.setObject(object_tracker.TRACKING_SATELLITE, obj.norad);
            saveConfig();
        };
        auto_scheduler.aos_callback = [this](AutoTrackCfg autotrack_cfg, SatellitePass pass, TrackedObject obj)
        {
            this->aos_callback(autotrack_cfg, pass, obj);
            object_tracker.setObject(object_tracker.TRACKING_SATELLITE, obj.norad);
        };
        auto_scheduler.los_callback = [this](AutoTrackCfg autotrack_cfg, SatellitePass pass, TrackedObject obj) { this->los_callback(autotrack_cfg, pass, obj); };

        auto_scheduler.setQTH(qth_lon, qth_lat, qth_alt);

        // Restore config
        loadConfig();

        // Start scheduler
        auto_scheduler.start();

        // Attempt to apply provided CLI settings
        {
            auto &cli_settings = cli_set;

            if (cli_settings.contains("engage_autotrack") && cli_settings["engage_autotrack"].get<bool>())
            {
                auto_scheduler.setEngaged(true, getTime());
            }

            // Apply rotator settings from the config file (headless/autotrack usage).
            // Previously only engage_autotrack was read here, so a rotator configured in the
            // CLI config was silently ignored and the handler kept its defaults (127.0.0.1:4533).
            // Accepts both shapes: tracking.rotator_config.rotctl.{address,port} (what the GUI
            // export writes) and a flat tracking.rotator_config.{address,port}.
            if (rotator_handler && cli_settings.contains("tracking") && cli_settings["tracking"].contains("rotator_config"))
            {
                try
                {
                    nlohmann::json rcfg = cli_settings["tracking"]["rotator_config"];
                    if (rcfg.contains(rotator_handler->get_id()))
                        rcfg = rcfg[rotator_handler->get_id()];

                    if (rcfg.is_object() && (rcfg.contains("address") || rcfg.contains("port")))
                    {
                        rotator_handler->set_settings(rcfg);
                        rotator_settings_from_cli = true;

                        nlohmann::json applied = rotator_handler->get_settings();
                        logger->info("Rotator from config: %s:%d", applied["address"].get<std::string>().c_str(), applied["port"].get<int>());
                    }
                }
                catch (std::exception &e)
                {
                    logger->error("Error applying rotator settings from config: %s", e.what());
                }
            }
        }
    }

    TrackingWidget::~TrackingWidget() { saveConfig(); }

    void TrackingWidget::render()
    {
        object_tracker.renderPolarPlot();

        ImGui::Separator();

        object_tracker.renderSelectionMenu();

        ImGui::Spacing();

        if (ImGui::CollapsingHeader(_("Object Information")))
            object_tracker.renderObjectStatus();

        if (ImGui::CollapsingHeader(_("Rotator Configuration")))
        {
            object_tracker.renderRotatorStatus();
            ImGui::SameLine();

            if (rotator_handler->is_connected())
                style::beginDisabled();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            if (ImGui::Combo(_("Type##rotatortype"), &selected_rotator_handler, rotator_options_str.c_str()))
            {
                rotator_handler = rotator_options[selected_rotator_handler].construct();
                object_tracker.setRotator(rotator_handler);

                try
                {
                    nlohmann::json cfg = db->get_user_json("recorder_tracking");
                    rotator_handler->set_settings(cfg["rotator_config"][rotator_handler->get_id()]);
                }
                catch (std::exception &)
                {
                }
            }
            if (rotator_handler->is_connected())
                style::endDisabled();

            rotator_handler->render();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        float width_available = ImGui::GetContentRegionAvail().x;
        std::string is_engaged = auto_scheduler.getEngaged() ? "YES" : "NO";
        float centered_pos = width_available / 2.0f - ImGui::CalcTextSize(std::string("Autotrack Engaged: " + is_engaged).c_str()).x / 2.0f;
        if (centered_pos > 0)
            ImGui::SetCursorPosX(centered_pos);
        ImGui::TextUnformatted(_("Autotrack Engaged:"));
        ImGui::SameLine();
        ImGui::TextColored(auto_scheduler.getEngaged() ? style::theme.green : style::theme.red, "%s", is_engaged.c_str());
        if (ImGui::Button(_("Schedule and Config"), ImVec2(width_available, 0.0f)))
            config_window_was_asked = show_window_config = true;
        if (ImGui::Button(_("Satellite finder"), ImVec2(width_available, 0.0f)))
            show_satellite_finder_window = satellite_finder_was_asked = true;
        ImGui::Spacing();
        renderConfig();
        renderSatfinder();
    }

    void TrackingWidget::renderConfig()
    {
        if (show_window_config)
        {
            ImGui::SetNextWindowSizeConstraints(ImVec2(800 * ui_scale, 300 * ui_scale), ImVec2(INFINITY, INFINITY));
            ImGui::Begin(_("Tracking Configuration"), &show_window_config);
            ImGui::SetWindowSize(ImVec2(800 * ui_scale, 550 * ui_scale), ImGuiCond_FirstUseEver);

            if (ImGui::BeginTabBar("##trackingtabbar"))
            {
                if (ImGui::BeginTabItem(_("Scheduling")))
                {
                    ImGui::BeginChild("##trackingbarschedule", ImVec2(0, 0), false, ImGuiWindowFlags_NoResize);
                    auto_scheduler.renderAutotrackConfig(getTime());
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem(_("Rotator Config")))
                {
                    object_tracker.renderRotatorConfig();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem(_("Export/Import")))
                {
                    ImGui::BeginChild("##trackingimportexport", ImVec2(0, 0), false, ImGuiWindowFlags_NoResize);
                    if (config_import_export.draw_export())
                        config_import_export.do_export(auto_scheduler, object_tracker, rotator_handler);
                    ImGui::Spacing();
                    bool disable_import = auto_scheduler.getEngaged();
                    if (disable_import)
                        style::beginDisabled();
                    if (config_import_export.draw_import())
                        config_import_export.do_import(auto_scheduler, object_tracker, rotator_handler);
                    if (disable_import)
                        style::endDisabled();

                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }

            if (config_window_was_asked)
                ImGuiUtils_BringCurrentWindowToFront();
            config_window_was_asked = false;

            ImGui::End();
        }
    }

    void TrackingWidget::renderSatfinder()
    {
        if (show_satellite_finder_window)
        {
            ImGui::Begin(_("Satellite finder"), &show_satellite_finder_window);
            ImGui::SetWindowSize(ImVec2(800, 550), ImGuiCond_FirstUseEver);
            if (satellite_finder_was_asked)
                ImGuiUtils_BringCurrentWindowToFront();
            satellite_finder_was_asked = false;

            sat_finder.render();

            ImGui::End();
        }
    }
} // namespace satdump
