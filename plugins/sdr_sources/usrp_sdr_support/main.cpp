#include "core/config.h"
#include "core/params.h"
#include "core/plugin.h"
#include "init.h"
#include "logger.h"
#include "usrp_sdr.h"
#include "uhd_images.h"
#include "imgui/imgui_stdlib.h"

#include <atomic>
#include <mutex>
#include <thread>

#ifdef _WIN32
errno_t setenv(const char *name, const char *value, int) { return _putenv_s(name, value); }
#endif

std::shared_ptr<FileSelectWidget> file_select;

// OS-specific USB transport frame settings
static bool use_uhd_defaults = false;
#ifdef __APPLE__
static int recv_frame_size = 8000;
static int num_recv_frames = 1024;
static int send_frame_size = 8000;
static int num_send_frames = 1024;
#elif defined(_WIN32)
static int recv_frame_size = 8000;
static int num_recv_frames = 2048;
static int send_frame_size = 8000;
static int num_send_frames = 2048;
#else
static int recv_frame_size = 8000;
static int num_recv_frames = 1900;
static int send_frame_size = 8000;
static int num_send_frames = 1900;
#endif

static bool allow_overclock = false;

class USRPSDRSupport : public satdump::Plugin
{
public:
    static void renderConfig()
    {
        static bool use_default = (file_select->getPath() == "");
        if (ImGui::BeginTable("##usrpsdrsettings", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
        {
            // Theme Selection
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted("Use default UHD firmware images path");
            ImGui::TableSetColumnIndex(1);
            if (ImGui::Checkbox("##usrpimagespathcheckbox", &use_default) && use_default)
                file_select->setPath("");
            if (!use_default)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("UHD Images Path");
                ImGui::TableSetColumnIndex(1);
                file_select->draw();
            }
            // One action per row: side by side they were wider than the settings panel, which
            // clipped the second button.
            if (images_running().load())
            {
                // No join here: while the flag is set the thread is still working, and joining it
                // from the UI thread blocks the frame until the download finishes (an ANR).
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Downloading");
                ImGui::TableSetColumnIndex(1);
                ImGui::ProgressBar(images_progress().load(), ImVec2(150, 0));
                ImGui::SameLine();
                if (ImGui::Button("Cancel"))
                    images_abort() = true;
            }
            else
            {
                if (images_thread().joinable())
                    images_thread().join();

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Ettus firmware + images");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Every fpga/fw target in UHD's manifest: about 200 MB to "
                                      "download, about 700 MB once unpacked. Trim the archive list "
                                      "below to only what you need.");
                ImGui::TableSetColumnIndex(1);
                if (ImGui::Button("Download##ettus"))
                    start_images_download(ImageAction::Ettus);

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Ettus download URL");
                ImGui::TableSetColumnIndex(1);
                ImGui::SetNextItemWidth(-1);
                ImGui::InputText("##ettusurl", &ettus_base_url());

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Archives (one per line)");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Paths under the base URL, as listed in UHD's images/manifest.txt");
                ImGui::TableSetColumnIndex(1);
                ImGui::InputTextMultiline("##ettustargets", &ettus_targets(), ImVec2(-1, 70));

                // A clone's FPGA build is not Ettus', so this replaces the bitstream rather than
                // sitting alongside it.
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("LibreSDR B2x0 firmware + image");
                ImGui::TableSetColumnIndex(1);
                if (ImGui::Button("Download##libre"))
                    start_images_download(ImageAction::LibreSDR);

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("LibreSDR B2x0 image URL");
                ImGui::TableSetColumnIndex(1);
                ImGui::SetNextItemWidth(-1);
                ImGui::InputText("##libreurl", &libresdr_url());
            }

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted("Saving to");
            ImGui::TableSetColumnIndex(1);
            {
                const std::string dir = images_directory();
                ImGui::TextWrapped("%s", dir.empty() ? "(no images path set)" : dir.c_str());
            }

            {
                std::lock_guard<std::mutex> lock(images_msg_mutex());
                if (not images_message().empty())
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted("Status");
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextWrapped("%s", images_message().c_str());
                }
            }
            // USB transport frame settings hidden, unless Advanced Mode is enabled
            bool advanced_mode = getValueOrDefault(satdump::satdump_cfg.main_cfg["user_interface"]["advanced_mode"]["value"], false);
            if (advanced_mode)
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Use default UHD transport frame settings");
                ImGui::TableSetColumnIndex(1);
                ImGui::Checkbox("##usrpdefaultframes", &use_uhd_defaults);
                if (!use_uhd_defaults)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted("recv_frame_size");
                    ImGui::TableSetColumnIndex(1);
                    ImGui::InputInt("##usrprecvframesize", &recv_frame_size);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted("num_recv_frames");
                    ImGui::TableSetColumnIndex(1);
                    ImGui::InputInt("##usrpnumrecvframes", &num_recv_frames);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted("send_frame_size");
                    ImGui::TableSetColumnIndex(1);
                    ImGui::InputInt("##usrpsendframesize", &send_frame_size);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted("num_send_frames");
                    ImGui::TableSetColumnIndex(1);
                    ImGui::InputInt("##usrpnumsendframes", &num_send_frames);
                }
                // Sample-rate cap for the AD9361-based B2xx boards. The overclockable UHD fork
                // reports master clock rates up to 122.88 MHz; without this the 62..122 Msps
                // entries appear as ordinary rates.
                // Lives here rather than in the source panel so it is set once, not per pass.
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted("Allow overclocking on B2xx (>61.44 Msps)");
                ImGui::TableSetColumnIndex(1);
                ImGui::Checkbox("##usrpallowoverclock", &allow_overclock);
                if (allow_overclock)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("Out of spec - at your own risk");
                }
                else
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("Stock rates only (max 61.44 Msps)");
                }
            }
            ImGui::EndTable();
        }
    }
    static void save()
    {
        setenv("UHD_IMAGES_DIR", file_select->getPath().c_str(), 1);
        if (file_select->getPath() != "")
            satdump::db->set_user("usrp_sdr_support/uhd_images_dir", file_select->getPath());
        if (recv_frame_size < 64)
            recv_frame_size = 64;
        if (num_recv_frames < 1)
            num_recv_frames = 1;
        if (send_frame_size < 64)
            send_frame_size = 64;
        if (num_send_frames < 1)
            num_send_frames = 1;
        satdump::db->set_user("usrp_sdr_support/ettus_images_base_url", ettus_base_url());
        satdump::db->set_user("usrp_sdr_support/ettus_image_targets", ettus_targets());
        satdump::db->set_user("usrp_sdr_support/libresdr_fpga_url", libresdr_url());
        satdump::db->set_user("usrp_sdr_support/use_uhd_defaults", use_uhd_defaults ? "1" : "0");
        satdump::db->set_user("usrp_sdr_support/recv_frame_size", std::to_string(recv_frame_size));
        satdump::db->set_user("usrp_sdr_support/num_recv_frames", std::to_string(num_recv_frames));
        satdump::db->set_user("usrp_sdr_support/send_frame_size", std::to_string(send_frame_size));
        satdump::db->set_user("usrp_sdr_support/num_send_frames", std::to_string(num_send_frames));
        satdump::db->set_user("usrp_sdr_support/allow_overclock", allow_overclock ? "1" : "0");
    }

    // The app ships no firmware or FPGA image: Ettus considers those separate artifacts, and
    // baking them in pins a build to whatever was current when it was made. They are fetched
    // here instead, into whichever directory is in use.
    static std::thread &images_thread()
    {
        static std::thread t;
        return t;
    }
    static std::atomic<bool> &images_running()
    {
        static std::atomic<bool> v{false};
        return v;
    }
    static std::atomic<bool> &images_abort()
    {
        static std::atomic<bool> v{false};
        return v;
    }
    static std::atomic<float> &images_progress()
    {
        static std::atomic<float> v{0};
        return v;
    }
    static std::mutex &images_msg_mutex()
    {
        static std::mutex m;
        return m;
    }
    static std::string &images_message()
    {
        static std::string s;
        return s;
    }
    // Both URLs are editable: a mirror may be needed if Ettus' CDN or the GitHub repo goes away,
    // or if another clone needs a different bitstream.
    static std::string &ettus_base_url()
    {
        static std::string s = "https://files.ettus.com/binaries/cache/";
        return s;
    }
    static std::string &ettus_targets()
    {
        // Every fpga/fw target in UHD's manifest, which is what uhd_images_downloader.py fetches by
        // default (_DEFAULT_TARGET_REGEX = "(fpga|fw|windrv)_default"): all boards, ~200 MB. The
        // *sdimg* entries are deliberately absent - whole filesystem images, hundreds of megabytes
        // each, and nowhere near usable from a phone.
        static std::string s =
            "b2xx/uhd-7f7d016/b2xx_common_fw_default-g7f7d016.zip\n"
            "b2xx/uhd-c37b318/b2xx_b200_fpga_default-gc37b318.zip\n"
            "b2xx/uhd-c37b318/b2xx_b200mini_fpga_default-gc37b318.zip\n"
            "b2xx/uhd-c37b318/b2xx_b205mini_fpga_default-gc37b318.zip\n"
            "b2xx/uhd-c37b318/b2xx_b210_fpga_default-gc37b318.zip\n"
            "e3xx/uhd-ccf87eb/e3xx_e310_sg1_fpga_default-gccf87eb.zip\n"
            "e3xx/uhd-ccf87eb/e3xx_e310_sg3_fpga_default-gccf87eb.zip\n"
            "e3xx/uhd-ccf87eb/e3xx_e320_fpga_default-gccf87eb.zip\n"
            "n3xx/uhd-ccf87eb/n3xx_n300_fpga_default-gccf87eb.zip\n"
            "n3xx/uhd-ccf87eb/n3xx_n310_fpga_default-gccf87eb.zip\n"
            "n3xx/uhd-ccf87eb/n3xx_n320_fpga_default-gccf87eb.zip\n"
            "octoclock/uhd-14000041/octoclock_octoclock_fw_default-g14000041.zip\n"
            "usb/uhd-ccf87eb/usb_common_windrv_default-gccf87eb.zip\n"
            "usrp1/fpga-6bea23d/usrp1_b100_fpga_default-g6bea23d.zip\n"
            "usrp1/fpga-6bea23d/usrp1_b100_fw_default-g6bea23d.zip\n"
            "usrp1/fpga-6bea23d/usrp1_usrp1_fpga_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_n200_fpga_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_n200_fw_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_n210_fpga_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_n210_fw_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_usrp2_fpga_default-g6bea23d.zip\n"
            "usrp2/fpga-6bea23d/usrp2_usrp2_fw_default-g6bea23d.zip\n"
            "x3xx/uhd-ccf87eb/x3xx_x300_fpga_default-gccf87eb.zip\n"
            "x3xx/uhd-ccf87eb/x3xx_x310_fpga_default-gccf87eb.zip\n"
            "x4xx/uhd-ccf87eb/x4xx_x410_fpga_default-gccf87eb.zip\n"
            "x4xx/uhd-ccf87eb/x4xx_x440_fpga_default-gccf87eb.zip\n";
        return s;
    }

    // A clone still needs the FX3 firmware, which is shared across every b2xx board, so the
    // LibreSDR action fetches it too instead of leaving a half-provisioned directory behind.
    static const char *b2xx_firmware_target()
    {
        return "b2xx/uhd-7f7d016/b2xx_common_fw_default-g7f7d016.zip";
    }

    static std::string &libresdr_url()
    {
        static std::string s = "https://github.com/lmesserStep/LibreSDRB210/raw/main/usrp_b210_fpga.bin";
        return s;
    }

    static std::string images_directory()
    {
        std::string dir = file_select->getPath();
        if (dir.empty())
            if (const char *env = getenv("UHD_IMAGES_DIR"))
                dir = env;
        return dir;
    }

    enum class ImageAction
    {
        Ettus,    // stock firmware + stock B210 bitstream, keeps anything already there
        LibreSDR, // replaces the bitstream with the one LibreSDR clones need
    };

    static void start_images_download(ImageAction action)
    {
        // A second request while one is in flight is ignored: both would write the same files.
        if (images_running().load() || images_thread().joinable())
        {
            if (logger)
                logger->warn("UHD image download already in progress, ignoring the request");
            return;
        }

        const std::string dir = images_directory();
        if (dir.empty())
        {
            images_message() = "Set an images path first";
            return;
        }

        if (images_thread().joinable())
            images_thread().join();

        images_abort() = false;
        images_progress() = 0;
        {
            std::lock_guard<std::mutex> lock(images_msg_mutex());
            images_message().clear();
        }
        images_running() = true;

        if (logger)
            logger->info("Starting UHD image download (%s) into %s",
                         action == ImageAction::Ettus ? "Ettus firmware + images" : "LibreSDR B2x0 image",
                         dir.c_str());

        images_thread() = std::thread([dir, action]() {
            std::string error;
            if (action == ImageAction::Ettus)
            {
                error = usrp_sdr_support::download_uhd_images(dir, ettus_base_url(), ettus_targets(),
                                                              &images_progress(), &images_abort());
            }
            else
            {
                // Firmware first, then the clone's bitstream - one click leaves a directory that
                // can actually bring a LibreSDR up.
                error = usrp_sdr_support::download_uhd_images(dir, ettus_base_url(), b2xx_firmware_target(),
                                                              &images_progress(), &images_abort());
                if (error.empty())
                    error = usrp_sdr_support::download_libresdr_fpga(dir, libresdr_url(),
                                                                     &images_progress(), &images_abort());
            }
            {
                std::lock_guard<std::mutex> lock(images_msg_mutex());
                if (not error.empty())
                    images_message() = error;
                else
                    images_message() = action == ImageAction::Ettus ? "Firmware and FPGA image ready"
                                                                    : "LibreSDR FPGA image installed";
            }
            if (logger)
            {
                if (error.empty())
                    logger->info("UHD image download finished");
                else
                    logger->error("UHD image download failed: %s", error.c_str());
            }
            images_running() = false;
        });
    }

    std::string getID() { return "usrp_sdr_support"; }

    void init()
    {
        satdump::eventBus->register_handler<dsp::RegisterDSPSampleSourcesEvent>(registerSources);
        satdump::eventBus->register_handler<satdump::config::RegisterPluginConfigHandlersEvent>(registerConfigHandler);

        file_select = std::make_shared<FileSelectWidget>("UHD Images Path", "UHD Images Path", true);
        std::string val = satdump::db->get_user("usrp_sdr_support/uhd_images_dir", "");
        if (val != "")
        {
            file_select->setPath(val);
            setenv("UHD_IMAGES_DIR", file_select->getPath().c_str(), 1);
        }
        use_uhd_defaults = (satdump::db->get_user("usrp_sdr_support/use_uhd_defaults", use_uhd_defaults ? "1" : "0") == "1");
        try
        {
            recv_frame_size = std::stoi(satdump::db->get_user("usrp_sdr_support/recv_frame_size", std::to_string(recv_frame_size)));
        }
        catch (...)
        {
        }
        try
        {
            num_recv_frames = std::stoi(satdump::db->get_user("usrp_sdr_support/num_recv_frames", std::to_string(num_recv_frames)));
        }
        catch (...)
        {
        }
        try
        {
            send_frame_size = std::stoi(satdump::db->get_user("usrp_sdr_support/send_frame_size", std::to_string(send_frame_size)));
        }
        catch (...)
        {
        }
        try
        {
            num_send_frames = std::stoi(satdump::db->get_user("usrp_sdr_support/num_send_frames", std::to_string(num_send_frames)));
        }
        catch (...)
        {
        }
        allow_overclock = (satdump::db->get_user("usrp_sdr_support/allow_overclock", allow_overclock ? "1" : "0") == "1");
        satdump::db->set_user("usrp_sdr_support/use_uhd_defaults", use_uhd_defaults ? "1" : "0");
        satdump::db->set_user("usrp_sdr_support/recv_frame_size", std::to_string(recv_frame_size));
        satdump::db->set_user("usrp_sdr_support/num_recv_frames", std::to_string(num_recv_frames));
        satdump::db->set_user("usrp_sdr_support/send_frame_size", std::to_string(send_frame_size));
        satdump::db->set_user("usrp_sdr_support/num_send_frames", std::to_string(num_send_frames));
    }

    static void registerSources(const dsp::RegisterDSPSampleSourcesEvent &evt) { evt.dsp_sources_registry.insert({USRPSource::getID(), {USRPSource::getInstance, USRPSource::getAvailableSources}}); }

    static void registerConfigHandler(const satdump::config::RegisterPluginConfigHandlersEvent &evt)
    {
        evt.plugin_config_handlers.push_back({"USRP SDR", USRPSDRSupport::renderConfig, USRPSDRSupport::save});
    }
};

PLUGIN_LOADER(USRPSDRSupport)
