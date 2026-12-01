#include "CreateLobbyPopup.hpp"
#include <string>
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
    log::info("[GP][UI][CREATE_LOBBY] opened player='{}' server='{}'", LobbyState::playerName, GlobedPlusNetwork::SERVER_BASE_URL);
    return true;
}

void CreateLobbyPopup::onCreate(cocos2d::CCObject*) {
    auto nameInput = static_cast<TextInput*>(this->m_mainLayer->getChildByID("lobby-name-input"_spr));
    auto maxPlayersInput = static_cast<TextInput*>(this->m_mainLayer->getChildByID("max-players-input"_spr));
    if (!nameInput || !maxPlayersInput) {
        log::error("[GP][CREATE][FAIL] TextInput control missing");
        return;
    }
    std::string lobbyName = nameInput->getString();
    std::string maxPlayersStr = maxPlayersInput->getString();
    if (lobbyName.empty() || maxPlayersStr.empty()) {
        FLAlertLayer::create("Error", "Please fill in all fields.", "OK")->show();
        log::warn("[GP][CREATE][VALIDATION] empty lobby name or max players");
        return;
    }
    int maxPlayers = 0;
    try { maxPlayers = std::stoi(maxPlayersStr); }
    catch (...) {
        FLAlertLayer::create("Error", "Max Players must be a number.", "OK")->show();
        log::error("[GP][CREATE][VALIDATION] invalid max_players='{}'", maxPlayersStr);
        return;
    }
    if (maxPlayers < 2 || maxPlayers > 64) {
        FLAlertLayer::create("Error", "Max Players must be between 2 and 64.", "OK")->show();
        log::error("[GP][CREATE][VALIDATION] max_players out of range: {}", maxPlayers);
        return;
    }
    matjson::Value json;
    json["name"] = lobbyName;
    json["max_players"] = maxPlayers;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<CreateLobbyPopup> self = this;
    auto endpoint = GlobedPlusNetwork::url("/lobbies");
    log::info("[GP][HTTP][SEND] POST {} player='{}' lobby_name='{}' max_players={}", endpoint, LobbyState::playerName, lobbyName, maxPlayers);
    async::spawn(req.post(endpoint), [self, lobbyName](web::WebResponse res) {
        if (!self) return;
        log::info("[GP][HTTP][RECV] POST /lobbies status={} ok={}", res.code(), res.ok());
        if (!res.ok()) {
            log::error("[GP][CREATE][FAIL] HTTP {}", res.code());
            FLAlertLayer::create("Server error", fmt::format("Could not create lobby. HTTP {}. Check Geode log.", res.code()).c_str(), "OK")->show();
            return;
        }
        auto parsed = res.json();
        if (!parsed) {
            log::error("[GP][CREATE][FAIL] server response is not valid JSON");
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
        log::info("[GP][CREATE][OK] lobby_id='{}' name='{}' admin='{}' players={}", LobbyState::lobbyId, LobbyState::lobbyName, LobbyState::adminName, LobbyState::currentPlayers.size());
        if (LobbyState::lobbyId.empty()) log::error("[GP][CREATE][CRITICAL] server returned empty lobby id");
        self->onClose(nullptr);
        LobbyInsidePopup::create()->show();
    });
}
