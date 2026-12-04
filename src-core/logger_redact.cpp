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

    // settings.json has two shapes a credential can take: a bare value ("key": "x") or a typed
    // wrapper ({"type": ..., "value": x}). redact_sensitive() stops at the '{' and leaves the value
    // inside the wrapper untouched, and it deliberately does not treat "login"/"qth" as credentials
    // because those words are benign in log prose. A settings file is different: every such key is
    // either a credential or a station position, and this path only runs when the file could not be
    // parsed, so it has to work textually.
    std::string redact_settings_line(const std::string &line)
    {
        static const char *labels[] = {"password", "passwd", "secret",     "token", "api_key",
                                       "apikey",   "identity", "cookie",   "authorization",
                                       "credential", "login",  "qth"};

        std::string out = line;
        size_t pos = 0;

        while ((pos = out.find('"', pos)) != std::string::npos)
        {
            size_t key_end = out.find('"', pos + 1);
            if (key_end == std::string::npos)
                break;

            std::string key = out.substr(pos + 1, key_end - pos - 1);
            std::string lower = key;
            for (auto &c : lower)
                c = (char)std::tolower((unsigned char)c);

            bool credential = false;
            for (const char *l : labels)
                if (lower.find(l) != std::string::npos)
                    credential = true;

            if (!credential)
            {
                pos = key_end + 1;
                continue;
            }

            // Skip the separator, then an optional {"...value": } wrapper.
            size_t k = out.find(':', key_end);
            if (k == std::string::npos)
                break;
            k++;
            while (k < out.size() && (out[k] == ' ' || out[k] == '\t'))
                k++;

            size_t value_key = out.find("\"value\"", k);
            size_t brace = out.find('{', k);
            if (brace != std::string::npos && value_key != std::string::npos && value_key < out.find('}', k))
                k = out.find(':', value_key) + 1;

            while (k < out.size() && (out[k] == ' ' || out[k] == '\t'))
                k++;

            // A quoted value is replaced inside its quotes, so the line stays valid-looking JSON.
            size_t vstart = k, vend = k;
            if (k < out.size() && (out[k] == '"' || out[k] == '\''))
            {
                char q = out[k];
                vstart = k + 1;
                vend = out.find(q, vstart);
                if (vend == std::string::npos)
                    break;
            }
            else
            {
                while (vend < out.size() && !std::isspace((unsigned char)out[vend]) && out[vend] != ',' &&
                       out[vend] != '}' && out[vend] != ']')
                    vend++;
            }

            if (vend > vstart)
            {
                out.replace(vstart, vend - vstart, "***");
                pos = vstart + 3;
            }
            else
                pos = vend + 1;
        }

        return out;
    }

