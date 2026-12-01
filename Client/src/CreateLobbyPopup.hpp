#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>

class CreateLobbyPopup : public geode::Popup {
protected:
    bool init() override;
    void onCreate(cocos2d::CCObject* sender);

public:
    static CreateLobbyPopup* create();
};
