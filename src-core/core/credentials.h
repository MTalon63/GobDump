#pragma once

#include <string>

namespace satdump
{
    // OS credential store: Windows Credential Manager, macOS Keychain, libsecret.
    // Values the config file and the SQLite user table persist go through expand()/collapse(),
    // so the plaintext never reaches settings.json or the DB.
    namespace creds
    {
        // Written in place of a secret that lives in the keyring.
        const char *marker();

        // False when this build/host has no usable backend; callers then keep plaintext.
        bool isAvailable();

        bool store(const std::string &id, const std::string &secret);
        bool load(const std::string &id, std::string &secret);
        bool erase(const std::string &id);

        // Stored value -> usable secret. Sets *migrated when a plaintext value was moved into
        // the keyring, so the caller can rewrite its copy as marker().
        std::string expand(const std::string &id, const std::string &stored, bool *migrated = nullptr);

        // Secret -> value to persist: marker() if the keyring took it, else the plaintext.
        std::string collapse(const std::string &id, const std::string &secret);
    } // namespace creds
} // namespace satdump
