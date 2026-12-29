#pragma once

#include "nlohmann/json.hpp"
#include "dll_export.h"
#include <exception>
#include <memory>
#include <mutex>
#include <sqlite3.h>
#include <string>
#include <vector>

namespace satdump
{
    class DBHandler;

    class DBHandlerBase
    {
    protected:
        std::shared_ptr<DBHandler> h;

    public:
        DBHandlerBase(std::shared_ptr<DBHandler> h) : h(h) {}
        virtual void init() = 0;
    };

    class DBHandler
    {
    public:
        sqlite3 *db = nullptr;
        std::recursive_mutex db_mutex;
        std::vector<std::shared_ptr<DBHandlerBase>> subhandlers;

        bool run_sql(std::string sql)
        {
            std::lock_guard<std::recursive_mutex> lock(db_mutex);
            char *err = NULL;
            if (sqlite3_exec(db, sql.c_str(), NULL, 0, &err))
            {
                // TODOREWORK logger->error(err);
                sqlite3_free(err);
                return true;
            }
            return false;
        }

    public:
        void set_meta(std::string id, std::string val);
        std::string get_meta(std::string id, std::string def = "");

        // TODOREWORK do we split this for plugins?
        void set_user(std::string id, std::string val);
        std::string get_user(std::string id, std::string def = "");
        void set_user_json(std::string id, nlohmann::json val);
        nlohmann::json get_user_json(std::string id, nlohmann::json def = nlohmann::json::parse("null"));

        int get_table_size(std::string table);

        void tr_begin();
        void tr_end();

    public:
        DBHandler(std::string path);
        void init();
        ~DBHandler();
    };

    // Copies settings.json, main.db and the newest logs into a directory with credential values
    // replaced by "***", so the result can be attached to a bug report. GobDump keeps the EUMETSAT
    // key/secret and the Space-Track login in these files in plain text, and a full main.db has
    // already travelled inside a bug report once. out_dir receives the created directory and
    // message a one-line summary or the error; returns false on failure. base_dir chooses where
    // that directory is created; empty keeps the legacy user_path location.
    SATDUMP_DLL bool makeSupportBundle(std::string &out_dir, std::string &message, const std::string &base_dir = "");
} // namespace satdump