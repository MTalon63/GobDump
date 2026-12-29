#include "db_handler.h"
#include "core/exception.h"
#include "logger.h"
#include "nlohmann/json.hpp"
#include "utils/string.h"

namespace satdump
{
    DBHandler::DBHandler(std::string path)
    {
        if (!std::filesystem::exists(std::filesystem::path(path).parent_path()) && std::filesystem::path(path).has_parent_path())
            std::filesystem::create_directories(std::filesystem::path(path).parent_path());

        // Open
        if (sqlite3_open(path.c_str(), &db))
            throw satdump_exception("Couldn't open SQLite database! " + std::string(sqlite3_errmsg(db)));
        else
            logger->info("Opened SQLite Database!");
        sqlite3_busy_timeout(db, 1000);

        // The base tables must exist as soon as the file is open, NOT later in init(): init() is
        // only reached after the config is loaded, the plugins are loaded and db->get_user(
        // "language") has already been read. On a FRESH database all of that ran against an empty
        // file, so each use failed with "no such table: user" and startup-time settings were
        // silently dropped. Existing databases hid this because their tables came from a past run.
        std::string sql_create_meta = "CREATE TABLE IF NOT EXISTS meta("
                                      "id TEXT PRIMARY KEY NOT NULL,"
                                      "val TEXT NOT NULL);";
        if (run_sql(sql_create_meta))
            throw satdump_exception("Failed creating meta table!");

        std::string sql_create_user = "CREATE TABLE IF NOT EXISTS user("
                                      "id TEXT PRIMARY KEY NOT NULL,"
                                      "val TEXT NOT NULL);";
        if (run_sql(sql_create_user))
            throw satdump_exception("Failed creating user table!");
    }

    void DBHandler::init()
    {
        // meta and user are already created by the constructor -- they have to exist before the
        // config and plugins are loaded, which all happens before this is called.

        // Let everything else do the same!
        logger->info("Setting up database...");
        for (auto &s : subhandlers)
            s->init();
    }

    DBHandler::~DBHandler()
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        if (db != nullptr && sqlite3_close(db))
            logger->error("Error closing SQLite database!");
    }

    void DBHandler::set_meta(std::string id, std::string val)
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        char *err = NULL;
        replaceAllStr(val, "'", "''");
        std::string sql = "INSERT INTO meta (id, val) VALUES ('" + id + "', '" + val + "') ON CONFLICT(id) DO UPDATE SET val='" + val + "';";
        if (sqlite3_exec(db, sql.c_str(), NULL, 0, &err))
        {
            logger->error("Error setting value (%s = %s) in meta table! %s", id.c_str(), val.c_str(), err);
            sqlite3_free(err);
        }
    }

    std::string DBHandler::get_meta(std::string id, std::string def)
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        if (db == nullptr)
            return def;
        sqlite3_stmt *res = nullptr;

        if (sqlite3_prepare_v2(db, ("SELECT val from meta where id='" + id + "'").c_str(), -1, &res, 0) != SQLITE_OK)
        {
            logger->warn("%s", sqlite3_errmsg(db));
            return def;
        }

        if (sqlite3_step(res) == SQLITE_ROW)
        {
            const unsigned char *val = sqlite3_column_text(res, 0);
            if (val != nullptr)
                def = (const char *)val;
        }

        sqlite3_finalize(res);

        return def;
    }

    void DBHandler::set_user(std::string id, std::string val)
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        char *err = NULL;
        replaceAllStr(val, "'", "''");
        std::string sql = "INSERT INTO user (id, val) VALUES ('" + id + "', '" + val + "') ON CONFLICT(id) DO UPDATE SET val='" + val + "';";
        if (sqlite3_exec(db, sql.c_str(), NULL, 0, &err))
        {
            logger->error("Error setting value (%s = %s) in user table! %s", id.c_str(), val.c_str(), err);
            sqlite3_free(err);
        }
    }

    std::string DBHandler::get_user(std::string id, std::string def)
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        if (db == nullptr)
            return def;
        sqlite3_stmt *res = nullptr;

        if (sqlite3_prepare_v2(db, ("SELECT val from user where id='" + id + "'").c_str(), -1, &res, 0) != SQLITE_OK)
        {
            logger->warn("%s", sqlite3_errmsg(db));
            return def;
        }

        if (sqlite3_step(res) == SQLITE_ROW)
        {
            const unsigned char *val = sqlite3_column_text(res, 0);
            if (val != nullptr)
                def = (const char *)val;
        }

        sqlite3_finalize(res);

        return def;
    }

    void DBHandler::set_user_json(std::string id, nlohmann::json val) { set_user(id, val.dump()); }

    nlohmann::json DBHandler::get_user_json(std::string id, nlohmann::json def)
    {
        try
        {
            return nlohmann::json::parse(get_user(id, def.dump()));
        }
        catch (std::exception &e)
        {
            logger->warn("Error parsing JSON from DB : " + id);
            return def;
        }
    }

    int DBHandler::get_table_size(std::string table)
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        if (db == nullptr)
            return -1;
        sqlite3_stmt *res = nullptr;
        int r = -1;

        if (sqlite3_prepare_v2(db, ("SELECT count(*) from " + table).c_str(), -1, &res, 0) != SQLITE_OK)
        {
            logger->warn("Error getting table size! %s", sqlite3_errmsg(db));
            return r;
        }

        if (sqlite3_step(res) == SQLITE_ROW)
            r = sqlite3_column_int(res, 0);

        sqlite3_finalize(res);

        return r;
    }

    void DBHandler::tr_begin()
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        char *err = NULL;
        std::string sql = "BEGIN;";
        if (sqlite3_exec(db, sql.c_str(), NULL, 0, &err))
        {
            logger->error("Error running BEGIN on DB %s", err);
            sqlite3_free(err);
        }
    }

    void DBHandler::tr_end()
    {
        std::lock_guard<std::recursive_mutex> lock(db_mutex);
        char *err = NULL;
        std::string sql = "END;";
        if (sqlite3_exec(db, sql.c_str(), NULL, 0, &err))
        {
            logger->error("Error running END on DB %s", err);
            sqlite3_free(err);
        }
    }
} // namespace satdump
// ---------------------------------------------------------------------------------------------
// Support bundle
//
// GobDump stores the EUMETSAT key/secret (main.db) and the Space-Track login/password
// (settings.json) in plain text. Users attach those files to bug reports, and one tester's real
// credentials have already left their machine that way. Rather than asking them to hand-edit JSON
// - or requiring python - build the redacted copy here.
// ---------------------------------------------------------------------------------------------
#include "init.h"
#include "libs/miniz/miniz.h"
#include "nlohmann/json_utils.h"
#include "satdump_vars.h"
#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace satdump
{
    static bool is_credential_key(const std::string &key)
    {
        // "login" is included here but not in the log redactor: a user-config key named ..._login is
        // always a credential, whereas a log line mentioning "login" is usually benign prose.
        // "qth" is a station position, not a secret, but it is still personal data: settings.json
        // carries qth_lat/qth_lon/qth_alt and a support bundle leaves the machine.
        static const char *labels[] = {"password", "passwd", "secret", "token", "api_key", "apikey",
                                       "identity", "cookie", "authorization", "credential", "login", "qth"};

        std::string k = key;
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c)
                       { return (char)std::tolower(c); });

        for (const char *l : labels)
            if (k.find(l) != std::string::npos)
                return true;
        return false;
    }

    static void redact_json_leaves(nlohmann::ordered_json &j)
    {
        if (j.is_object())
        {
            for (auto &el : j.items())
            {
                // User settings store values as {"type": ..., "value": ...} objects, so a matching
                // key must redact that inner "value" - recursing instead would walk straight past it
                // and leave the secret intact, which is what happened before this was caught.
                if (is_credential_key(el.key()))
                {
                    if (el.value().is_object() && el.value().contains("value"))
                        el.value()["value"] = "***";
                    else if (!el.value().is_object() && !el.value().is_array())
                        el.value() = "***";
                    else
                        redact_json_leaves(el.value());
                }
                else if (el.value().is_object() || el.value().is_array())
                    redact_json_leaves(el.value());
            }
        }
        else if (j.is_array())
        {
            for (auto &v : j)
                redact_json_leaves(v);
        }
    }

    bool makeSupportBundle(std::string &out_path, std::string &message, const std::string &base_dir)
    {
        namespace fs = std::filesystem;

        char stamp[32];
        time_t now = time(nullptr);
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", localtime(&now));

        const std::string bundle_root = base_dir.empty() ? user_path : base_dir;
        const std::string bundle_name = "support-bundle-" + std::string(stamp);
        const std::string stage_dir = bundle_root + "/." + bundle_name + ".tmp";
        out_path = bundle_root + "/" + bundle_name + ".zip";

        std::error_code ec;
        fs::create_directories(stage_dir, ec);
        if (ec)
        {
            message = "Could not create " + stage_dir + " (" + ec.message() + ")";
            return false;
        }

        std::string notes;

        // settings.json - redact by key, or fall back to line redaction if it will not parse.
        std::string settings_src = user_path + "/settings.json";
        std::string settings_dst = stage_dir + "/settings.json";
        if (fs::exists(settings_src, ec))
        {
            try
            {
                nlohmann::ordered_json j = loadJsonFile(settings_src);
                redact_json_leaves(j);
                std::ofstream(settings_dst) << j.dump(4);
                notes += "- settings.json: copied, credential values redacted\n";
            }
            catch (std::exception &e)
            {
                std::ifstream in(settings_src);
                std::ofstream out(settings_dst);
                std::string line;
                while (std::getline(in, line))
                    out << redact_settings_line(line) << "\n";
                notes += "- settings.json: not valid JSON (" + std::string(e.what()) +
                         "), copied with line redaction\n";
            }
        }
        else
            notes += "- settings.json: not present\n";

        // main.db - copy, then scrub the credential rows on the copy so the original is untouched.
        std::string db_src = user_path + "/main.db";
        std::string db_dst = stage_dir + "/main.db";
        if (fs::exists(db_src, ec))
        {
            ec.clear();
            fs::copy_file(db_src, db_dst, fs::copy_options::overwrite_existing, ec);
            if (ec)
                notes += "- main.db: copy failed (" + ec.message() + ")\n";
            else
            {
                sqlite3 *copy = nullptr;
                if (sqlite3_open_v2(db_dst.c_str(), &copy, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK && copy)
                {
                    // LIKE is case-insensitive for ASCII in SQLite, so one pass covers the
                    // firstparty_products/*_credentials_* rows and any plugin-prefixed variants.
                    sqlite3_exec(copy,
                                 "UPDATE user SET val = '***' WHERE id LIKE '%credential%' OR id LIKE '%password%' "
                                 "OR id LIKE '%secret%' OR id LIKE '%token%' OR id LIKE '%login%';",
                                 nullptr, nullptr, nullptr);
                    sqlite3_exec(copy, "VACUUM;", nullptr, nullptr, nullptr); // drop the freed pages
                    sqlite3_close(copy);
                    notes += "- main.db: copied, credential rows redacted\n";
                }
                else
                {
                    if (copy)
                        sqlite3_close(copy);
                    notes += "- main.db: copied but could not be opened for scrubbing\n";
                }
            }
        }
        else
            notes += "- main.db: not present\n";

        // Newest logs, redacted line by line.
        std::vector<fs::path> logs;
        for (auto &entry : fs::directory_iterator(user_path, ec))
        {
            std::string name = entry.path().filename().string();
            if (name.rfind("gobdump-", 0) == 0 && name.size() > 4 &&
                name.compare(name.size() - 4, 4, ".log") == 0)
                logs.push_back(entry.path());
        }
        std::sort(logs.begin(), logs.end(), [](const fs::path &a, const fs::path &b)
                  { return fs::last_write_time(a) > fs::last_write_time(b); });

        int written = 0;
        if (!logs.empty())
        {
            fs::create_directories(stage_dir + "/logs", ec);
            for (auto &p : logs)
            {
                if (written >= 3)
                    break;
                std::ifstream in(p);
                std::ofstream out(stage_dir + "/logs/" + p.filename().string());
                std::string line;
                while (std::getline(in, line))
                    out << redact_sensitive(line) << "\n";
                written++;
            }
        }
        notes += "- logs: " + std::to_string(written) + " newest copied and redacted\n";

        std::ofstream sys(stage_dir + "/system.txt");
        sys << "GobDump support bundle\n"
            << "======================\n\n"
            << "version : " << getSatDumpVersionName() << "\n"
            << "source  : " << user_path << "\n\n"
            << "included / redacted:\n"
            << notes
            << "\nCredentials (EUMETSAT key/secret, Space-Track login/password) are replaced with ***.\n"
            << "Worth a last look before sharing.\n";
        sys.close();

        // Pack the staged files into one zip. Writing through miniz keeps this dependency-free
        // across Windows, Linux and Android, and makes the bundle a single attachable file.
        mz_zip_archive zip = {};
        auto zip_error = [&]() -> std::string
        {
            const char *err = mz_zip_get_error_string(mz_zip_get_last_error(&zip));
            return err ? std::string(err) : std::string("zip error");
        };

        if (!mz_zip_writer_init_file(&zip, out_path.c_str(), 0))
        {
            message = "Could not create " + out_path + " (" + zip_error() + ")";
            fs::remove_all(stage_dir, ec);
            return false;
        }

        bool zip_ok = true;
        std::string failed_entry;
        // Pass an explicit level: miniz checks level_and_flags for WRITE_HEADER_SET_SIZE before it
        // normalizes -1, so MZ_DEFAULT_COMPRESSION would suppress both the local sizes and the
        // data descriptor and unzip would reject every entry.
        auto add_file = [&](const std::string &archive_name, const std::string &source_path)
        {
            if (!mz_zip_writer_add_file(&zip, archive_name.c_str(), source_path.c_str(), nullptr, 0,
                                        MZ_DEFAULT_LEVEL))
            {
                failed_entry = archive_name;
                zip_ok = false;
            }
        };

        if (fs::exists(stage_dir + "/settings.json", ec))
            add_file("settings.json", stage_dir + "/settings.json");
        if (fs::exists(stage_dir + "/main.db", ec))
            add_file("main.db", stage_dir + "/main.db");
        if (written > 0)
        {
            for (auto &entry : fs::directory_iterator(stage_dir + "/logs", ec))
            {
                const std::string name = entry.path().filename().string();
                add_file("logs/" + name, entry.path().string());
                if (!zip_ok)
                    break;
            }
        }
        if (zip_ok)
            add_file("system.txt", stage_dir + "/system.txt");

        if (zip_ok && !mz_zip_writer_finalize_archive(&zip))
        {
            failed_entry = "central directory";
            zip_ok = false;
        }
        if (!mz_zip_writer_end(&zip))
        {
            failed_entry = "archive close";
            zip_ok = false;
        }

        fs::remove_all(stage_dir, ec);
        if (!zip_ok)
        {
            message = "Could not finish " + out_path +
                      " (" + (failed_entry.empty() ? zip_error() : "failed adding " + failed_entry) + ")";
            fs::remove(out_path, ec);
            return false;
        }

        message = notes;
        return true;
    }
} // namespace satdump
