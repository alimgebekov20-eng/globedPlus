#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

class RegisterPopup : public geode::Popup {
protected:
    geode::TextInput* m_input = nullptr;
    cocos2d::CCMenu* m_plusMenu = nullptr;
    cocos2d::CCMenu* m_initialMenu = nullptr;

    bool init() override;
    void onRegisterGD(cocos2d::CCObject* sender);
    void onShowPlusInput(cocos2d::CCObject* sender);
    void onSubmitPlus(cocos2d::CCObject* sender);
    void doRegister(const std::string& name);

public:
    static RegisterPopup* create();
};
