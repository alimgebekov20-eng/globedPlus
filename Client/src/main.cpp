#include <Geode/Geode.hpp>
#include <string>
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
        unsigned int heartbeatCount = 0;
    };

    bool init() {
        if (!MenuLayer::init()) return false;
        LobbyState::loadAccount();
        log::info("[GP][BOOT] diagnostic client loaded");
        if (std::string(GlobedPlusNetwork::SERVER_BASE_URL).find("YOUR-SERVICE") != std::string::npos) {
            log::error("[GP][BOOT][CONFIG_ERROR] ServerConfig.hpp still contains YOUR-SERVICE.onrender.com");
        }
        log::info("[GP][BOOT] server='{}' registered={} player='{}' in_lobby={} lobby_id='{}'",
            GlobedPlusNetwork::SERVER_BASE_URL, LobbyState::isRegistered, LobbyState::playerName,
            LobbyState::isInLobby, LobbyState::lobbyId);
        checkServerInfo();

        auto buttonSprite = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
        auto myButton = CCMenuItemSpriteExtra::create(buttonSprite, this, menu_selector(MyMenuLayer::onLobbyButton));
        auto menu = this->getChildByID("bottom-menu");
        if (menu) {
            menu->addChild(myButton);
            myButton->setID("lobby-button"_spr);
            menu->updateLayout();
            log::info("[GP][UI] main-menu button added");
        } else {
            log::error("[GP][UI][FAIL] bottom-menu not found");
        }
        this->schedule(schedule_selector(MyMenuLayer::checkTeleport), 2.0f);
        return true;
    }

    void checkServerInfo() {
        auto endpoint = GlobedPlusNetwork::url("/health");
        log::info("[GP][HTTP][SEND] GET {} (build check)", endpoint);
        auto req = web::WebRequest();
        async::spawn(req.get(endpoint), [](web::WebResponse res) {
            log::info("[GP][HTTP][RECV] GET /health status={} ok={}", res.code(), res.ok());
            if (!res.ok()) {
                log::error("[GP][HEALTH][FAIL] HTTP {}", res.code());
                return;
            }
            auto parsed = res.json();
            if (!parsed) {
                log::error("[GP][HEALTH][FAIL] /health is not JSON; server is likely not the new diagnostic build");
                return;
            }
            auto health = parsed.unwrap();
            auto build = health["build"].asString().unwrapOr("missing-build-id");
            log::info("[GP][HEALTH][OK] status='{}' build='{}'", health["status"].asString().unwrapOr("?"), build);
            if (build != "globedplus-diag-2026-12-01-a") {
                log::warn("[GP][HEALTH][VERSION_MISMATCH] deploy the Server folder from this diagnostic ZIP");
            }
        });
    }

    void onLobbyButton(cocos2d::CCObject*) {
        log::info("[GP][UI][BUTTON] pressed registered={} player='{}' in_lobby={} lobby_id='{}'",
            LobbyState::isRegistered, LobbyState::playerName, LobbyState::isInLobby, LobbyState::lobbyId);
        if (!LobbyState::isRegistered) {
            RegisterPopup::create()->show();
            return;
        }
        if (LobbyState::isInLobby) LobbyInsidePopup::create()->show();
        else LobbyListPopup::create()->show();
    }

    void checkTeleport(float) {
        if (!LobbyState::isInLobby || LobbyState::lobbyId.empty()) return;
        if (m_fields->heartbeatInFlight) {
            log::warn("[GP][PING][SKIP] previous heartbeat is still in flight");
            return;
        }
        m_fields->heartbeatInFlight = true;
        ++m_fields->heartbeatCount;
        matjson::Value json;
        json["lobby_id"] = LobbyState::lobbyId;
        json["player_name"] = LobbyState::playerName;
        auto req = web::WebRequest();
        req.bodyJSON(json);
        Ref<MyMenuLayer> self = this;
        auto endpoint = GlobedPlusNetwork::url("/ping");
        if (m_fields->heartbeatCount == 1 || m_fields->heartbeatCount % 3 == 0) {
            log::info("[GP][HTTP][SEND] POST {} heartbeat={} player='{}' lobby='{}' is_admin={}",
                endpoint, m_fields->heartbeatCount, LobbyState::playerName, LobbyState::lobbyId, LobbyState::isAdmin);
        }
        async::spawn(req.post(endpoint), [self](web::WebResponse res) {
            if (!self) return;
            self->m_fields->heartbeatInFlight = false;
            if (!res.ok()) {
                log::error("[GP][HTTP][RECV] POST /ping failed HTTP {}", res.code());
                return;
            }
            auto jsonRes = res.json();
            if (!jsonRes) {
                log::error("[GP][PING][PARSE_FAIL] response is not valid JSON");
                return;
            }
            auto lobby = jsonRes.unwrap();
            if (lobby.isNull()) {
                log::error("[GP][PING][LOST] server returned null lobby; player='{}' lobby='{}'",
                    LobbyState::playerName, LobbyState::lobbyId);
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
            if (self->m_fields->heartbeatCount == 1 || self->m_fields->heartbeatCount % 3 == 0) {
                std::string roster;
                if (auto players = lobby["players"].asArray()) {
                    for (const auto& player : players.unwrap()) {
                        if (!roster.empty()) roster += ", ";
                        roster += player.asString().unwrapOr("?");
                    }
                }
                log::info("[GP][PING][OK] status={} roster=[{}] admin='{}' in_level={} level_id={}",
                    res.code(), roster, LobbyState::adminName, inLevel, newAdminLevel);
            }
            if (newAdminLevel != LobbyState::lastAdminLevel && newAdminLevel != 0) {
                log::info("[GP][TELEPORT] admin level changed {} -> {}", LobbyState::lastAdminLevel, newAdminLevel);
                LobbyState::lastAdminLevel = newAdminLevel;
                LobbyState::manuallyLeftLevel = false;
            }
            LobbyState::adminLevelId = newAdminLevel;
            if (LobbyState::isAdmin || LobbyState::isTeleporting || !inLevel || newAdminLevel == 0) return;
            if (PlayLayer::get() || LobbyState::manuallyLeftLevel) return;

            log::info("[GP][TELEPORT][START] player='{}' admin_level_id={} lobby='{}'", LobbyState::playerName, newAdminLevel, LobbyState::lobbyId);
            LobbyState::isTeleporting = true;
            Loader::get()->queueInMainThread([levelID = newAdminLevel] {
                auto level = LevelTools::getLevel(levelID, false);
                if (!level) {
                    log::error("[GP][TELEPORT][FAIL] LevelTools::getLevel({}) returned null", levelID);
                    LobbyState::isTeleporting = false;
                    FLAlertLayer::create("Teleport failed", "Could not load the admin's level.", "OK")->show();
                    return;
                }
                auto scene = CCScene::create();
                auto playLayer = PlayLayer::create(level, false, false);
                if (!scene || !playLayer) {
                    log::error("[GP][TELEPORT][FAIL] scene or PlayLayer::create returned null for level {}", levelID);
                    LobbyState::isTeleporting = false;
                    return;
                }
                log::info("[GP][TELEPORT][SCENE] replacing scene with level {}", levelID);
                scene->addChild(playLayer);
                CCDirector::sharedDirector()->replaceScene(CCTransitionFade::create(0.5f, scene));
                LobbyState::isTeleporting = false;
            });
        });
    }
};
