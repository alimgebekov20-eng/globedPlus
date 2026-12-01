#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/web.hpp>
#include "LobbyState.hpp"
#include "ServerConfig.hpp"
#include <map>

using namespace geode::prelude;

class $modify(MyPlayLayer, PlayLayer) {
    struct Fields {
        std::map<std::string, CCSprite*> remotePlayers;
        std::map<std::string, CCPoint> targetPositions;
        std::map<std::string, bool> targetPaused;
        bool syncInFlight = false;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (LobbyState::isInLobby && !LobbyState::isAdmin && !LobbyState::isTeleporting) {
            FLAlertLayer::create("Blocked", "Only the lobby admin can start a level.", "OK")->show();
            return false;
        }
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        if (LobbyState::isInLobby) {
            this->schedule(schedule_selector(MyPlayLayer::syncNetwork), 0.25f);
            if (LobbyState::isAdmin) {
                matjson::Value json;
                json["lobby_id"] = LobbyState::lobbyId;
                json["player_name"] = LobbyState::playerName;
                json["in_level"] = true;
                json["level_id"] = (level->m_levelID > 0) ? level->m_levelID : 0;
                auto req = web::WebRequest();
                req.bodyJSON(json);
                async::spawn(req.post(GlobedPlusNetwork::url("/update_state")), [](web::WebResponse) {});
            }
        }
        return true;
    }

    void syncNetwork(float) {
        if (!LobbyState::isInLobby || !m_player1 || m_fields->syncInFlight) return;
        m_fields->syncInFlight = true;

        matjson::Value json;
        json["lobby_id"] = LobbyState::lobbyId;
        json["player_name"] = LobbyState::playerName;
        auto myPos = m_player1->getPosition();
        json["x"] = myPos.x;
        json["y"] = myPos.y;
        json["paused"] = this->m_isPaused;

        auto req = web::WebRequest();
        req.bodyJSON(json);
        Ref<MyPlayLayer> self = this;

        async::spawn(req.post(GlobedPlusNetwork::url("/sync")), [self](web::WebResponse res) {
            if (!self) return;
            if (!res.ok()) {
                Loader::get()->queueInMainThread([self] {
                    if (self) self->m_fields->syncInFlight = false;
                });
                return;
            }
            auto jsonRes = res.json();
            if (!jsonRes) {
                Loader::get()->queueInMainThread([self] {
                    if (self) self->m_fields->syncInFlight = false;
                });
                return;
            }
            auto playersArray = jsonRes.unwrap().asArray();
            if (!playersArray) {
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

                std::map<std::string, bool> activePlayers;
                for (const auto& player : players) {
                    std::string name = player["name"].asString().unwrapOr("");
                    if (name.empty() || name == LobbyState::playerName) continue;
                    activePlayers[name] = true;
                    float x = player["x"].asDouble().unwrapOr(0.0);
                    float y = player["y"].asDouble().unwrapOr(0.0);
                    bool paused = player["paused"].asBool().unwrapOr(false);
                    self->m_fields->targetPositions[name] = CCPoint(x, y);
                    self->m_fields->targetPaused[name] = paused;
                }

                for (auto it = self->m_fields->remotePlayers.begin(); it != self->m_fields->remotePlayers.end();) {
                    if (activePlayers.find(it->first) == activePlayers.end()) {
                        if (it->second) it->second->removeFromParent();
                        self->m_fields->targetPositions.erase(it->first);
                        self->m_fields->targetPaused.erase(it->first);
                        it = self->m_fields->remotePlayers.erase(it);
                    } else {
                        ++it;
                    }
                }
            });
        });
    }

    void update(float dt) {
        PlayLayer::update(dt);
        if (!LobbyState::isInLobby || !m_player1 || !m_objectLayer) return;

        for (auto& [name, targetPos] : m_fields->targetPositions) {
            if (m_fields->remotePlayers.find(name) == m_fields->remotePlayers.end()) {
                auto sprite = CCSprite::createWithSpriteFrameName("player_01.png");
                if (!sprite) continue;
                sprite->setPosition(targetPos);
                auto label = CCLabelBMFont::create(name.c_str(), "bigFont.fnt");
                label->setScale(0.4f);
                label->setPosition({0.f, 30.f});
                label->setTag(100);
                sprite->addChild(label);
                m_objectLayer->addChild(sprite, 5);
                m_fields->remotePlayers[name] = sprite;
            }

            auto sprite = m_fields->remotePlayers[name];
            if (!sprite) continue;
            auto currentPos = sprite->getPosition();
            sprite->setPosition(ccpLerp(currentPos, targetPos, 0.3f));

            if (auto label = static_cast<CCLabelBMFont*>(sprite->getChildByTag(100))) {
                std::string text = name;
                if (name == LobbyState::adminName) text += " (adm)";
                if (m_fields->targetPaused[name]) text += " (Pause)";
                if (label->getString() != text) label->setString(text.c_str());
            }
        }
    }

    void onQuit() {
        if (LobbyState::isInLobby) {
            if (LobbyState::isAdmin) {
                matjson::Value json;
                json["lobby_id"] = LobbyState::lobbyId;
                json["player_name"] = LobbyState::playerName;
                json["in_level"] = false;
                json["level_id"] = 0;
                auto req = web::WebRequest();
                req.bodyJSON(json);
                async::spawn(req.post(GlobedPlusNetwork::url("/update_state")), [](web::WebResponse) {});
            } else {
                LobbyState::manuallyLeftLevel = true;
            }
        }
        PlayLayer::onQuit();
    }
};
