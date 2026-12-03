#define SATDUMP_DLL_EXPORT 1
#include "logger.h"
#include <cctype>
#include <cstring>

    // Credentials reach the log through several paths: a URL carrying identity=...&password=..., a
    // secret echoed back in an error, a token in a header dump. The tester's main.db already leaked
    // their EUMETSAT key once by being attached to a report, and log files travel the same way - so
    // scrub the values at one choke point instead of chasing every call site.

    static bool starts_with_ci(const std::string &s, size_t pos, const char *word)
    {
        for (size_t i = 0; word[i]; i++)
        {
            if (pos + i >= s.size())
                return false;
            if ((char)std::tolower((unsigned char)s[pos + i]) != word[i])
                return false;
        }
        return true;
    }

    // Deliberately excludes the bare word "key": it appears in normal logs (keyframe, key=theme).
    // Only labels that are unambiguously credential-bearing are matched.
    std::string redact_sensitive(const std::string &msg)
    {
        static const char *labels[] = {"password", "passwd", "secret", "token", "api_key", "apikey",
                                       "identity", "cookie", "authorization", "credential"};

        // Cheap early out: a credential can only follow a separator.
        if (msg.find('=') == std::string::npos && msg.find(':') == std::string::npos)
            return msg;

        std::string out = msg;
        const size_t n = out.size();

        for (size_t i = 0; i < n; i++)
        {
            for (const char *lab : labels)
            {
                if (!starts_with_ci(out, i, lab))
                    continue;

                // The label may carry a suffix, e.g. eumetsat_credentials_key or api-key.
                size_t j = i + std::strlen(lab);
                while (j < n && (std::isalnum((unsigned char)out[j]) || out[j] == '_' || out[j] == '-'))
                    j++;

                size_t k = j;
                while (k < n && (out[k] == ' ' || out[k] == '"' || out[k] == '\''))
                    k++;
                if (k >= n || (out[k] != '=' && out[k] != ':'))
                    continue; // label mentioned but not assigned anything

                k++;
                while (k < n && (out[k] == ' ' || out[k] == '"' || out[k] == '\''))
                    k++;

                // An Authorization header carries a scheme word ("Bearer", "Basic") plus the token, so
                // redacting only the first word would leave the secret visible. Take the whole line.
                const bool is_auth_header = std::strcmp(lab, "authorization") == 0;

                size_t vstart = k;
                if (is_auth_header)
                {
                    while (k < n && out[k] != '\n')
                        k++;
                }
                else
                {
                    while (k < n && !std::isspace((unsigned char)out[k]) && out[k] != '"' && out[k] != '\'' &&
                           out[k] != ',' && out[k] != ')' && out[k] != '&' && out[k] != ';')
                        k++;
                }

                if (k > vstart && (k - vstart) >= 3)
                {
                    out.replace(vstart, k - vstart, "***");
                    i = vstart;
                }
                break;
            }
        }

        return out;
    }
