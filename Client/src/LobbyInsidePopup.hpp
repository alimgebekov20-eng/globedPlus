#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/ScrollLayer.hpp>

class LobbyInsidePopup : public geode::Popup {
protected:
    geode::ScrollLayer* m_playerScroll = nullptr;
    unsigned int m_refreshCounter = 0;
    bool init() override;
    void updatePlayerList(float dt);
    void onLeave(cocos2d::CCObject* sender);
    void refreshFromServer(float dt);
public:
    static LobbyInsidePopup* create();
};
