#include "json.hpp"
#include <fstream>
#include <atomic>
#include <chrono>
#include <filesystem>

nlohmann::ordered_json loadJsonFile(std::string path)
{
    nlohmann::ordered_json j;

    if (std::filesystem::exists(path))
    {
        std::ifstream istream(path);
        istream >> j;
        istream.close();
    }

    return j;
}

// Writes via a temporary file and renames it into place. Writing the target directly means a crash,
// a full disk or a sync client locking the file leaves a TRUNCATED json behind - and because
// loadJsonFile() throws on a parse error, the next start would then refuse to launch instead of
// simply loading defaults. Returns false on failure so callers can stop claiming success.
//
// The temporary name is unique per call. A fixed "<path>.tmp" let two GobDump instances saving the
// same file at once trample each other's partial writes, which is reachable here because a headless
// autotrack run and the GUI can both hold the config open.
bool saveJsonFile(std::string path, nlohmann::ordered_json j)
{
    static std::atomic<uint64_t> write_counter{0};
    const uint64_t stamp = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();

    std::string tmp_path = path + "." + std::to_string(stamp) + "_" +
                           std::to_string(write_counter.fetch_add(1)) + ".tmp";

    {
        std::ofstream ostream(tmp_path, std::ios::trunc);
        if (!ostream.is_open())
            return false;

        ostream << j.dump(4);
        ostream.flush();
        if (!ostream.good())
        {
            ostream.close();
            std::error_code ec;
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
        ostream.close();
    }

    std::error_code ec;
    std::filesystem::rename(tmp_path, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }

    return true;
}

void saveCborFile(std::string path, nlohmann::ordered_json j)
{
    std::ofstream ostream(path);
    auto v = nlohmann::json::to_cbor(j);
    ostream.write((char *)v.data(), v.size());
    ostream.close();
}

nlohmann::ordered_json merge_json_diffs(nlohmann::ordered_json master, nlohmann::ordered_json diff)
{
    nlohmann::ordered_json output = master;

    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : diff.items())
    {
        if (master.contains(cfg.key()) && cfg.value().is_null())
            output.erase(cfg.key());
        else if (master.contains(cfg.key()) && cfg.value().is_object())
            output[cfg.key()] = merge_json_diffs(master[cfg.key()], cfg.value());
        else
            output[cfg.key()] = cfg.value();
    }

    return output;
}

nlohmann::ordered_json perform_json_diff(nlohmann::ordered_json master, nlohmann::ordered_json modified)
{
    nlohmann::ordered_json diff;

    // Look for items that have changed
    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : modified.items())
    {
        if (master[cfg.key()] != cfg.value())
        {
            if (cfg.value().is_object())
            {
                nlohmann::ordered_json objDiff = perform_json_diff(master[cfg.key()], cfg.value());
                if (!objDiff.is_null())
                    diff[cfg.key()] = objDiff;
            }
            else
                diff[cfg.key()] = cfg.value();
        }
    }

    // Look for items that have been removed
    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : master.items())
        if(!modified.contains(cfg.key()))
            diff[cfg.key()] = nullptr;

    return diff;
}

nlohmann::ordered_json loadCborFile(std::string path)
{
    // Read file
    std::vector<uint8_t> cbor_data;
    std::ifstream in_file(path, std::ios::binary);
    while (!in_file.eof())
    {
        uint8_t b;
        in_file.read((char *)&b, 1);
        cbor_data.push_back(b);
    }
    in_file.close();
    cbor_data.pop_back();
    return nlohmann::json::from_cbor(cbor_data);
}
