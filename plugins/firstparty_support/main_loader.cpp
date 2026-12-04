#include "core/plugin.h"
#include "i18n.h"
#include "init.h"
#include "logger.h"

#include "core/config.h"
#include "core/credentials.h"

#include "loader/archive_loader.h"

#include "explorer/explorer.h"
#include "imgui/imgui_stdlib.h"

namespace
{
    bool _loader_open = false;
    std::unique_ptr<satdump::ArchiveLoader> _loader = nullptr;

    // EUMETSAT tokens stay in the OS keyring; the user table only holds the marker.
    std::string getEumetsatCredential(const char *id)
    {
        bool migrated = false;
        std::string secret = satdump::creds::expand(id, satdump::db->get_user(id, ""), &migrated);
        if (migrated)
            satdump::db->set_user(id, satdump::creds::marker());
        return secret;
    }

    void setEumetsatCredential(const char *id, const std::string &secret) { satdump::db->set_user(id, satdump::creds::collapse(id, secret)); }
} // namespace

void provideExplorerFileLoader(const satdump::explorer::ExplorerRequestFileLoad &evt);

class FirstPartyLoaderSupport : public satdump::Plugin
{
public:
    std::string getID() { return "first_party_loader_support"; }

    void init()
    {
        satdump::eventBus->register_handler<satdump::config::RegisterPluginConfigHandlersEvent>(registerConfigHandler);
        satdump::eventBus->register_handler<satdump::explorer::RenderLoadMenuElementsEvent>(renderExplorerLoaderButton);
        satdump::eventBus->register_handler<satdump::explorer::ExplorerRequestFileLoad>(provideExplorerFileLoader);
    }

    static void registerConfigHandler(const satdump::config::RegisterPluginConfigHandlersEvent &evt)
    {
        evt.plugin_config_handlers.push_back({_("First-Party Support"), FirstPartyLoaderSupport::renderConfig, FirstPartyLoaderSupport::saveConfig});
    }

public:
    static void initLoader()
    {
        if (!_loader)
        {
            _loader = std::make_unique<satdump::ArchiveLoader>();

            std::string eumetsat_user_consumer_credential = getEumetsatCredential("firstparty_products/eumetsat_credentials_key");
            std::string eumetsat_user_consumer_secret = getEumetsatCredential("firstparty_products/eumetsat_credentials_secret");

            if (eumetsat_user_consumer_credential.size())
                _loader->eumetsat_user_consumer_credential = eumetsat_user_consumer_credential;
            if (eumetsat_user_consumer_secret.size())
                _loader->eumetsat_user_consumer_secret = eumetsat_user_consumer_secret;
        }
    }

    static void renderConfig()
    {
        initLoader();

        ImGui::Text(_("EUMETSAT User «Consumer Key»"));
        ImGui::SameLine();
        ImGui::InputText("##eumetsattokenloader_key", &_loader->eumetsat_user_consumer_credential);

        ImGui::Text(_("EUMETSAT User «Consumer Secret»"));
        ImGui::SameLine();
        ImGui::InputText("##eumetsattokenloader_secret", &_loader->eumetsat_user_consumer_secret, ImGuiInputTextFlags_Password);
    }

    static void saveConfig()
    {
        if (_loader == nullptr)
            return;

        setEumetsatCredential("firstparty_products/eumetsat_credentials_key", _loader->eumetsat_user_consumer_credential);
        setEumetsatCredential("firstparty_products/eumetsat_credentials_secret", _loader->eumetsat_user_consumer_secret);
    }

    static void renderExplorerLoaderButton(const satdump::explorer::RenderLoadMenuElementsEvent &evt)
    {
        if (ImGui::BeginMenu(_("File")))
        {
            if (ImGui::MenuItem(_("Load First-Party")))
                _loader_open = true;
            ImGui::EndMenu();
        }

        if (_loader_open)
        {
            initLoader();
            _loader->drawUI(&_loader_open);
        }
    }
};

PLUGIN_LOADER(FirstPartyLoaderSupport)
