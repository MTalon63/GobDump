#define SATDUMP_DLL_EXPORT 1
#include "http.h"
#include "http_ratelimit.h"
#include "logger.h"
#include "satdump_vars.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <curl/curl.h>
#include <mutex>
#include <string>

#define CURL_TIMEOUT 5000
#define CURL_CONNECT_TIMEOUT 5
#define CURL_MAX_REDIRS 10

namespace satdump
{
    // Must run once: it is not thread-safe, and CURL_GLOBAL_ALL means curl_global_cleanup
    // would call WSACleanup() process-wide (which must NOT be called here).
    void ensure_curl_global_init()
    {
        static std::once_flag curl_init_flag;
        std::call_once(curl_init_flag, []() { curl_global_init(CURL_GLOBAL_ALL); });
    }
    size_t curl_write_std_string(void *contents, size_t size, size_t nmemb, std::string *s)
    {
        size_t newLength = size * nmemb;
        try
        {
            s->append((char *)contents, newLength);
        }
        catch (std::bad_alloc &)
        {
            return 0;
        }
        return newLength;
    }

    int curl_float_progress_func(void *ptr, curl_off_t TotalToDownload, curl_off_t NowDownloaded, curl_off_t TotalToUpload, curl_off_t NowUploaded)
    {
        float *pptr = (float *)ptr;
        if (TotalToDownload != 0)
            *pptr = (float)NowDownloaded / (float)TotalToDownload;
        else if (TotalToUpload != 0)
            *pptr = (float)NowUploaded / (float)TotalToUpload;
        return 0;
    }

    // Set during shutdown so an in-flight transfer aborts within milliseconds instead of holding the
    // exiting thread for up to the connection timeout.
    std::atomic<bool> http_abort_requests{false};

    int curl_abortable_progress_func(void *ptr, curl_off_t TotalToDownload, curl_off_t NowDownloaded,
                                     curl_off_t TotalToUpload, curl_off_t NowUploaded)
    {
        if (http_abort_requests.load())
            return 1; // aborts the transfer (CURLE_ABORTED_BY_CALLBACK)

        if (ptr != nullptr)
            return curl_float_progress_func(ptr, TotalToDownload, NowDownloaded, TotalToUpload, NowUploaded);

        return 0;
    }

    struct RetryAfterCapture
    {
        std::string value;
        static const std::string header_name;
    };
    const std::string RetryAfterCapture::header_name = "retry-after:";

    size_t curl_header_retry_after(char *buffer, size_t size, size_t nitems, RetryAfterCapture *out)
    {
        size_t len = size * nitems;
        std::string line(buffer, len);
        // Header lines are case-insensitive.
        std::string lower = line;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
        if (lower.rfind(RetryAfterCapture::header_name, 0) == 0)
        {
            std::string value = line.substr(RetryAfterCapture::header_name.size());
            size_t first = value.find_first_not_of(" \t\r\n");
            if (first != std::string::npos)
                value = value.substr(first);
            out->value = value;
        }
        return len;
    }

    // Printable prefix of an error body, for logs.
    static std::string http_body_snippet(const std::string &body, size_t max_len = 160)
    {
        std::string out;
        out.reserve(std::min(body.size(), max_len));
        for (char c : body)
        {
            if (out.size() >= max_len)
                break;
            unsigned char uc = (unsigned char)c;
            out.push_back((uc >= 0x20 && uc < 0x7F) ? c : ' ');
        }
        return out;
    }

    // Rate-limits the host, performs the request with bounded 429 retries, and reports
    // results so the limiter can back off.
    static int perform_http_request_internal(std::string url_str, std::string &result, std::string added_header,
                                             std::string post_req, bool is_post, float *progress)
    {
        const int max_429_retries = 2; // plus the initial attempt
        // int, not bool: the return contract has three states (0 success, 1 retryable, 2 permanent).
        int ret = 1;

        ensure_curl_global_init();

        std::string host = HttpRateLimiter::hostFromUrl(url_str);

        for (int attempt = 0; attempt <= max_429_retries; attempt++)
        {
            HttpRateLimiter::get().acquire(host);

            CURL *curl = curl_easy_init();
            if (!curl)
                return 1;

            char error_buffer[CURL_ERROR_SIZE] = {0};
            RetryAfterCapture retry_after;
            CURLcode res;

            result.clear();

            // Follow bounded redirects; many mirrors and load balancers use them.
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_MAXREDIRS, (long)CURL_MAX_REDIRS);
            // Never let cURL use signals: this helper is called from worker threads.
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            // Installed on every request, not only those that want a progress bar: the UI shutdown
            // sets http_abort_requests so it does not have to wait out a stalled transfer.
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_abortable_progress_func);

            curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, std::string((std::string) "GobDump/v" + satdump::SATDUMP_VERSION).c_str());
            curl_easy_setopt(curl, CURLOPT_URL, url_str.c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_std_string);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, CURL_TIMEOUT);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, CURL_CONNECT_TIMEOUT);
            curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_retry_after);
            curl_easy_setopt(curl, CURLOPT_HEADERDATA, &retry_after);

#ifdef CURLSSLOPT_NATIVE_CA
            curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
#endif

            struct curl_slist *chunk = NULL;
            if (added_header != "")
            {
                chunk = curl_slist_append(chunk, added_header.c_str());
                curl_easy_setopt(curl, CURLOPT_HTTPHEADER, chunk);
            }

            if (is_post)
            {
                curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_req.c_str());
                // Keep POST across redirects; cURL's default downgrades it to GET.
                curl_easy_setopt(curl, CURLOPT_POSTREDIR, (long)CURL_REDIR_POST_ALL);
            }

            if (progress != nullptr)
                // The callback is already the abortable one, which forwards to this pointer.
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, progress);

            res = curl_easy_perform(curl);

            long http_code = 0;
            if (res == CURLE_OK)
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

            curl_easy_cleanup(curl);
            if (chunk != NULL)
                curl_slist_free_all(chunk);

            if (res != CURLE_OK)
            {
                if (strlen(error_buffer))
                    logger->error("curl_easy_perform() failed: %s", error_buffer);
                else
                    logger->error("curl_easy_perform() failed: %s", curl_easy_strerror(res));

                // A transfer cancelled because the application is shutting down must not be retried:
                // report it as permanent so every caller's retry loop stops at once. Otherwise the
                // one-second sleeps between attempts outlast the shutdown watchdog.
                ret = http_abort_requests.load() ? 2 : 1;
                break; // transport error: not rate-limit related
            }

            if (http_code == 429)
            {
                // Record the penalty; the next acquire() waits out the Retry-After.
                HttpRateLimiter::get().reportResult(host, 429, retry_after.value);
                ret = 1;
                continue; // re-acquire (blocks for the penalty) and retry
            }

            HttpRateLimiter::get().reportResult(host, http_code, retry_after.value);

            // Only 2xx (or no HTTP status) is success; error bodies must not reach parsers.
            if (http_code == 0 || (http_code >= 200 && http_code < 300))
            {
                ret = 0;
            }
            else
            {
                // 4xx is the server saying "do not ask again like this". CelesTrak answers a repeat
                // download inside the same 2-hour GP update window with 403, and firewalls IPs that
                // accumulate 1000+ of them in a day - so retrying is actively harmful, and the body
                // carries the explanation the user needs. 408/429 are the exceptions: those mean
                // "later", not "never".
                const bool permanent = http_code >= 400 && http_code < 500 &&
                                       http_code != 408 && http_code != 429;
                // 5xx is the server telling everyone to stop. CelesTrak asks for all queries to
                // cease for at least 15 minutes so the service can recover, and a client that
                // keeps asking prolongs the outage for every other user. Reported separately (3) so
                // a caller running a batch can abort the whole batch instead of moving on.
                const bool server_error = http_code >= 500 && http_code < 600;

                logger->error("HTTP request to %s failed with status %ld%s", url_str.c_str(), http_code,
                              permanent ? " (will not be retried)"
                                        : (server_error ? " (server error - stop querying)" : ""));
                if (!result.empty())
                    logger->error("Server said: %s", http_body_snippet(result).c_str());

                ret = permanent ? 2 : (server_error ? 3 : 1);
            }
            break;
        }

        return ret;
    }

    int perform_http_request(std::string url_str, std::string &result, std::string added_header, float *progress)
    {
        return perform_http_request_internal(url_str, result, added_header, "", false, progress);
    }

    int perform_http_request_post(std::string url_str, std::string &result, std::string post_req, std::string added_header)
    {
        return perform_http_request_internal(url_str, result, added_header, post_req, true, nullptr);
    }
} // namespace satdump