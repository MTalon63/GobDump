#include "kepler_handler.h"
#include "core/config.h"
#include "db/db_handler.h"
#include "init.h"
#include "logger.h"
#include "nlohmann/json_utils.h"
#include "utils/format.h"
#include "utils/http.h"
#include "utils/http_ratelimit.h"
#include "utils/string.h"
#include "utils/time.h"
#include <algorithm>
#include <string>
#include <thread>

namespace satdump
{
    KeplerDBHandler::KeplerDBHandler(std::shared_ptr<DBHandler> h) : DBHandlerBase(h) {}

    void KeplerDBHandler::init()
    {
        // Create Kepler Table
        std::string sql_create_kep = "CREATE TABLE IF NOT EXISTS kepler("
                                     "id TEXT PRIMARY KEY NOT NULL,"
                                     "satellite_number INT NOT NULL,"
                                     "element_number INT NOT NULL,"
                                     "name TEXT NOT NULL,"
                                     "designator TEXT NOT NULL,"
                                     "epoch REAL NOT NULL,"
                                     "inclination REAL NOT NULL,"
                                     "right_ascension REAL NOT NULL,"
                                     "eccentricity REAL NOT NULL,"
                                     "argument_of_perigee REAL NOT NULL,"
                                     "mean_anomaly REAL NOT NULL,"
                                     "mean_motion REAL NOT NULL,"
                                     "derivative_mean_motion REAL NOT NULL,"
                                     "second_derivative_mean_motion REAL NOT NULL,"
                                     "bstar_drag_term REAL NOT NULL,"
                                     "revolutions_at_epoch INT NOT NULL);";
        if (h->run_sql(sql_create_kep))
            throw satdump_exception("Failed creating Kepler database!");

        // Start auto-update (or update now?)
        autoUpdateKeplers();

        all_ = get_all_tles();
    }

    void KeplerDBHandler::autoUpdateKeplers()
    {
        std::string update_setting = "7 days";
        satdump_cfg.tryAssignValueFromSatDumpGeneral(update_setting, "kepler_update_interval");
        time_t last_update = std::stoull(h->get_meta("kepler_last_updated", "0"));
        bool honor_setting = true;
        time_t update_interval = 604800;

        if (update_setting == "Never")
            honor_setting = false;
        else if (update_setting == "4 hours")
            update_interval = 14400;
        else if (update_setting == "1 day")
            update_interval = 86400;
        else if (update_setting == "3 days")
            update_interval = 259200;
        else if (update_setting == "7 days")
            update_interval = 604800;
        else if (update_setting == "14 days")
            update_interval = 1209600;
        else
        {
            logger->error("Invalid Kepler Auto-update interval: %s", update_setting.c_str());
            honor_setting = false;
        }

        // Defer the initial update to the background scheduler thread so a slow or unreachable
        // server can never block the UI thread during startup.
        time_t now = time(NULL);
        bool needs_update = (honor_setting && now > last_update + update_interval) || h->get_table_size("kepler") <= 0;
        if (needs_update && tle_do_update_on_init)
        {
            std::shared_ptr<AutoUpdateKeplersEvent> evt = std::make_shared<AutoUpdateKeplersEvent>();
            taskScheduler->add_task<AutoUpdateKeplersEvent>("auto_kepler_update_init", evt, now - update_interval, update_interval);
            last_update = now;
        }

        // Schedule updates while running
        if (honor_setting)
        {
            eventBus->register_handler<AutoUpdateKeplersEvent>([this](AutoUpdateKeplersEvent) { updateKeplerDatabase(); });
            std::shared_ptr<AutoUpdateKeplersEvent> evt = std::make_shared<AutoUpdateKeplersEvent>();
            taskScheduler->add_task<AutoUpdateKeplersEvent>("auto_kepler_update_todorework", evt, last_update, update_interval);
        }
    }

    // Clears the "update running" flag on every return path of updateKeplerDatabase().
    namespace
    {
        struct UpdateFlagGuard
        {
            std::atomic<bool> &flag;
            explicit UpdateFlagGuard(std::atomic<bool> &f) : flag(f) { flag.store(true); }
            ~UpdateFlagGuard() { flag.store(false); }
        };
    } // namespace

    bool KeplerDBHandler::updateKeplerDatabase(bool force)
    {
        UpdateFlagGuard updating(update_in_progress);

        // CelesTrak publishes GP data every 2 hours, answers a second download inside that window
        // with HTTP 403, and firewalls IPs that collect enough of them - so a repeat fetch is both
        // pointless and harmful THERE. Other mirrors (retlector, space-track, custom hosts) keep
        // their own schedules and must not inherit this limit, and their fetches must not count
        // against celestrak's window, so celestrak keeps its own timestamp.
        auto is_celestrak_url = [](const std::string &url)
        {
            return HttpRateLimiter::hostFromUrl(url) == "celestrak.org";
        };

        time_t celestrak_last = 0;
        try
        {
            celestrak_last = (time_t)std::stoull(h->get_meta("kepler_celestrak_last_fetch", "0"));
        }
        catch (std::exception &)
        {
        }

        time_t now_t = time(NULL);
        const bool celestrak_window_closed =
            !force && celestrak_last != 0 && now_t - celestrak_last < 7200;

        // A previous update hit a 5xx. CelesTrak asks that every client stop for at least 15 minutes
        // so the service can recover, and a restart must not immediately try again either, so the
        // deadline lives in the DB instead of in memory.
        time_t backoff_until = 0;
        try
        {
            backoff_until = (time_t)std::stoull(h->get_meta("kepler_server_backoff_until", "0"));
        }
        catch (std::exception &)
        {
        }

        if (!force && backoff_until > now_t)
        {
            logger->warn("Kepler update deferred: the feed returned a server error recently, %ld more "
                         "minute(s) to wait.",
                         (long)((backoff_until - now_t) / 60 + 1));
            return false;
        }

        bool fetched_anything = false;
        bool celestrak_skipped = false;

        // Stops the whole update when the server asks for quiet: continuing down the NORAD list is
        // what turns a temporary outage into a firewalled IP.
        auto stop_on_server_error = [&]() -> bool
        {
            if (kepler_last_http_result() != 3)
                return false;

            h->set_meta("kepler_server_backoff_until", std::to_string(time(NULL) + 900));
            logger->warn("Kepler update stopped: the server returned a 5xx error. CelesTrak asks that "
                         "all queries stop for at least 15 minutes so it can recover - no further "
                         "requests will be made until then.");
            return true;
        };

        logger->info("Updating Keplers...");
        std::vector<int> norads_to_fetch = satdump_cfg.main_cfg["kepler_settings"]["norads_to_fetch"].get<std::vector<int>>();
        std::vector<std::string> urls_to_fetch = satdump_cfg.main_cfg["kepler_settings"]["urls_to_fetch"].get<std::vector<std::string>>();

        // Any NORAD that arrived in the bulk feed counts as covered, so the per-NORAD fallback below
        // does not re-request it. Without this the fallback ran for every configured NORAD on every
        // update - five needless requests even when the feed had just supplied all five.
        std::vector<int> covered_norads;

        for (auto &url_str : urls_to_fetch)
        {
            if (http_abort_requests.load())
                break; // the application is closing: do not start another transfer

            if (celestrak_window_closed && is_celestrak_url(url_str))
            {
                celestrak_skipped = true;
                logger->info("Skipping %s: celestrak data does not refresh for %ld more minute(s)",
                             url_str.c_str(), (long)((7200 - (now_t - celestrak_last)) / 60));
                continue;
            }

            auto keps = tryFetchOMMFileFromURL(url_str);
            if (stop_on_server_error())
                return false;
            fetched_anything = fetched_anything || !keps.empty();
            if (!keps.empty() && is_celestrak_url(url_str))
                h->set_meta("kepler_celestrak_last_fetch", std::to_string(time(NULL)));

            h->tr_begin();
            for (auto &t : keps)
            {
                putKepler(t);
                covered_norads.push_back((int)t.satellite_number);
            }
            h->tr_end();
        }

        // Record the timestamp as soon as a pass has stored a catalog. The per-NORAD fallbacks below
        // can take several seconds and the app can be closed while they run, which used to lose the
        // stamp entirely - the next launch then reported "Never" and re-downloaded everything even
        // though the bulk data was already in the database.
        if (fetched_anything)
            h->set_meta("kepler_last_updated", std::to_string(time(0)));

        // Optional single-request fetch of all NORADs when a batch template is configured.
        std::string batch_tmpl;
        if (satdump_cfg.main_cfg["kepler_settings"].contains("url_batch_template") &&
            !satdump_cfg.main_cfg["kepler_settings"]["url_batch_template"].is_null())
        {
            try { batch_tmpl = satdump_cfg.main_cfg["kepler_settings"]["url_batch_template"].get<std::string>(); }
            catch (std::exception &e) { logger->warn("kepler_settings[url_batch_template] invalid: %s", e.what()); }
        }

        if (!batch_tmpl.empty() && !norads_to_fetch.empty())
        {
            auto batch_keps = tryFetchOMMsForNorads(norads_to_fetch, batch_tmpl);
            if (stop_on_server_error())
                return false;
            fetched_anything = fetched_anything || !batch_keps.empty();
            if (!batch_keps.empty() && is_celestrak_url(batch_tmpl))
                h->set_meta("kepler_celestrak_last_fetch", std::to_string(time(NULL)));

            h->tr_begin();
            for (auto &t : batch_keps)
            {
                putKepler(t);
                covered_norads.push_back(t.satellite_number);
            }
            h->tr_end();
        }

        // Per-NORAD fallback for any NORAD not covered by the batch request.
        std::string norad_tmpl;
        try
        {
            norad_tmpl = satdump_cfg.main_cfg["kepler_settings"]["url_template"].get<std::string>();
        }
        catch (std::exception &)
        {
        }
        const bool norad_tmpl_is_celestrak = is_celestrak_url(norad_tmpl);

        // A template without %NORAD% returns the whole active catalog, and that is the usual
        // workaround when celestrak is unreachable - so fetch it once and pick the wanted
        // satellites locally, instead of downloading the same feed again for every NORAD.
        const bool norad_tmpl_is_feed = norad_tmpl.find("%NORAD%") == std::string::npos;
        std::vector<KeplerData> norad_feed;
        bool norad_feed_fetched = false;

        for (int norad : norads_to_fetch)
        {
            if (http_abort_requests.load())
                break; // the application is closing: do not start another transfer

            if (std::find(covered_norads.begin(), covered_norads.end(), norad) != covered_norads.end())
                continue;

            if (celestrak_window_closed && norad_tmpl_is_celestrak)
            {
                celestrak_skipped = true;
                break; // every remaining NORAD would hit the same rule
            }

            // Bulk feed: one download serves every NORAD still missing from the database.
            if (norad_tmpl_is_feed)
            {
                if (!norad_feed_fetched)
                {
                    norad_feed = tryFetchOMMFileFromURL(norad_tmpl);
                    norad_feed_fetched = true;
                }

                if (stop_on_server_error())
                    return false;

                if (norad_feed.empty())
                    break; // nothing usable came back, and the reason is already logged

                const KeplerData *newest = nullptr;
                for (auto &k : norad_feed)
                    if ((int)k.satellite_number == norad && (newest == nullptr || k.epoch > newest->epoch))
                        newest = &k;

                if (newest == nullptr)
                {
                    logger->warn("Kepler feed has no record for NORAD %d (skipping)", norad);
                    continue;
                }

                putKepler(*newest);
                fetched_anything = true;
                continue;
            }

            auto tles = tryFetchSingleOMMwithNorad(norad);
            if (stop_on_server_error())
                return false;
            if (tles.size() == 1)
            {
                putKepler(tles[0]);
                fetched_anything = true;
                if (norad_tmpl_is_celestrak)
                    h->set_meta("kepler_celestrak_last_fetch", std::to_string(time(NULL)));
            }
            else if (tles.size() > 1)
                // Several records for one NORAD is a real anomaly. A feed that simply does not carry
                // this satellite is reported by the fetch itself - "(0)" here read like the server
                // had answered with an empty catalog.
                logger->error("There should only be one Kepler per norad! %d (%d)", norad, tles.size());
        }

        // Only when something celestrak was actually skipped - a config that never touches celestrak
        // must not print this at all.
        if (celestrak_skipped)
            logger->warn("CelesTrak fetch skipped: last celestrak download was %ld minute(s) ago and its "
                         "data refreshes every 2 hours. Other feeds were not affected.",
                         (long)((now_t - celestrak_last) / 60));

        if (!fetched_anything && celestrak_skipped)
        {
            // Nothing was fetched, so do not advance the timestamp - otherwise the UI would claim
            // an update that never happened and the next real attempt would be pushed out.
            return false;
        }

        // Shutting down: the fetch never completed, so do not record it as a successful update. Any
        // pass that did finish has already stamped the time above.
        if (http_abort_requests.load())
            return false;

        // Update last update timestamp & other stuff
        h->set_meta("kepler_last_updated", std::to_string(time(0)));
        h->set_meta("kepler_server_backoff_until", "0");

        // A successful refresh is the moment the table grows by a full generation, so it is also the
        // right moment to drop the generations nobody will read any more.
        pruneKeplerDatabase();

        logger->info("%d Keplers in database!", h->get_table_size("kepler"));
        all_ = get_all_tles();
        eventBus->fire_event<TLEsUpdatedEvent>(TLEsUpdatedEvent());
        return true;
    }

    void KeplerDBHandler::pruneKeplerDatabase(int keep_per_satellite)
    {
        std::lock_guard<std::recursive_mutex> lock(h->db_mutex);

        if (keep_per_satellite < 1)
            keep_per_satellite = 1;

        const int before = h->get_table_size("kepler");
        if (before == 0)
            return;

        char *err = nullptr;
        auto exec = [&](const std::string &sql) -> bool
        {
            if (sqlite3_exec(h->db, sql.c_str(), nullptr, nullptr, &err) == SQLITE_OK)
                return true;
            logger->error("Kepler DB prune: %s", err ? err : "unknown error");
            sqlite3_free(err);
            err = nullptr;
            return false;
        };

        // Also speeds up the existing "order by epoch desc" and "order by abs(epoch - ...)" lookups.
        exec("CREATE INDEX IF NOT EXISTS idx_kepler_sat_epoch ON kepler(satellite_number, epoch)");

        // Keep the newest N epochs per satellite. Counting the epochs newer than a row is cheap
        // because satellites only ever hold a handful of them.
        if (!exec("CREATE TEMP TABLE kepler_keep AS SELECT k.id AS id FROM kepler k WHERE "
                  "(SELECT COUNT(*) FROM kepler k2 WHERE k2.satellite_number = k.satellite_number "
                  "AND k2.epoch > k.epoch) < " +
                  std::to_string(keep_per_satellite)))
        {
            exec("DROP TABLE IF EXISTS kepler_keep");
            return;
        }

        exec("DELETE FROM kepler WHERE id NOT IN (SELECT id FROM kepler_keep)");
        exec("DROP TABLE IF EXISTS kepler_keep");

        const int after = h->get_table_size("kepler");
        const int removed = before - after;
        if (removed > 0)
            logger->info("Kepler DB: dropped %d expired epoch(s), %d left (%d kept per satellite)", removed, after,
                         keep_per_satellite);

        // Deleted pages are reused, not returned to the filesystem, so without this main.db stays at
        // its high-water mark. Only worth the rewrite when a real amount went away.
        if (removed > 1000)
            exec("VACUUM");
    }

    void KeplerDBHandler::putKepler(KeplerData kep)
    {
        std::lock_guard<std::recursive_mutex> lock(h->db_mutex);
        replaceAllStr(kep.name, "'", "''");
        std::string sql = "INSERT INTO kepler (id,"         //
                          " satellite_number,"              //
                          " element_number,"                //
                          " name,"                          //
                          " designator,"                    //
                          " epoch,"                         //
                          " inclination,"                   //
                          " right_ascension,"               //
                          " eccentricity,"                  //
                          " argument_of_perigee,"           //
                          " mean_anomaly,"                  //
                          " mean_motion,"                   //
                          " derivative_mean_motion,"        //
                          " second_derivative_mean_motion," //
                          " bstar_drag_term,"               //
                          " revolutions_at_epoch"           //
                          ") VALUES ('" +
                          to_string_with_precision(kep.satellite_number, 30) + "_" + to_string_with_precision(kep.epoch, 30) + "', '" + //
                          to_string_with_precision(kep.satellite_number, 30) + "', '" +                                                 //
                          to_string_with_precision(kep.element_number, 30) + "', '" +                                                   //
                          kep.name + "', '" +                                                                                           //
                          kep.designator + "', '" +                                                                                     //
                          to_string_with_precision(kep.epoch, 30) + "', '" +                                                            //
                          to_string_with_precision(kep.inclination, 30) + "', '" +                                                      //
                          to_string_with_precision(kep.right_ascension, 30) + "', '" +                                                  //
                          to_string_with_precision(kep.eccentricity, 30) + "', '" +                                                     //
                          to_string_with_precision(kep.argument_of_perigee, 30) + "', '" +                                              //
                          to_string_with_precision(kep.mean_anomaly, 30) + "', '" +                                                     //
                          to_string_with_precision(kep.mean_motion, 30) + "', '" +                                                      //
                          to_string_with_precision(kep.derivative_mean_motion, 30) + "', '" +                                           //
                          to_string_with_precision(kep.second_derivative_mean_motion, 30) + "', '" +                                    //
                          to_string_with_precision(kep.bstar_drag_term, 30) + "', '" +                                                  //
                          to_string_with_precision(kep.revolutions_at_epoch, 30) + "'" +                                                //
                          ") ON CONFLICT(id) DO UPDATE SET " +                                                                          //
                          "element_number='" + to_string_with_precision(kep.element_number, 30) + "', " +                               //
                          "name='" + kep.name + "', " +                                                                                 //
                          "designator='" + kep.designator + "', " +                                                                     //
                          "epoch='" + to_string_with_precision(kep.epoch, 30) + "', " +                                                 //
                          "inclination='" + to_string_with_precision(kep.inclination, 30) + "', " +                                     //
                          "right_ascension='" + to_string_with_precision(kep.right_ascension, 30) + "', " +                             //
                          "eccentricity='" + to_string_with_precision(kep.eccentricity, 30) + "', " +                                   //
                          "argument_of_perigee='" + to_string_with_precision(kep.argument_of_perigee, 30) + "', " +                     //
                          "mean_anomaly='" + to_string_with_precision(kep.mean_anomaly, 30) + "', " +                                   //
                          "mean_motion='" + to_string_with_precision(kep.mean_motion, 30) + "', " +                                     //
                          "derivative_mean_motion='" + to_string_with_precision(kep.derivative_mean_motion, 30) + "', " +               //
                          "second_derivative_mean_motion='" + to_string_with_precision(kep.second_derivative_mean_motion, 30) + "', " + //
                          "bstar_drag_term='" + to_string_with_precision(kep.bstar_drag_term, 30) + "', " +                             //
                          "revolutions_at_epoch='" + to_string_with_precision(kep.revolutions_at_epoch, 30) + "'" +                     //
                          ";";

        char *err = NULL;
        if (sqlite3_exec(h->db, sql.c_str(), NULL, 0, &err))
        {
            logger->error("Error inserting Kepler in database! %s (%s)", err, sql.c_str());
            sqlite3_free(err);
        }
    }

    bool KeplerDBHandler::getKepler(KeplerData &kep, int norad, time_t time)
    {
        std::lock_guard<std::recursive_mutex> lock(h->db_mutex);
        bool ret = false;

        // If no time is specified we assume current
        if (time == -1)
            time = getTime();

        // Fill a KeplerData structure from a stepped row.
        auto fillRow = [](KeplerData &kep, sqlite3_stmt *res)
        {
            kep.satellite_number = sqlite3_column_int(res, 0);
            kep.element_number = sqlite3_column_int(res, 1);
            kep.name = (char *)sqlite3_column_text(res, 2);
            kep.designator = (char *)sqlite3_column_text(res, 3);
            kep.epoch = sqlite3_column_double(res, 4);
            kep.inclination = sqlite3_column_double(res, 5);
            kep.right_ascension = sqlite3_column_double(res, 6);
            kep.eccentricity = sqlite3_column_double(res, 7);
            kep.argument_of_perigee = sqlite3_column_double(res, 8);
            kep.mean_anomaly = sqlite3_column_double(res, 9);
            kep.mean_motion = sqlite3_column_double(res, 10);
            kep.derivative_mean_motion = sqlite3_column_double(res, 11);
            kep.second_derivative_mean_motion = sqlite3_column_double(res, 12);
            kep.bstar_drag_term = sqlite3_column_double(res, 13);
            kep.revolutions_at_epoch = sqlite3_column_int(res, 14);
        };

        // DESC: we want the NEWEST set, not the oldest one.
        sqlite3_stmt *res = nullptr;
        if (sqlite3_prepare_v2(h->db,
                               ("select satellite_number, element_number, name, designator, epoch, inclination, right_ascension, eccentricity, argument_of_perigee, mean_anomaly, mean_motion, "
                                "derivative_mean_motion, second_derivative_mean_motion, bstar_drag_term, revolutions_at_epoch from kepler where satellite_number=" +
                                std::to_string(norad) + " order by epoch desc limit 1")
                                   .c_str(),
                               -1, &res, 0))
            logger->error("Couldn't fetch Kepler data from DB! " + std::string(sqlite3_errmsg(h->db)));
        else if (res != nullptr && sqlite3_step(res) == SQLITE_ROW)
        {
            fillRow(kep, res);

            // ASC: the smallest delta is the epoch CLOSEST to the requested time.
            sqlite3_stmt *res2 = nullptr;
            if (sqlite3_prepare_v2(h->db,
                                   ("select satellite_number, element_number, name, designator, epoch, inclination, right_ascension, eccentricity, argument_of_perigee, mean_anomaly, mean_motion, "
                                    "derivative_mean_motion, second_derivative_mean_motion, bstar_drag_term, revolutions_at_epoch from kepler where satellite_number=" +
                                    std::to_string(norad) + " order by abs(epoch - " + std::to_string(time) + ") asc limit 1")
                                       .c_str(),
                                   -1, &res2, 0))
                logger->error("Couldn't fetch Kepler data from DB! " + std::string(sqlite3_errmsg(h->db)));
            else if (res2 != nullptr && sqlite3_step(res2) == SQLITE_ROW)
            {
                fillRow(kep, res2);
                ret = true;
            }

            if (res2 != nullptr)
                sqlite3_finalize(res2);
        }

        if (res != nullptr)
            sqlite3_finalize(res);

        return ret;
    }

    std::vector<KeplerData> KeplerDBHandler::getAllNewestKepler()
    {
        std::lock_guard<std::recursive_mutex> lock(h->db_mutex);
        std::vector<KeplerData> all_keps;

        sqlite3_stmt *res = nullptr;

        if (sqlite3_prepare_v2(
                h->db,
                "SELECT c1.satellite_number, c1.element_number, c1.name, c1.designator, c1.epoch, c1.inclination, c1.right_ascension, c1.eccentricity, c1.argument_of_perigee, c1.mean_anomaly, "
                "c1.mean_motion, c1.derivative_mean_motion, c1.second_derivative_mean_motion, c1.bstar_drag_term, c1.revolutions_at_epoch FROM kepler c1 JOIN (SELECT satellite_number, MAX(epoch) "
                "AS Maxepoch FROM kepler GROUP BY satellite_number) c2 ON c1.satellite_number = c2.satellite_number AND c1.epoch = c2.Maxepoch;",
                -1, &res, 0) != SQLITE_OK)
            logger->error("Couldn't fetch Kepler data from DB! " + std::string(sqlite3_errmsg(h->db)));
        else
        {
            while (sqlite3_step(res) == SQLITE_ROW)
            {
                KeplerData kep;

                kep.satellite_number = sqlite3_column_int(res, 0);
                kep.element_number = sqlite3_column_int(res, 1);
                kep.name = (char *)sqlite3_column_text(res, 2);
                kep.designator = (char *)sqlite3_column_text(res, 3);
                kep.epoch = sqlite3_column_double(res, 4);
                kep.inclination = sqlite3_column_double(res, 5);
                kep.right_ascension = sqlite3_column_double(res, 6);
                kep.eccentricity = sqlite3_column_double(res, 7);
                kep.argument_of_perigee = sqlite3_column_double(res, 8);
                kep.mean_anomaly = sqlite3_column_double(res, 9);
                kep.mean_motion = sqlite3_column_double(res, 10);
                kep.derivative_mean_motion = sqlite3_column_double(res, 11);
                kep.second_derivative_mean_motion = sqlite3_column_double(res, 12);
                kep.bstar_drag_term = sqlite3_column_double(res, 13);
                kep.revolutions_at_epoch = sqlite3_column_int(res, 14);

                all_keps.push_back(kep);
            }
        }

        if (res != nullptr)
            sqlite3_finalize(res);

        return all_keps;
    }
} // namespace satdump