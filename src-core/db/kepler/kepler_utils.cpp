#include "core/config.h"
#include "kepler_handler.h"
#include "libs/predict/predict.h"
#include "logger.h"
#include "utils/format.h"
#include "utils/http.h"
#include "utils/string.h"
#include <algorithm>
#include <atomic>
#include <exception>
#include <thread>
#include "common/utils.h"
#include <cmath>

namespace satdump
{
    template <typename T>
    std::string strL(T val, int sz, bool leading_dec = false)
    {
        std::string str = to_string_with_precision(val, 30);

        if (str.size() > 2 && str[0] == '0' && str[1] == '.')
            str = leading_dec ? str.substr(2, str.size() - 2) : str.substr(1, str.size() - 1);

        if (str.size() > 3 && str[0] == '-' && str[1] == '0' && str[2] == '.')
            str = leading_dec ? ("-" + str.substr(3, str.size() - 3)) : ("-" + str.substr(2, str.size() - 2));

        if (str.size() > sz)
            str.resize(sz);
        if (str.size() < sz)
            while (str.size() < sz)
                str = " " + str;

        return str;
    }

    std::string strLE(double val, int sz)
    {
        // Packed TLE form: value sign, (sz - 3) mantissa digits with an implied leading decimal
        // point, then the exponent's SIGN and one exponent digit. So -.2934936E+1 is "-29349+1".
        if (val == 0)
        {
            std::string res(sz - 2, '0');
            return res + "-0";
        }
        else if (val > -1 && val < 1)
        {
            int mult = 0;
            while (fmod(val * pow(10, mult), 1) != 0)
                mult++;

            // logger->critical("%d %d", mult, mult - (sz - 3));

            int coef = mult - (sz - 3);

            int coefflen = std::to_string(coef).size();

            std::string res = std::to_string((int)(val * pow(10, mult)));

            if (res.size() > sz - 1 - coefflen)
                res.resize(sz - 1 - coefflen);
            if (res.size() < sz - 1 - coefflen)
                while (res.size() < sz - 1 - coefflen)
                    res = " " + res;

            res += "-";
            res += std::to_string(coef);

            return res;
        }
        else
        {
            // Magnitude >= 1, i.e. a POSITIVE exponent. The old code threw here, and for negative
            // values it fell into the fmod() loop above, whose condition never becomes false --
            // an infinite loop. Both are reachable with real data: Celestrak and ReTLEctor publish
            // "-.2934936E+1" (= -2.93) for genuine objects. A single such row in the database
            // aborted (or hung) the app on every start while it rebuilt TLEs.
            double a = fabs(val);
            int exp = 0;
            while (a >= 1.0 && exp < 10)
            {
                a /= 10.0;
                exp++;
            }

            if (exp > 9)
                throw satdump_exception("Error, value too large to encode!");

            int mant = (int)llround(a * pow(10, sz - 3));
            if (mant >= (int)pow(10, sz - 3)) // rounding carried into an extra digit
            {
                mant /= 10;
                exp++;
            }

            std::string res = std::to_string(mant);
            while (res.size() < (size_t)(sz - 3))
                res = "0" + res;

            return std::string(val < 0 ? "-" : " ") + res + "+" + std::to_string(exp);
        }
    }

    // TLE checksum: digits add their value, '-' adds 1, anything else adds 0
    static char tleChecksum(const std::string &line)
    {
        int sum = 0;
        for (char c : line)
        {
            if (c == '-')
                sum++;
            else if (c >= '0' && c <= '9')
                sum += c - '0';
        }
        return (char)('0' + (sum % 10));
    }

    TLE keplerToTle(KeplerData kep)
    {
        TLE tle;
        tle.name = kep.name;
        tle.norad = kep.satellite_number;
        tle.time = kep.epoch;

        int tle_id = kep.satellite_number > 99999 ? 99999 : kep.satellite_number;

        time_t tmptime = kep.epoch;
        // A corrupted/uninitialized epoch dereferenced a NULL gmtime() result and crashed. Return an
        // empty TLE so get_all_tles() can skip the row.
        struct tm *tmp_tm = gmtime(&tmptime);
        if (tmp_tm == nullptr)
            return TLE();
        tm timeS = *tmp_tm;
        int year = timeS.tm_year;
        // logger->critical(year);
        memset(&timeS, 0, sizeof(struct tm));
        timeS.tm_year = year;
        double yearT = timegm(&timeS);

        double days = (kep.epoch - yearT) / (3600.0 * 24.0);

        std::string des = kep.designator;
        if (des.size() == 9)
        {
            std::string ori = des;
            des.resize(8);

            for (auto &c : des)
                c = ' ';

            des[0] = ori[2];
            des[1] = ori[3];

            des[2] = ori[5];
            des[3] = ori[6];
            des[4] = ori[7];

            des[5] = ori[8];
        }
        else
            des.resize(8, ' ');

        tle.line1 = "1 " +                                              // Line Number
                    strL(tle_id, 5) +                                   // Satellite Number
                    "U " +                                              // Classification
                    des +                                               // International Designator
                    " " + strL(year - 100, 2) +                         // EPoch Year (last 2)
                    strL(days, 12) +                                    // Epoch DOY
                    " " + strL(kep.derivative_mean_motion, 10) +        // First derivative mean motion
                    " " + strLE(kep.second_derivative_mean_motion, 8) + // Second derivative mean motion
                    " " + strLE(kep.bstar_drag_term, 8) +               // Drag term
                    " 0 " +                                             // Ephemeris type
                    strL(kep.element_number, 4);                        // Element set number
        tle.line1 += tleChecksum(tle.line1);                            // Checksum

        tle.line2 = "2 " +                                   // Line Number
                    strL(tle_id, 5) +                        // Satellite Number
                    " " + strL(kep.inclination, 8) +         // Inclination
                    " " + strL(kep.right_ascension, 8) +     // Right Ascension
                    " " + strL(kep.eccentricity, 7, 1) +     // Eccentricity
                    " " + strL(kep.argument_of_perigee, 8) + // Arg of perigee
                    " " + strL(kep.mean_anomaly, 8) +        // Mean anomaly
                    " " + strL(kep.mean_motion, 11) +        // Mean motion
                    strL(kep.revolutions_at_epoch, 5);       // Revs at epoch
        tle.line2 += tleChecksum(tle.line2);             // Checksum

        return tle;
    }

    bool ccsdsOmmToKepler(std::string omm, KeplerData &kep)
    {
        try
        {
            // Strip a potential trailing CR, as those feeds are often served with CRLF line endings
            while (omm.size() > 0 && (omm.back() == '\r' || omm.back() == '\n'))
                omm.pop_back();

            auto elems = splitString(omm, ',');

            // >= and not ==, as providers may append extra columns. Only the first 17 are used.
            if (elems.size() < 17)
                return false;

            // Skip the CSV header row, if present
            if (elems[0] == "OBJECT_NAME")
                return false;

            std::tm timeS;
            double seconds;
            memset(&timeS, 0, sizeof(std::tm));
            // Require a valid epoch: otherwise kep.epoch kept its stack garbage (the struct had no
            // initializers) and that value was written to the database, to be dereferenced through
            // gmtime() on the next start.
            if (sscanf(elems[2].c_str(), "%4d-%2d-%2dT%2d:%2d:%lf", &timeS.tm_year, &timeS.tm_mon, &timeS.tm_mday, &timeS.tm_hour, &timeS.tm_min, &seconds) != 6)
                return false;

            timeS.tm_year -= 1900;
            timeS.tm_mon -= 1;
            kep.epoch = timegm(&timeS) + seconds;

            kep.name = elems[0];
            kep.designator = elems[1];

            kep.mean_motion = std::stod(elems[3]);
            kep.eccentricity = std::stod(elems[4]);
            kep.inclination = std::stod(elems[5]);
            kep.right_ascension = std::stod(elems[6]);
            kep.argument_of_perigee = std::stod(elems[7]);
            kep.mean_anomaly = std::stod(elems[8]);

            kep.satellite_number = std::stod(elems[11]);
            kep.element_number = std::stod(elems[12]);
            kep.revolutions_at_epoch = std::stod(elems[13]);

            kep.bstar_drag_term = std::stod(elems[14]);
            kep.derivative_mean_motion = std::stod(elems[15]);
            kep.second_derivative_mean_motion = std::stod(elems[16]);

            // Only reject values that cannot be encoded at all. Magnitudes >= 1 are LEGITIMATE --
            // Celestrak publishes BSTAR as "-.2934936E+1" and the packed TLE field carries a signed
            // exponent -- so they must not be filtered out here; strLE() encodes them.
            if (!std::isfinite(kep.bstar_drag_term) || !std::isfinite(kep.second_derivative_mean_motion) || !std::isfinite(kep.epoch))
            {
                logger->warn("Skipping OMM %s (%s): non-finite element value", kep.name.c_str(), kep.designator.c_str());
                return false;
            }
        }
        catch (std::exception &e)
        {
            return false;
        }

        return true;
    }

    bool tleToKepler(TLE tle, KeplerData &kep)
    {
        auto tle_ephems = predict_parse_tle(tle.line1.c_str(), tle.line2.c_str());

        if (!tle_ephems)
            return false;

        kep.satellite_number = tle_ephems->satellite_number; // Satellite number
        kep.element_number = tle_ephems->element_number;     // Element number
        kep.name = tle.name;                                 // Satellite Name
        kep.designator = tle_ephems->designator;             // International designator

        std::tm timeS;
        memset(&timeS, 0, sizeof(std::tm));
        timeS.tm_year = (2000 + tle_ephems->epoch_year) - 1900;
        kep.epoch = timegm(&timeS) + tle_ephems->epoch_day * (3600. * 24.);

        kep.inclination = tle_ephems->inclination;                                     // Inclination
        kep.right_ascension = tle_ephems->right_ascension;                             // Right Ascension of the Ascending Node [Degrees]
        kep.eccentricity = tle_ephems->eccentricity;                                   // Eccentricity
        kep.argument_of_perigee = tle_ephems->argument_of_perigee;                     // Argument of Perigee [Degrees]
        kep.mean_anomaly = tle_ephems->mean_anomaly;                                   // Mean Anomaly [Degrees]
        kep.mean_motion = tle_ephems->mean_motion;                                     // Mean Motion [Revs per day]
        kep.derivative_mean_motion = tle_ephems->derivative_mean_motion;               // First Time Derivative of the Mean Motion divided by two
        kep.second_derivative_mean_motion = tle_ephems->second_derivative_mean_motion; // Second Time Derivative of Mean Motion divided by six
        kep.bstar_drag_term = tle_ephems->bstar_drag_term;                             // BSTAR drag term
        kep.revolutions_at_epoch = tle_ephems->revolutions_at_epoch;                   // Number of revolutions around Earth at epoch

        predict_destroy_orbital_elements(tle_ephems);

        return true;
    }

    std::vector<KeplerData> parseCcsdsOmmFile(std::string fileCont)
    {
        std::istringstream omm_stream(fileCont);

        std::vector<KeplerData> keps;

        int total_lines = 0;

        std::string this_line;
        while (std::getline(omm_stream, this_line))
        {
            if (this_line.find_first_not_of(" \t\r\n") == std::string::npos)
                continue;

            KeplerData kep;
            total_lines++;
            if (ccsdsOmmToKepler(this_line, kep))
                keps.push_back(kep);
        }

        if (keps.size() == 0 && total_lines > 0)
            logger->warn("Parsed no valid Kepler out of %d OMM lines! The feed format may have changed.", total_lines);

        return keps;
    }

    // Last HTTP result from a Kepler fetch, so updateKeplerDatabase() can tell a server outage (3)
    // apart from an ordinary failure: on 5xx every remaining request has to stop, rather than be
    // repeated for each NORAD in the list.
    static std::atomic<int> kepler_last_http{-1};

    int kepler_last_http_result() { return kepler_last_http.load(); }

    std::vector<KeplerData> tryFetchOMMFileFromURL(std::string url_str)
    {
        bool success = true;
        std::vector<KeplerData> new_registry;

        logger->info(url_str);
        std::string result;
        int http_res = 1, trials = 0;
        while (trials < 3)
        {
            http_res = perform_http_request(url_str, result);
            kepler_last_http.store(http_res);
            if (http_res == 0)
            {
                new_registry = parseCcsdsOmmFile(result);
                success = new_registry.size() > 0;
                if (success)
                    break;
            }
            else
                success = false;

            // 2 means the server refused and will keep refusing (4xx). Retrying only burns the
            // allowance - celestrak firewalls IPs that collect enough of them in a day. 3 is a 5xx:
            // the server is asking everyone to stop, so stop here too.
            if (http_res == 2 || http_res == 3)
                break;

            trials++;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            logger->info("Failed getting OMMs. Retrying...");
        }

        if (!success)
            logger->warn("Failed to get OMM for %s", url_str.c_str());

        return new_registry;
    }

    std::vector<KeplerData> tryFetchSingleOMMwithNorad(int norad)
    {
        bool success = true;
        std::vector<KeplerData> new_registry;

        std::string url_str = satdump_cfg.main_cfg["kepler_settings"]["url_template"].get<std::string>();
        while (url_str.find("%NORAD%") != std::string::npos)
            url_str.replace(url_str.find("%NORAD%"), 7, std::to_string(norad));

        logger->info(url_str);
        std::string result;
        int http_res = 1, trials = 0;
        while (trials < 3)
        {
            http_res = perform_http_request(url_str, result);
            kepler_last_http.store(http_res);
            if (http_res == 0)
            {
                new_registry = parseCcsdsOmmFile(result);
                success = new_registry.size() > 0;
                if (success)
                    break;
            }
            else
                success = false;

            // 2 means the server refused and will keep refusing (4xx). Retrying only burns the
            // allowance - celestrak firewalls IPs that collect enough of them in a day. 3 is a 5xx:
            // the server is asking everyone to stop, so stop here too.
            if (http_res == 2 || http_res == 3)
                break;

            trials++;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            logger->info("Failed getting Kepler. Retrying...");
        }

        // Nothing guarantees the response holds only this satellite: the shipped default template
        // (celestrak CATNR=%NORAD%) does, but pointing url_template at a bulk feed is the usual
        // workaround when celestrak is unreachable, and that returns the entire active catalog.
        // Without this filter the caller's "exactly one result" check then fails and nothing is
        // stored - while every NORAD in the list re-downloads the whole feed.
        if (!new_registry.empty())
        {
            std::vector<KeplerData> mine;
            for (auto &k : new_registry)
                if ((int)k.satellite_number == norad)
                    mine.push_back(k);

            if (mine.size() > 1)
            {
                auto newest = std::max_element(mine.begin(), mine.end(),
                                               [](const KeplerData &a, const KeplerData &b)
                                               { return a.epoch < b.epoch; });
                mine.clear();
                mine.push_back(*newest);
            }

            if (mine.empty())
                logger->warn("Kepler feed returned %d record(s), none for NORAD %d",
                             (int)new_registry.size(), norad);

            new_registry = mine;
            success = !new_registry.empty();
        }

        if (!success)
            logger->error("Error updating Kepler for %d. Ignoring!", norad);

        return new_registry;
    }

    std::vector<KeplerData> tryFetchOMMsForNorads(const std::vector<int> &norads,
                                                  const std::string &batch_url_template)
    {
        std::vector<KeplerData> new_registry;
        if (norads.empty())
            return new_registry;

        std::string url_str = batch_url_template;
        if (url_str.find("%NORADS%") == std::string::npos)
        {
            logger->warn("url_batch_template has no %%NORADS%% placeholder; skipping batch fetch");
            return new_registry;
        }

        std::string norad_list;
        for (size_t i = 0; i < norads.size(); i++)
        {
            if (i > 0)
                norad_list += ",";
            norad_list += std::to_string(norads[i]);
        }
        while (url_str.find("%NORADS%") != std::string::npos)
            url_str.replace(url_str.find("%NORADS%"), 8, norad_list);

        logger->info(url_str);
        std::string result;
        int http_res = 1, trials = 0;
        while (trials < 3)
        {
            http_res = perform_http_request(url_str, result);
            kepler_last_http.store(http_res);
            if (http_res == 0)
            {
                new_registry = parseCcsdsOmmFile(result);
                if (!new_registry.empty())
                    break;
            }

            // 2 = permanent refusal, 3 = 5xx: in both cases retrying only hurts.
            if (http_res == 2 || http_res == 3)
                break;

            trials++;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            logger->info("Failed getting batched OMMs. Retrying...");
        }

        if (new_registry.empty())
            logger->warn("Failed to get batched OMMs for %d NORAD(s) from %s", (int)norads.size(), url_str.c_str());

        return new_registry;
    }
} // namespace satdump