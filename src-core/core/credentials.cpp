#define SATDUMP_DLL_EXPORT 1

#include "credentials.h"
#include "logger.h"

#if defined(_WIN32)
#include <windows.h>
#include <wincred.h>
#elif defined(CREDS_HAVE_SECURITY)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#elif defined(CREDS_HAVE_LIBSECRET)
#include <libsecret/secret.h>
#endif

#include <cstring>

namespace satdump
{
    namespace creds
    {
        const char *marker() { return "$keyring$"; }

        // The store is reachable from CLI paths that run before logging exists.
        template <typename... A> static void credsWarn(const char *fmt, A... a)
        {
            if (logger != nullptr)
                logger->warn(fmt, a...);
        }

#if defined(_WIN32)
        static std::wstring targetName(const std::string &id)
        {
            std::string name = "GobDump/" + id;
            int len = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), (int)name.size(), nullptr, 0);
            std::wstring out(len, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, name.c_str(), (int)name.size(), out.data(), len);
            return out;
        }

        bool isAvailable() { return true; }

        bool store(const std::string &id, const std::string &secret)
        {
            if (secret.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE)
            {
                credsWarn("Credential '%s' exceeds the Windows credential size limit, keeping it in the config", id.c_str());
                return false;
            }

            std::wstring target = targetName(id);
            CREDENTIALW cred;
            memset(&cred, 0, sizeof(cred));
            cred.Type = CRED_TYPE_GENERIC;
            cred.TargetName = (LPWSTR)target.c_str();
            cred.CredentialBlobSize = (DWORD)secret.size();
            cred.CredentialBlob = (LPBYTE)const_cast<char *>(secret.data());
            cred.Persist = CRED_PERSIST_LOCAL_MACHINE;

            if (!CredWriteW(&cred, 0))
            {
                credsWarn("Could not store credential '%s' in the Windows credential store (error %lu)", id.c_str(), GetLastError());
                return false;
            }
            return true;
        }

        bool load(const std::string &id, std::string &secret)
        {
            PCREDENTIALW cred = nullptr;
            if (!CredReadW(targetName(id).c_str(), CRED_TYPE_GENERIC, 0, &cred))
                return false;
            secret.assign((const char *)cred->CredentialBlob, cred->CredentialBlobSize);
            CredFree(cred);
            return true;
        }

        bool erase(const std::string &id)
        {
            if (CredDeleteW(targetName(id).c_str(), CRED_TYPE_GENERIC, 0))
                return true;
            return GetLastError() == ERROR_NOT_FOUND;
        }

#elif defined(CREDS_HAVE_SECURITY)
        static CFStringRef cfString(const std::string &s)
        {
            return CFStringCreateWithBytes(nullptr, (const UInt8 *)s.data(), (CFIndex)s.size(), kCFStringEncodingUTF8, false);
        }

        static CFDictionaryRef cfQuery(CFStringRef service, CFStringRef account, CFDataRef data, bool with_value)
        {
            const void *keys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecValueData};
            const void *vals[] = {kSecClassGenericPassword, service, account, data};
            return CFDictionaryCreate(nullptr, keys, vals, with_value ? 4 : 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        }

        bool isAvailable() { return true; }

        bool store(const std::string &id, const std::string &secret)
        {
            CFStringRef service = cfString("GobDump");
            CFStringRef account = cfString(id);
            CFDataRef data = CFDataCreate(nullptr, (const UInt8 *)secret.data(), (CFIndex)secret.size());

            CFDictionaryRef add = cfQuery(service, account, data, true);
            OSStatus status = SecItemAdd(add, nullptr);
            CFRelease(add);

            if (status == errSecDuplicateItem)
            {
                CFDictionaryRef find = cfQuery(service, account, nullptr, false);
                const void *ukeys[] = {kSecValueData};
                const void *uvals[] = {data};
                CFDictionaryRef update = CFDictionaryCreate(nullptr, ukeys, uvals, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                status = SecItemUpdate(find, update);
                CFRelease(update);
                CFRelease(find);
            }

            CFRelease(data);
            CFRelease(account);
            CFRelease(service);

            if (status != errSecSuccess)
            {
                credsWarn("Could not store credential '%s' in the macOS keychain (OSStatus %d)", id.c_str(), (int)status);
                return false;
            }
            return true;
        }

        bool load(const std::string &id, std::string &secret)
        {
            CFStringRef service = cfString("GobDump");
            CFStringRef account = cfString(id);
            const void *keys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecReturnData, kSecMatchLimit};
            const void *vals[] = {kSecClassGenericPassword, service, account, kCFBooleanTrue, kSecMatchLimitOne};
            CFDictionaryRef query = CFDictionaryCreate(nullptr, keys, vals, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

            CFTypeRef result = nullptr;
            OSStatus status = SecItemCopyMatching(query, &result);
            CFRelease(query);
            CFRelease(account);
            CFRelease(service);

            if (status != errSecSuccess || result == nullptr)
                return false;

            CFDataRef data = (CFDataRef)result;
            secret.assign((const char *)CFDataGetBytePtr(data), (size_t)CFDataGetLength(data));
            CFRelease(data);
            return true;
        }

        bool erase(const std::string &id)
        {
            CFStringRef service = cfString("GobDump");
            CFStringRef account = cfString(id);
            CFDictionaryRef query = cfQuery(service, account, nullptr, false);
            OSStatus status = SecItemDelete(query);
            CFRelease(query);
            CFRelease(account);
            CFRelease(service);
            return status == errSecSuccess || status == errSecItemNotFound;
        }

#elif defined(CREDS_HAVE_LIBSECRET)
        static const SecretSchema *schema()
        {
            static const SecretSchema s = {
                "org.gobdump.Credentials",
                SECRET_SCHEMA_NONE,
                {
                    {"id", SECRET_SCHEMA_ATTRIBUTE_STRING},
                    {nullptr, 0},
                },
            };
            return &s;
        }

        // Compiled in is not the same as running: without a Secret Service on the bus every
        // call fails, and the callers fall back to the plaintext config.
        bool isAvailable() { return true; }

        bool store(const std::string &id, const std::string &secret)
        {
            GError *err = nullptr;
            gboolean ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, "GobDump credential", secret.c_str(), nullptr, &err, "id", id.c_str(), nullptr);
            if (err != nullptr)
            {
                credsWarn("Could not store credential '%s' in the Secret Service: %s", id.c_str(), err->message);
                g_error_free(err);
                return false;
            }
            return ok;
        }

        bool load(const std::string &id, std::string &secret)
        {
            GError *err = nullptr;
            gchar *pw = secret_password_lookup_sync(schema(), nullptr, &err, "id", id.c_str(), nullptr);
            if (err != nullptr)
            {
                credsWarn("Could not read credential '%s' from the Secret Service: %s", id.c_str(), err->message);
                g_error_free(err);
                return false;
            }
            if (pw == nullptr)
                return false;
            secret = pw;
            secret_password_free(pw);
            return true;
        }

        bool erase(const std::string &id)
        {
            GError *err = nullptr;
            secret_password_clear_sync(schema(), nullptr, &err, "id", id.c_str(), nullptr);
            if (err != nullptr)
            {
                g_error_free(err);
                return false;
            }
            return true;
        }

#else
        // Android, where there is no libsecret: callers keep plaintext.
        bool isAvailable() { return false; }
        bool store(const std::string &, const std::string &) { return false; }
        bool load(const std::string &, std::string &) { return false; }
        bool erase(const std::string &) { return false; }
#endif

        std::string expand(const std::string &id, const std::string &stored, bool *migrated)
        {
            if (migrated != nullptr)
                *migrated = false;

            if (stored != marker())
            {
                // Legacy plaintext: move it now, the caller rewrites its copy on the next save.
                if (!stored.empty() && store(id, stored))
                {
                    if (migrated != nullptr)
                        *migrated = true;
                }
                return stored;
            }

            std::string secret;
            if (load(id, secret))
                return secret;

            credsWarn("Credential '%s' is not in the OS keyring, please enter it again", id.c_str());
            return "";
        }

        std::string collapse(const std::string &id, const std::string &secret)
        {
            if (secret.empty())
            {
                erase(id);
                return "";
            }
            if (store(id, secret))
                return marker();
            return secret;
        }
    } // namespace creds
} // namespace satdump
