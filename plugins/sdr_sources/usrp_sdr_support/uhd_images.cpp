#include "uhd_images.h"
#include "utils/http.h"
#include "logger.h"

#include "miniz.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

namespace usrp_sdr_support
{
    namespace
    {
        // Where Ettus' CDN keeps the archives UHD's own manifest lists. The default target list
        // (see the plugin) is the B2xx family: a few megabytes in total, which is what fits a
        // phone. Any other manifest entry can be appended to that list.
        const char *ettus_base_url = "https://files.ettus.com/binaries/cache/";

        // The community LibreSDR image, same file the vendor ships. A clone's bitstream cannot be
        // Ettus' because the boards differ, so this replaces the stock one.
        const char *libresdr_fpga_url =
            "https://github.com/lmesserStep/LibreSDRB210/raw/main/usrp_b210_fpga.bin";
        // Exact size of a good copy. GitHub serves an HTML error page with a 200 status when a raw
        // URL is wrong, and that must never be written over a working bitstream.
        const size_t libresdr_fpga_size = 2900396;

        // Everything in the archive is a payload except the report and signature files that ship
        // alongside it. Names differ per family - usrp_*.bin/hex, octoclock_*.hex, usrp_*.bit -
        // so filtering by extension is the only rule that does not need a table of boards.
        bool is_payload(const std::string &name)
        {
            static const char *skipped[] = {".rpt", ".txt", ".md", ".json", ".sha256", ".sha1", ".sig"};
            const std::string ext = std::filesystem::path(name).extension().string();
            for (const char *s : skipped)
                if (ext == s)
                    return false;
            return true;
        }

        // Unpacks every payload member of an archive held in memory, so a target archive does not
        // have to be described here: whatever it contains for the board is taken.
        std::string extract_archive(const std::string &archive, const std::string &dir, int &saved, int &kept)
        {
            mz_zip_archive zip{};
            if (not mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0))
                return "could not read the downloaded archive";

            std::string error;
            const mz_uint files = mz_zip_reader_get_num_files(&zip);

            for (mz_uint i = 0; i < files && error.empty(); i++)
            {
                char member[MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE];
                if (mz_zip_reader_get_filename(&zip, i, member, sizeof(member)) == 0)
                    continue;
                if (mz_zip_reader_is_file_a_directory(&zip, i))
                    continue;
                if (not is_payload(member))
                    continue;

                const std::string dest =
                    (std::filesystem::path(dir) / std::filesystem::path(member).filename()).string();

                // Some boards are clones whose bitstream is not Ettus' - a LibreSDR, for one,
                // ships its own usrp_b210_fpga.bin. Never replace a file that is already there, or
                // the download would quietly break a working board.
                std::error_code exists_ec;
                if (std::filesystem::exists(dest, exists_ec))
                {
                    kept++;
                    continue;
                }

                // miniz verifies the CRC of every extracted member, so a truncated download is
                // caught here rather than at the board.
                if (not mz_zip_reader_extract_to_file(&zip, i, dest.c_str(), 0))
                    error = std::string("could not extract ") + member;
                else
                    saved++;
            }

            mz_zip_reader_end(&zip);
            return error;
        }

        std::vector<std::string> split_targets(const std::string &list)
        {
            std::vector<std::string> out;
            std::string item;
            auto flush = [&out, &item]() {
                item.erase(0, item.find_first_not_of(" \t"));
                if (item.find_last_not_of(" \t") != std::string::npos)
                    item.erase(item.find_last_not_of(" \t") + 1);
                if (not item.empty())
                    out.push_back(item);
                item.clear();
            };

            for (char c : list)
            {
                if (c == ',' || c == '\n' || c == '\r')
                    flush();
                else
                    item += c;
            }
            flush();
            return out;
        }
    } // namespace

    std::string download_libresdr_fpga(const std::string &dir, const std::string &url, std::atomic<float> *progress, std::atomic<bool> *abort_flag)
    {
        if (dir.empty())
            return "no images directory is set";

        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec)
            return "could not create " + dir + ": " + ec.message();

        // May be called before the app's logger exists (and from tests), so never assume it.
        if (logger)
            logger->info("Downloading the LibreSDR FPGA image");

        std::string blob;
        float file_progress = 0;
        const std::string source = url.empty() ? std::string(libresdr_fpga_url) : url;
        const int ret = satdump::perform_http_request(source, blob, "", &file_progress);
        if (progress)
            progress->store(std::clamp(file_progress, 0.0f, 1.0f));

        if (abort_flag && abort_flag->load())
            return "cancelled";
        if (ret != 0 || blob.empty())
            return "download failed (HTTP error)";
        // Only the stock URL has a known length. A custom one is accepted if it does not look like
        // an HTML page, which is what a wrong raw URL returns with a 200 status.
        if (url.empty() && blob.size() != libresdr_fpga_size)
            return "downloaded file is " + std::to_string(blob.size()) + " bytes, expected " +
                   std::to_string(libresdr_fpga_size) + " - not replacing the image";
        if (not url.empty() and blob[0] == '<')
            return "the URL returned a web page, not an FPGA image - not replacing the image";

        const std::string dest = (std::filesystem::path(dir) / "usrp_b210_fpga.bin").string();
        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        if (not out)
            return "could not write " + dest;
        out.write(blob.data(), blob.size());
        out.close();

        if (logger)
            logger->info("Saved %s", dest.c_str());
        if (progress)
            progress->store(1.0f);
        return "";
    }

    std::string download_uhd_images(const std::string &dir,
                                    const std::string &base_url,
                                    const std::string &targets,
                                    std::atomic<float> *progress,
                                    std::atomic<bool> *abort_flag)
    {
        if (dir.empty())
            return "no images directory is set";

        const std::vector<std::string> archives = split_targets(targets);
        if (archives.empty())
            return "no targets listed";

        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec)
            return "could not create " + dir + ": " + ec.message();

        std::string base = base_url.empty() ? std::string(ettus_base_url) : base_url;
        if (not base.empty() and base.back() != '/')
            base += '/';

        int saved = 0, kept = 0;
        std::vector<std::string> failures;
        const int count = (int)archives.size();

        for (int i = 0; i < count; i++)
        {
            if (abort_flag && abort_flag->load())
                return "cancelled";

            if (logger)
                logger->info("Downloading %s", archives[i].c_str());

            std::string archive;
            float file_progress = 0;
            const int ret = satdump::perform_http_request(base + archives[i], archive, "", &file_progress);

            if (progress)
                progress->store(std::clamp(file_progress, 0.0f, 1.0f) * (i + 1) / count);

            // One unreachable archive must not throw away everything fetched before it: report it
            // and keep going, so a stale manifest entry costs one board, not the whole set.
            if (ret != 0 || archive.empty())
            {
                failures.push_back(archives[i]);
                continue;
            }

            std::string error = extract_archive(archive, dir, saved, kept);
            if (not error.empty())
                failures.push_back(archives[i] + ": " + error);
        }

        if (progress)
            progress->store(1.0f);

        if (logger)
            logger->info("UHD images: %d saved, %d already present", saved, kept);

        if (not failures.empty())
        {
            std::string msg = std::to_string(saved) + " saved, " + std::to_string(kept) + " kept, " +
                              std::to_string(failures.size()) + " failed: ";
            for (size_t f = 0; f < failures.size(); f++)
                msg += (f ? "; " : "") + failures[f];
            return msg;
        }

        return "";
    }
} // namespace usrp_sdr_support
