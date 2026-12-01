#include "LobbyListPopup.hpp"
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

    this->fetchLobbies();
    return true;
}

void LobbyListPopup::fetchLobbies() {
    auto scrollLayer = static_cast<ScrollLayer*>(this->m_mainLayer->getChildByID("lobby-scroll"_spr));
    if (!scrollLayer) return;

    auto req = web::WebRequest();
    Ref<ScrollLayer> safeScroll = scrollLayer;
    Ref<LobbyListPopup> self = this;
    async::spawn(req.get(GlobedPlusNetwork::url("/lobbies")), [safeScroll, self](web::WebResponse res) {
        if (!safeScroll || !self || !res.ok()) return;
        auto jsonRes = res.json();
        if (!jsonRes) return;
        auto lobbiesArray = jsonRes.unwrap().asArray();
        if (!lobbiesArray) return;

        auto content = safeScroll->m_contentLayer;
        content->removeAllChildren();
        float itemHeight = 40.f;
        float currentY = 0.f;

        for (const auto& lobby : lobbiesArray.unwrap()) {
            auto bg = CCScale9Sprite::create("GJ_square01.png");
            bg->setContentSize({260.f, itemHeight - 5.f});
            bg->setPosition({140.f, currentY + itemHeight / 2.f});

            std::string lobbyName = lobby["name"].asString().unwrapOr("Unknown");
            auto nameLabel = CCLabelBMFont::create(lobbyName.c_str(), "bigFont.fnt");
            nameLabel->setScale(0.5f);
            nameLabel->setAnchorPoint({0.f, 0.5f});
            nameLabel->setPosition({10.f, bg->getContentSize().height / 2.f});
            bg->addChild(nameLabel);

            int playerCount = 0;
            if (auto players = lobby["players"].asArray()) playerCount = static_cast<int>(players.unwrap().size());
            int maxPlayers = lobby["max_players"].asInt().unwrapOr(0);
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
            auto lobbyId = lobby["id"].asString().unwrapOr("");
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
    if (!idObject) return;

    std::string lobbyId = idObject->getCString();
    matjson::Value json;
    json["lobby_id"] = lobbyId;
    json["player_name"] = LobbyState::playerName;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<LobbyListPopup> self = this;

    async::spawn(req.post(GlobedPlusNetwork::url("/join")), [self, lobbyId](web::WebResponse res) {
        if (!self) return;
        if (!res.ok()) {
            FLAlertLayer::create("Join failed", "Lobby is full, unavailable, or your username is invalid.", "OK")->show();
            return;
        }
        auto parsed = res.json();
        if (!parsed) {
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
        if (auto players = lobby["players"].asArray()) {
            for (const auto& player : players.unwrap()) {
                LobbyState::currentPlayers.push_back(player.asString().unwrapOr("Unknown"));
            }
        }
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
    async::spawn(req.post(GlobedPlusNetwork::url("/unregister")), [](web::WebResponse) {});
    LobbyState::logout();
    this->onClose(nullptr);
    FLAlertLayer::create("Logged Out", "You have been logged out. Press the mod button to register again.", "OK")->show();
}
