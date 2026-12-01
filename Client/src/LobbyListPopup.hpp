#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>

class LobbyListPopup : public geode::Popup {
protected:
    bool init() override;
    void fetchLobbies();
    void onCreateLobby(cocos2d::CCObject* sender);
    void onJoin(cocos2d::CCObject* sender);
    void onLogout(cocos2d::CCObject* sender);

public:
    static LobbyListPopup* create();
};
