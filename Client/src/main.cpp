#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include "LobbyListPopup.hpp"
#include "LobbyInsidePopup.hpp"
#include "LobbyState.hpp"
#include "RegisterPopup.hpp"
#include "ServerConfig.hpp"
#include <Geode/utils/web.hpp>

using namespace geode::prelude;

class $modify(MyMenuLayer, MenuLayer) {
    struct Fields {
        bool heartbeatInFlight = false;
    };

    bool init() {
        if (!MenuLayer::init()) return false;
        LobbyState::loadAccount();

        auto buttonSprite = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
        auto myButton = CCMenuItemSpriteExtra::create(buttonSprite, this, menu_selector(MyMenuLayer::onLobbyButton));
        auto menu = this->getChildByID("bottom-menu");
        if (menu) {
            menu->addChild(myButton);
            myButton->setID("lobby-button"_spr);
            menu->updateLayout();
        }

        // Один heartbeat на игрока раз в 2 секунды, пока он находится в лобби.
        this->schedule(schedule_selector(MyMenuLayer::checkTeleport), 2.0f);
        return true;
    }

    void onLobbyButton(cocos2d::CCObject*) {
        if (!LobbyState::isRegistered) {
            RegisterPopup::create()->show();
            return;
        }
        if (LobbyState::isInLobby) LobbyInsidePopup::create()->show();
        else LobbyListPopup::create()->show();
    }

    void checkTeleport(float) {
        if (!LobbyState::isInLobby || LobbyState::lobbyId.empty() || m_fields->heartbeatInFlight) return;
        m_fields->heartbeatInFlight = true;

        matjson::Value json;
        json["lobby_id"] = LobbyState::lobbyId;
        json["player_name"] = LobbyState::playerName;
        auto req = web::WebRequest();
        req.bodyJSON(json);
        Ref<MyMenuLayer> self = this;

        async::spawn(req.post(GlobedPlusNetwork::url("/ping")), [self](web::WebResponse res) {
            if (!self) return;
            self->m_fields->heartbeatInFlight = false;
            if (!res.ok()) return;

            auto parsed = res.json();
            if (!parsed) return;
            auto lobby = parsed.unwrap();
            if (lobby.isNull()) {
                LobbyState::reset();
                Loader::get()->queueInMainThread([] {
                    FLAlertLayer::create("Disconnected", "The lobby was closed or your session expired.", "OK")->show();
                });
                return;
            }

            LobbyState::adminName = lobby["admin_name"].asString().unwrapOr("");
            LobbyState::isAdmin = (LobbyState::playerName == LobbyState::adminName);
            uint32_t newAdminLevel = lobby["admin_level_id"].asInt().unwrapOr(0);
            bool inLevel = lobby["in_level"].asBool().unwrapOr(false);

            if (newAdminLevel != LobbyState::lastAdminLevel && newAdminLevel != 0) {
                LobbyState::lastAdminLevel = newAdminLevel;
                LobbyState::manuallyLeftLevel = false;
            }
            LobbyState::adminLevelId = newAdminLevel;

            if (LobbyState::isAdmin || LobbyState::isTeleporting || !inLevel || newAdminLevel == 0) return;
            if (PlayLayer::get() || LobbyState::manuallyLeftLevel) return;

            LobbyState::isTeleporting = true;
            Loader::get()->queueInMainThread([levelID = newAdminLevel] {
                auto level = LevelTools::getLevel(levelID, false);
                if (!level) {
                    LobbyState::isTeleporting = false;
                    FLAlertLayer::create("Teleport failed", "Could not load the admin's level.", "OK")->show();
                    return;
                }
                auto scene = CCScene::create();
                auto playLayer = PlayLayer::create(level, false, false);
                if (!scene || !playLayer) {
                    LobbyState::isTeleporting = false;
                    return;
                }
                scene->addChild(playLayer);
                CCDirector::sharedDirector()->replaceScene(CCTransitionFade::create(0.5f, scene));
                LobbyState::isTeleporting = false;
            });
        });
    }
};
