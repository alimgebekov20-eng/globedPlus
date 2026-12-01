#include "LobbyInsidePopup.hpp"
#include <string>
#include "LobbyState.hpp"
#include "ServerConfig.hpp"
#include <Geode/utils/web.hpp>
#include <algorithm>

using namespace geode::prelude;

LobbyInsidePopup* LobbyInsidePopup::create() {
    auto ret = new LobbyInsidePopup();
    if (ret && ret->init()) { ret->autorelease(); return ret; }
    delete ret;
    return nullptr;
}

bool LobbyInsidePopup::init() {
    if (!Popup::init(320.f, 240.f)) return false;
    this->setTitle(LobbyState::lobbyName.c_str());
    m_playerScroll = ScrollLayer::create({240.f, 140.f});
    m_playerScroll->setPosition({40.f, 60.f});
    this->m_mainLayer->addChild(m_playerScroll);
    auto leaveBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Leave Lobby", "bigFont.fnt", "GJ_button_06.png", 0.6f),
        this, menu_selector(LobbyInsidePopup::onLeave)
    );
    auto menu = CCMenu::create();
    menu->addChild(leaveBtn);
    menu->setPosition({160.f, 30.f});
    this->m_mainLayer->addChild(menu);
    log::info("[GP][LOBBY_UI][OPEN] player='{}' lobby='{}' id='{}' admin='{}' is_admin={}", LobbyState::playerName, LobbyState::lobbyName, LobbyState::lobbyId, LobbyState::adminName, LobbyState::isAdmin);
    this->refreshFromServer(0.f);
    this->schedule(schedule_selector(LobbyInsidePopup::refreshFromServer), 2.0f);
    return true;
}

void LobbyInsidePopup::refreshFromServer(float) {
    if (!LobbyState::isInLobby || LobbyState::lobbyId.empty()) {
        log::warn("[GP][LOBBY_UI][PING_SKIP] isInLobby={} lobby_id='{}'", LobbyState::isInLobby, LobbyState::lobbyId);
        return;
    }
    matjson::Value json;
    json["lobby_id"] = LobbyState::lobbyId;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<LobbyInsidePopup> self = this;
    auto endpoint = GlobedPlusNetwork::url("/ping");
    if ((m_refreshCounter % 3) == 0) {
        log::info("[GP][HTTP][SEND] POST {} player='{}' lobby='{}'", endpoint, LobbyState::playerName, LobbyState::lobbyId);
    }
    async::spawn(req.post(endpoint), [self](web::WebResponse res) {
        if (!self) return;
        if (!res.ok()) {
            log::error("[GP][HTTP][RECV] POST /ping failed HTTP {}", res.code());
            return;
        }
        auto parsed = res.json();
        if (!parsed) {
            log::error("[GP][PING][PARSE_FAIL] response was not valid JSON");
            return;
        }
        auto lobby = parsed.unwrap();
        if (lobby.isNull()) {
            log::error("[GP][PING][LOST] server returned null lobby for player='{}' id='{}'", LobbyState::playerName, LobbyState::lobbyId);
            LobbyState::reset();
            Loader::get()->queueInMainThread([] {
                FLAlertLayer::create("Disconnected", "This lobby no longer exists or your session expired.", "OK")->show();
            });
            return;
        }
        LobbyState::adminName = lobby["admin_name"].asString().unwrapOr("");
        LobbyState::isAdmin = (LobbyState::playerName == LobbyState::adminName);
        LobbyState::currentPlayers.clear();
        if (auto players = lobby["players"].asArray()) {
            for (const auto& player : players.unwrap()) {
                LobbyState::currentPlayers.push_back(player.asString().unwrapOr("Unknown"));
            }
        }
        ++self->m_refreshCounter;
        if ((self->m_refreshCounter % 3) == 1) {
            std::string roster;
            for (const auto& name : LobbyState::currentPlayers) {
                if (!roster.empty()) roster += ", ";
                roster += name;
            }
            log::info("[GP][PING][OK] status={} lobby='{}' admin='{}' is_admin={} in_level={} level_id={} members=[{}]",
                res.code(), LobbyState::lobbyId, LobbyState::adminName, LobbyState::isAdmin,
                lobby["in_level"].asBool().unwrapOr(false), lobby["admin_level_id"].asInt().unwrapOr(0), roster);
        }
        self->updatePlayerList(0.f);
    });
}

void LobbyInsidePopup::updatePlayerList(float) {
    if (!m_playerScroll || !m_playerScroll->m_contentLayer) {
        log::error("[GP][LOBBY_UI][DRAW_FAIL] player scroll layer is null");
        return;
    }
    auto content = m_playerScroll->m_contentLayer;
    content->removeAllChildren();
    float y = 0.f;
    for (const auto& playerName : LobbyState::currentPlayers) {
        std::string displayName = playerName;
        if (playerName == LobbyState::adminName) displayName += " (adm)";
        if (playerName == LobbyState::playerName) displayName += " (You)";
        auto label = CCLabelBMFont::create(displayName.c_str(), "bigFont.fnt");
        label->setScale(0.6f);
        label->setAnchorPoint({0.5f, 0.5f});
        label->setPosition({120.f, std::max(140.f, static_cast<float>(LobbyState::currentPlayers.size()) * 25.f) - 20.f - y});
        content->addChild(label);
        y += 25.f;
    }
    content->setContentSize({240.f, std::max(y, 140.f)});
}

void LobbyInsidePopup::onLeave(cocos2d::CCObject*) {
    matjson::Value json;
    json["lobby_id"] = LobbyState::lobbyId;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<LobbyInsidePopup> self = this;
    auto endpoint = GlobedPlusNetwork::url("/leave");
    log::info("[GP][HTTP][SEND] POST {} player='{}' lobby='{}'", endpoint, LobbyState::playerName, LobbyState::lobbyId);
    async::spawn(req.post(endpoint), [self](web::WebResponse res) {
        if (!self) return;
        log::info("[GP][HTTP][RECV] POST /leave status={} ok={}", res.code(), res.ok());
        if (!res.ok()) {
            FLAlertLayer::create("Network error", "Could not leave the lobby. Check your connection and try again.", "OK")->show();
            return;
        }
        log::info("[GP][LOBBY][LEFT] player='{}'", LobbyState::playerName);
        LobbyState::reset();
        self->onClose(nullptr);
    });
}
