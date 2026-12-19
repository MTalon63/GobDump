#pragma once

#include <atomic>
#include <string>

// UHD ships its firmware and FPGA bitstreams separately from the library, and shipping them
// inside a GobDump build would pin them to whatever was current when the build was made. The
// Android app therefore carries none, and fetches them from Ettus' CDN on request.
//
// The URLs come from the manifest that ships inside UHD (images/manifest.txt), which lists one
// archive per target under https://files.ettus.com/binaries/cache/. Only the two a B2xx needs
// are fetched: the FX3 firmware every b2xx board uses, and the B210 bitstream.
namespace usrp_sdr_support
{
    // Downloads and unpacks the B210 firmware and FPGA image into `dir`, creating it if needed.
    // Returns an empty string on success, or a message describing what failed. `progress` is
    // updated from 0 to 1 across both archives; `abort_flag` lets the caller cancel.
    // Base URL the per-target archives are resolved against; empty selects Ettus' own CDN. The
    // relative paths inside come from UHD's manifest, so a mirror only has to hold the same tree.
    // `targets` is a comma or newline separated list of archive paths (relative to the base URL),
    // taken verbatim from UHD's images/manifest.txt, so any board's images can be fetched without
    // this code knowing about it. Every usrp_*.hex/.bin inside each archive is unpacked.
    std::string download_uhd_images(const std::string &dir,
                                    const std::string &base_url = "",
                                    const std::string &targets = "",
                                    std::atomic<float> *progress = nullptr,
                                    std::atomic<bool> *abort_flag = nullptr);

    // Replaces the B210 bitstream with the one LibreSDR boards need. Theirs is not Ettus' image
    // (a clone's FPGA build differs), so this is a separate, explicit action rather than
    // something the normal download would ever do on its own.
    std::string download_libresdr_fpga(const std::string &dir,
                                       const std::string &url = "",
                                       std::atomic<float> *progress = nullptr,
                                       std::atomic<bool> *abort_flag = nullptr);
} // namespace usrp_sdr_support
