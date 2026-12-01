#include "LobbyListPopup.hpp"
#include <string>
#include "CreateLobbyPopup.hpp"
#include "LobbyInsidePopup.hpp"
#include "LobbyState.hpp"
#include "ServerConfig.hpp"
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/utils/web.hpp>
#include <algorithm>

using namespace geode::prelude;

LobbyListPopup* LobbyListPopup::create() {
    auto ret = new LobbyListPopup();
    if (ret && ret->init()) { ret->autorelease(); return ret; }
    delete ret;
    return nullptr;
}

bool LobbyListPopup::init() {
    if (!Popup::init(320.f, 240.f)) return false;
    this->setTitle("Lobby List");
    auto scrollLayer = ScrollLayer::create({280.f, 140.f});
    scrollLayer->setPosition({20.f, 70.f});
    scrollLayer->setID("lobby-scroll"_spr);
    this->m_mainLayer->addChild(scrollLayer);
    auto createBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Create Lobby", "bigFont.fnt", "GJ_button_02.png", 0.7f),
        this, menu_selector(LobbyListPopup::onCreateLobby)
    );
    auto logoutBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Logout", "bigFont.fnt", "GJ_button_06.png", 0.6f),
        this, menu_selector(LobbyListPopup::onLogout)
    );
    auto bottomMenu = CCMenu::create();
    bottomMenu->addChild(createBtn);
    bottomMenu->addChild(logoutBtn);
    bottomMenu->setPosition({160.f, 35.f});
    bottomMenu->alignItemsHorizontallyWithPadding(15.f);
    this->m_mainLayer->addChild(bottomMenu);
    log::info("[GP][LOBBY_LIST][OPEN] player='{}' server='{}'", LobbyState::playerName, GlobedPlusNetwork::SERVER_BASE_URL);
    this->fetchLobbies();
    return true;
}

void LobbyListPopup::fetchLobbies() {
    auto scrollLayer = static_cast<ScrollLayer*>(this->m_mainLayer->getChildByID("lobby-scroll"_spr));
    if (!scrollLayer) {
        log::error("[GP][LOBBY_LIST][FAIL] scroll layer missing");
        return;
    }
    auto req = web::WebRequest();
    Ref<ScrollLayer> safeScroll = scrollLayer;
    Ref<LobbyListPopup> self = this;
    auto endpoint = GlobedPlusNetwork::url("/lobbies");
    log::info("[GP][HTTP][SEND] GET {} player='{}'", endpoint, LobbyState::playerName);
    async::spawn(req.get(endpoint), [safeScroll, self](web::WebResponse res) {
        if (!safeScroll || !self) return;
        log::info("[GP][HTTP][RECV] GET /lobbies status={} ok={}", res.code(), res.ok());
        if (!res.ok()) {
            log::error("[GP][LOBBY_LIST][FAIL] GET /lobbies HTTP {}", res.code());
            return;
        }
        auto jsonRes = res.json();
        if (!jsonRes) {
            log::error("[GP][LOBBY_LIST][PARSE_FAIL] invalid JSON from /lobbies");
            return;
        }
        auto lobbiesArray = jsonRes.unwrap().asArray();
        if (!lobbiesArray) {
            log::error("[GP][LOBBY_LIST][PARSE_FAIL] /lobbies JSON is not an array");
            return;
        }
        auto lobbies = lobbiesArray.unwrap();
        log::info("[GP][LOBBY_LIST][OK] received {} lobby/lobbies", lobbies.size());
        auto content = safeScroll->m_contentLayer;
        content->removeAllChildren();
        float itemHeight = 40.f;
        float currentY = 0.f;
        for (const auto& lobby : lobbies) {
            std::string lobbyId = lobby["id"].asString().unwrapOr("");
            std::string lobbyName = lobby["name"].asString().unwrapOr("Unknown");
            std::string adminName = lobby["admin_name"].asString().unwrapOr("");
            int playerCount = 0;
            std::string roster;
            if (auto players = lobby["players"].asArray()) {
                playerCount = static_cast<int>(players.unwrap().size());
                for (const auto& player : players.unwrap()) {
                    if (!roster.empty()) roster += ", ";
                    roster += player.asString().unwrapOr("?");
                }
            }
            int maxPlayers = lobby["max_players"].asInt().unwrapOr(0);
            log::info("[GP][LOBBY_LIST][ITEM] name='{}' id='{}' members={}/{} admin='{}' roster=[{}] in_level={} level_id={}",
                lobbyName, lobbyId, playerCount, maxPlayers, adminName, roster,
                lobby["in_level"].asBool().unwrapOr(false), lobby["admin_level_id"].asInt().unwrapOr(0));

            auto bg = CCScale9Sprite::create("GJ_square01.png");
            bg->setContentSize({260.f, itemHeight - 5.f});
            bg->setPosition({140.f, currentY + itemHeight / 2.f});
            auto nameLabel = CCLabelBMFont::create(lobbyName.c_str(), "bigFont.fnt");
            nameLabel->setScale(0.5f);
            nameLabel->setAnchorPoint({0.f, 0.5f});
            nameLabel->setPosition({10.f, bg->getContentSize().height / 2.f});
            bg->addChild(nameLabel);
            auto countLabel = CCLabelBMFont::create(fmt::format("{}/{}", playerCount, maxPlayers).c_str(), "goldFont.fnt");
            countLabel->setScale(0.5f);
            countLabel->setAnchorPoint({1.f, 0.5f});
            countLabel->setPosition({bg->getContentSize().width - 110.f, bg->getContentSize().height / 2.f});
            bg->addChild(countLabel);
            auto joinBtn = CCMenuItemSpriteExtra::create(
                ButtonSprite::create("Join", "bigFont.fnt", "GJ_button_01.png", 0.6f),
                self.operator->(), menu_selector(LobbyListPopup::onJoin)
            );
            joinBtn->setPosition({bg->getContentSize().width - 45.f, bg->getContentSize().height / 2.f});
            joinBtn->setUserObject(cocos2d::CCString::create(lobbyId));
            auto menu = CCMenu::create();
            menu->addChild(joinBtn);
            menu->setPosition({0.f, 0.f});
            bg->addChild(menu);
            content->addChild(bg);
            currentY += itemHeight;
        }
        content->setContentSize({280.f, std::max(currentY, 140.f)});
        content->setPositionY(content->getContentSize().height - safeScroll->getContentSize().height);
    });
}

void LobbyListPopup::onJoin(cocos2d::CCObject* sender) {
    auto button = static_cast<CCMenuItemSpriteExtra*>(sender);
    auto idObject = static_cast<cocos2d::CCString*>(button->getUserObject());
    if (!idObject) {
        log::error("[GP][JOIN][FAIL] selected join button has no lobby ID");
        return;
    }
    std::string lobbyId = idObject->getCString();
    matjson::Value json;
    json["lobby_id"] = lobbyId;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<LobbyListPopup> self = this;
    auto endpoint = GlobedPlusNetwork::url("/join");
    log::info("[GP][HTTP][SEND] POST {} player='{}' lobby='{}'", endpoint, LobbyState::playerName, lobbyId);
    async::spawn(req.post(endpoint), [self, lobbyId](web::WebResponse res) {
        if (!self) return;
        log::info("[GP][HTTP][RECV] POST /join status={} ok={} player='{}' lobby='{}'", res.code(), res.ok(), LobbyState::playerName, lobbyId);
        if (!res.ok()) {
            log::error("[GP][JOIN][FAIL] HTTP {} player='{}' lobby='{}'", res.code(), LobbyState::playerName, lobbyId);
            FLAlertLayer::create("Join failed", "Lobby is full, unavailable, or your username is invalid.", "OK")->show();
            return;
        }
        auto parsed = res.json();
        if (!parsed) {
            log::error("[GP][JOIN][PARSE_FAIL] /join returned invalid JSON");
            FLAlertLayer::create("Server error", "The server returned invalid JSON.", "OK")->show();
            return;
        }
        auto lobby = parsed.unwrap();
        LobbyState::isInLobby = true;
        LobbyState::lobbyId = lobbyId;
        LobbyState::lobbyName = lobby["name"].asString().unwrapOr("Lobby");
        LobbyState::adminName = lobby["admin_name"].asString().unwrapOr("");
        LobbyState::isAdmin = (LobbyState::playerName == LobbyState::adminName);
        LobbyState::lastAdminLevel = lobby["admin_level_id"].asInt().unwrapOr(0);
        LobbyState::currentPlayers.clear();
        std::string roster;
        if (auto players = lobby["players"].asArray()) {
            for (const auto& player : players.unwrap()) {
                auto name = player.asString().unwrapOr("Unknown");
                LobbyState::currentPlayers.push_back(name);
                if (!roster.empty()) roster += ", ";
                roster += name;
            }
        }
        log::info("[GP][JOIN][OK] lobby='{}' id='{}' admin='{}' is_admin={} members=[{}]", LobbyState::lobbyName, LobbyState::lobbyId, LobbyState::adminName, LobbyState::isAdmin, roster);
        if (LobbyState::currentPlayers.size() < 2) log::warn("[GP][JOIN][WARN] lobby currently reports only one member; check second client's username and join request");
        self->onClose(nullptr);
        LobbyInsidePopup::create()->show();
    });
}

void LobbyListPopup::onCreateLobby(cocos2d::CCObject*) {
    CreateLobbyPopup::create()->show();
}

void LobbyListPopup::onLogout(cocos2d::CCObject*) {
    matjson::Value json;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    auto endpoint = GlobedPlusNetwork::url("/unregister");
    log::info("[GP][HTTP][SEND] POST {} player='{}'", endpoint, LobbyState::playerName);
    async::spawn(req.post(endpoint), [](web::WebResponse res) {
        log::info("[GP][HTTP][RECV] POST /unregister status={} ok={}", res.code(), res.ok());
    });
    log::info("[GP][LOGOUT] local username='{}'", LobbyState::playerName);
    LobbyState::logout();
    this->onClose(nullptr);
    FLAlertLayer::create("Logged Out", "You have been logged out. Press the mod button to register again.", "OK")->show();
}
