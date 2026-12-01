#include <Geode/Geode.hpp>
#include <string>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/web.hpp>
#include "LobbyState.hpp"
#include "ServerConfig.hpp"
#include <map>

using namespace geode::prelude;

class $modify(MyPlayLayer, PlayLayer) {
    struct Fields {
        std::map<std::string, CCNode*> remotePlayers;
        std::map<std::string, CCPoint> targetPositions;
        std::map<std::string, bool> targetPaused;
        bool syncInFlight = false;
        bool missingPlayerLogged = false;
        bool layerLogged = false;
        unsigned int syncSendCount = 0;
        unsigned int syncResponseCount = 0;
        unsigned int syncErrorCount = 0;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (LobbyState::isInLobby && !LobbyState::isAdmin && !LobbyState::isTeleporting) {
            log::warn("[GP][LEVEL][BLOCKED] player='{}' non-admin tried to start a level", LobbyState::playerName);
            FLAlertLayer::create("Blocked", "Only the lobby admin can start a level.", "OK")->show();
            return false;
        }
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) {
            log::error("[GP][LEVEL][INIT_FAIL] PlayLayer::init returned false");
            return false;
        }

        if (LobbyState::isInLobby) {
            const auto levelID = (level && level->m_levelID > 0) ? level->m_levelID : 0;
            log::info("[GP][LEVEL][INIT_OK] player='{}' admin='{}' is_admin={} lobby='{}' id='{}' level_id={} player1={} objectLayer={}",
                LobbyState::playerName, LobbyState::adminName, LobbyState::isAdmin,
                LobbyState::lobbyName, LobbyState::lobbyId, levelID,
                static_cast<void*>(m_player1), static_cast<void*>(m_objectLayer));
            this->schedule(schedule_selector(MyPlayLayer::syncNetwork), 0.25f);
            log::info("[GP][SYNC][SCHEDULED] interval=0.25 sec endpoint='{}'", GlobedPlusNetwork::url("/sync"));

            if (LobbyState::isAdmin) {
                matjson::Value json;
                json["lobby_id"] = LobbyState::lobbyId;
                json["player_name"] = LobbyState::playerName;
                json["in_level"] = true;
                json["level_id"] = levelID;
                auto req = web::WebRequest();
                req.bodyJSON(json);
                auto endpoint = GlobedPlusNetwork::url("/update_state");
                log::info("[GP][HTTP][SEND] POST {} player='{}' lobby='{}' in_level=true level_id={}", endpoint, LobbyState::playerName, LobbyState::lobbyId, levelID);
                async::spawn(req.post(endpoint), [](web::WebResponse res) {
                    log::info("[GP][HTTP][RECV] POST /update_state status={} ok={}", res.code(), res.ok());
                    if (!res.ok()) log::error("[GP][STATE][FAIL] admin level state was not accepted; HTTP {}", res.code());
                });
            }
        } else {
            log::info("[GP][LEVEL][INIT] solo level; online sync is disabled");
        }
        return true;
    }

    void syncNetwork(float) {
        if (!LobbyState::isInLobby || LobbyState::lobbyId.empty()) return;
        if (!m_player1) {
            if (!m_fields->missingPlayerLogged) {
                log::error("[GP][SYNC][NO_PLAYER1] PlayLayer has no m_player1; cannot send player coordinates");
                m_fields->missingPlayerLogged = true;
            }
            return;
        }
        if (m_fields->syncInFlight) return;
        m_fields->syncInFlight = true;
        ++m_fields->syncSendCount;

        CCPoint worldPos = m_player1->getPosition();
        if (auto parent = m_player1->getParent()) {
            worldPos = parent->convertToWorldSpace(m_player1->getPosition());
        }
        matjson::Value json;
        json["lobby_id"] = LobbyState::lobbyId;
        json["player_name"] = LobbyState::playerName;
        json["x"] = worldPos.x;
        json["y"] = worldPos.y;
        json["paused"] = this->m_isPaused;

        auto req = web::WebRequest();
        req.bodyJSON(json);
        Ref<MyPlayLayer> self = this;
        auto endpoint = GlobedPlusNetwork::url("/sync");
        if (m_fields->syncSendCount == 1 || m_fields->syncSendCount % 4 == 0) {
            log::info("[GP][SYNC][SEND] #{} player='{}' lobby='{}' world=({:.2f},{:.2f}) paused={} in_flight=true",
                m_fields->syncSendCount, LobbyState::playerName, LobbyState::lobbyId,
                worldPos.x, worldPos.y, this->m_isPaused);
        }

        async::spawn(req.post(endpoint), [self](web::WebResponse res) {
            if (!self) return;
            if (!res.ok()) {
                ++self->m_fields->syncErrorCount;
                log::error("[GP][SYNC][HTTP_FAIL] status={} error_count={} player='{}' lobby='{}'",
                    res.code(), self->m_fields->syncErrorCount, LobbyState::playerName, LobbyState::lobbyId);
                Loader::get()->queueInMainThread([self] {
                    if (self) self->m_fields->syncInFlight = false;
                });
                return;
            }
            auto jsonRes = res.json();
            if (!jsonRes) {
                ++self->m_fields->syncErrorCount;
                log::error("[GP][SYNC][JSON_FAIL] /sync returned invalid JSON; error_count={}", self->m_fields->syncErrorCount);
                Loader::get()->queueInMainThread([self] {
                    if (self) self->m_fields->syncInFlight = false;
                });
                return;
            }
            auto playersArray = jsonRes.unwrap().asArray();
            if (!playersArray) {
                ++self->m_fields->syncErrorCount;
                log::error("[GP][SYNC][FORMAT_FAIL] /sync response is not a JSON array");
                Loader::get()->queueInMainThread([self] {
                    if (self) self->m_fields->syncInFlight = false;
                });
                return;
            }
            auto players = playersArray.unwrap();
            Loader::get()->queueInMainThread([self, players] {
                if (!self) return;
                self->m_fields->syncInFlight = false;
                if (!LobbyState::isInLobby) return;
                ++self->m_fields->syncResponseCount;
                if (self->m_fields->syncResponseCount == 1 || self->m_fields->syncResponseCount % 4 == 0 || !players.empty()) {
                    log::info("[GP][SYNC][RECV] #{} status=200 remote_count={} self='{}' lobby='{}' objectLayer={} stored_targets={} rendered_players={}",
                        self->m_fields->syncResponseCount, players.size(), LobbyState::playerName,
                        LobbyState::lobbyId, static_cast<void*>(self->m_objectLayer),
                        self->m_fields->targetPositions.size(), self->m_fields->remotePlayers.size());
                }

                std::map<std::string, bool> activePlayers;
                for (const auto& player : players) {
                    std::string name = player["name"].asString().unwrapOr("");
                    if (name.empty()) {
                        log::warn("[GP][SYNC][BAD_PEER] server returned a player with empty name");
                        continue;
                    }
                    if (name == LobbyState::playerName) {
                        log::error("[GP][SYNC][DUPLICATE_IDENTITY] server returned this client's own name '{}' as a remote player; two clients must use different GlobedPlus usernames", name);
                        continue;
                    }
                    activePlayers[name] = true;
                    float x = static_cast<float>(player["x"].asDouble().unwrapOr(0.0));
                    float y = static_cast<float>(player["y"].asDouble().unwrapOr(0.0));
                    bool paused = player["paused"].asBool().unwrapOr(false);
                    CCPoint localPos(x, y);
                    if (self->m_objectLayer) localPos = self->m_objectLayer->convertToNodeSpace(CCPoint(x, y));
                    self->m_fields->targetPositions[name] = localPos;
                    self->m_fields->targetPaused[name] = paused;
                    log::info("[GP][SYNC][PEER] name='{}' world=({:.2f},{:.2f}) layer_local=({:.2f},{:.2f}) paused={}",
                        name, x, y, localPos.x, localPos.y, paused);
                }

                for (auto it = self->m_fields->remotePlayers.begin(); it != self->m_fields->remotePlayers.end();) {
                    if (activePlayers.find(it->first) == activePlayers.end()) {
                        log::warn("[GP][RENDER][REMOVE] remote player '{}' disappeared from server response", it->first);
                        if (it->second) it->second->removeFromParent();
                        self->m_fields->targetPositions.erase(it->first);
                        self->m_fields->targetPaused.erase(it->first);
                        it = self->m_fields->remotePlayers.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (players.empty() && self->m_fields->syncResponseCount % 4 == 0) {
                    log::warn("[GP][SYNC][NO_PEERS] server returned an empty array. Check server [SYNC][OK] lines: stored_positions should be 2 and peers should be 1.");
                }
            });
        });
    }

    void update(float dt) {
        PlayLayer::update(dt);
        if (!LobbyState::isInLobby || !m_player1) return;
        if (!m_objectLayer) {
            if (!m_fields->layerLogged) {
                log::error("[GP][RENDER][NO_LAYER] m_objectLayer is null; cannot draw other players");
                m_fields->layerLogged = true;
            }
            return;
        }
        if (!m_fields->layerLogged) {
            log::info("[GP][RENDER][LAYER_OK] objectLayer={} content_size=({:.1f},{:.1f})", static_cast<void*>(m_objectLayer),
                m_objectLayer->getContentSize().width, m_objectLayer->getContentSize().height);
            m_fields->layerLogged = true;
        }

        for (auto& [name, targetPos] : m_fields->targetPositions) {
            if (m_fields->remotePlayers.find(name) == m_fields->remotePlayers.end()) {
                CCNode* avatar = CCSprite::createWithSpriteFrameName("player_01_001.png");
                if (!avatar) {
                    log::error("[GP][RENDER][ICON_MISSING] sprite frame 'player_01_001.png' not found; trying visible square fallback");
                    auto fallback = CCScale9Sprite::create("GJ_square01.png");
                    if (fallback) {
                        fallback->setContentSize({24.f, 24.f});
                        fallback->setColor({255, 80, 80});
                        avatar = fallback;
                    }
                }
                if (!avatar) {
                    log::error("[GP][RENDER][CREATE_FAIL] neither player icon nor fallback sprite could be created for '{}'", name);
                    continue;
                }
                avatar->setPosition(targetPos);
                avatar->setScale(0.8f);
                auto label = CCLabelBMFont::create(name.c_str(), "bigFont.fnt");
                if (label) {
                    label->setScale(0.4f);
                    label->setPosition({0.f, 30.f});
                    label->setTag(100);
                    avatar->addChild(label);
                } else {
                    log::error("[GP][RENDER][LABEL_FAIL] could not create name label for '{}'", name);
                }
                m_objectLayer->addChild(avatar, 10000);
                m_fields->remotePlayers[name] = avatar;
                log::info("[GP][RENDER][CREATE_OK] name='{}' node={} target=({:.2f},{:.2f}) added_to_objectLayer={}",
                    name, static_cast<void*>(avatar), targetPos.x, targetPos.y, static_cast<void*>(m_objectLayer));
            }

            auto avatar = m_fields->remotePlayers[name];
            if (!avatar) continue;
            auto currentPos = avatar->getPosition();
            avatar->setPosition(ccpLerp(currentPos, targetPos, 0.3f));
            if (auto label = static_cast<CCLabelBMFont*>(avatar->getChildByTag(100))) {
                std::string text = name;
                if (name == LobbyState::adminName) text += " (adm)";
                if (m_fields->targetPaused[name]) text += " (Pause)";
                if (label->getString() != text) label->setString(text.c_str());
            }
        }
    }

    void onQuit() {
        if (LobbyState::isInLobby) {
            log::info("[GP][LEVEL][QUIT] player='{}' admin={} lobby='{}' sent_sync={} received_sync={} sync_errors={} remote_rendered={}",
                LobbyState::playerName, LobbyState::isAdmin, LobbyState::lobbyId,
                m_fields->syncSendCount, m_fields->syncResponseCount, m_fields->syncErrorCount,
                m_fields->remotePlayers.size());
            if (LobbyState::isAdmin) {
                matjson::Value json;
                json["lobby_id"] = LobbyState::lobbyId;
                json["player_name"] = LobbyState::playerName;
                json["in_level"] = false;
                json["level_id"] = 0;
                auto req = web::WebRequest();
                req.bodyJSON(json);
                auto endpoint = GlobedPlusNetwork::url("/update_state");
                log::info("[GP][HTTP][SEND] POST {} player='{}' in_level=false", endpoint, LobbyState::playerName);
                async::spawn(req.post(endpoint), [](web::WebResponse res) {
                    log::info("[GP][HTTP][RECV] POST /update_state (quit) status={} ok={}", res.code(), res.ok());
                });
            } else {
                LobbyState::manuallyLeftLevel = true;
                log::info("[GP][LEVEL][QUIT] non-admin set manuallyLeftLevel=true");
            }
        }
        PlayLayer::onQuit();
    }
};
