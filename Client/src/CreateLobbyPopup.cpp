#include "CreateLobbyPopup.hpp"
#include "LobbyState.hpp"
#include "LobbyInsidePopup.hpp"
#include "ServerConfig.hpp"
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/web.hpp>

using namespace geode::prelude;

CreateLobbyPopup* CreateLobbyPopup::create() {
    auto ret = new CreateLobbyPopup();
    if (ret && ret->init()) { ret->autorelease(); return ret; }
    delete ret;
    return nullptr;
}

bool CreateLobbyPopup::init() {
    if (!Popup::init(260.f, 180.f)) return false;
    this->setTitle("Create Lobby");

    auto nameInput = TextInput::create(200.f, "Lobby Name");
    nameInput->setPosition({130.f, 120.f});
    nameInput->setID("lobby-name-input"_spr);
    this->m_mainLayer->addChild(nameInput);

    auto maxPlayersInput = TextInput::create(200.f, "Max Players (2-64)");
    maxPlayersInput->setPosition({130.f, 80.f});
    maxPlayersInput->setCommonFilter(CommonFilter::Uint);
    maxPlayersInput->setID("max-players-input"_spr);
    this->m_mainLayer->addChild(maxPlayersInput);

    auto createBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Create", "bigFont.fnt", "GJ_button_01.png", 0.8f),
        this, menu_selector(CreateLobbyPopup::onCreate)
    );
    auto menu = CCMenu::create();
    menu->addChild(createBtn);
    menu->setPosition({130.f, 35.f});
    this->m_mainLayer->addChild(menu);
    return true;
}

void CreateLobbyPopup::onCreate(cocos2d::CCObject*) {
    auto nameInput = static_cast<TextInput*>(this->m_mainLayer->getChildByID("lobby-name-input"_spr));
    auto maxPlayersInput = static_cast<TextInput*>(this->m_mainLayer->getChildByID("max-players-input"_spr));
    if (!nameInput || !maxPlayersInput) return;

    std::string lobbyName = nameInput->getString();
    std::string maxPlayersStr = maxPlayersInput->getString();
    if (lobbyName.empty() || maxPlayersStr.empty()) {
        FLAlertLayer::create("Error", "Please fill in all fields.", "OK")->show();
        return;
    }

    int maxPlayers = 0;
    try { maxPlayers = std::stoi(maxPlayersStr); }
    catch (...) {
        FLAlertLayer::create("Error", "Max Players must be a number.", "OK")->show();
        return;
    }
    if (maxPlayers < 2 || maxPlayers > 64) {
        FLAlertLayer::create("Error", "Max Players must be between 2 and 64.", "OK")->show();
        return;
    }

    matjson::Value json;
    json["name"] = lobbyName;
    json["max_players"] = maxPlayers;
    json["player_name"] = LobbyState::playerName;

    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<CreateLobbyPopup> self = this;

    async::spawn(req.post(GlobedPlusNetwork::url("/lobbies")), [self, lobbyName](web::WebResponse res) {
        if (!self) return;
        if (!res.ok()) {
            FLAlertLayer::create("Server error", fmt::format("Could not create lobby. HTTP {}", res.code()).c_str(), "OK")->show();
            return;
        }
        auto parsed = res.json();
        if (!parsed) {
            FLAlertLayer::create("Server error", "The server returned invalid JSON.", "OK")->show();
            return;
        }
        auto lobby = parsed.unwrap();
        LobbyState::isInLobby = true;
        LobbyState::isAdmin = true;
        LobbyState::lobbyId = lobby["id"].asString().unwrapOr("");
        LobbyState::lobbyName = lobby["name"].asString().unwrapOr(lobbyName);
        LobbyState::adminName = lobby["admin_name"].asString().unwrapOr(LobbyState::playerName);
        LobbyState::currentPlayers = {LobbyState::playerName};
        LobbyState::lastAdminLevel = 0;
        LobbyState::manuallyLeftLevel = false;
        self->onClose(nullptr);
        LobbyInsidePopup::create()->show();
    });
}
