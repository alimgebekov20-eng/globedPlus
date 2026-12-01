#include "RegisterPopup.hpp"
#include "LobbyState.hpp"
#include "ServerConfig.hpp"
#include <Geode/utils/web.hpp>

using namespace geode::prelude;

RegisterPopup* RegisterPopup::create() {
    auto ret = new RegisterPopup();
    if (ret && ret->init()) { ret->autorelease(); return ret; }
    delete ret;
    return nullptr;
}

bool RegisterPopup::init() {
    if (!Popup::init(280.f, 180.f)) return false;
    this->setTitle("GlobedPlus Registration");

    auto gdBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Register as GD", "bigFont.fnt", "GJ_button_01.png", 0.8f),
        this, menu_selector(RegisterPopup::onRegisterGD)
    );
    auto plusBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Custom Username", "bigFont.fnt", "GJ_button_02.png", 0.6f),
        this, menu_selector(RegisterPopup::onShowPlusInput)
    );

    m_initialMenu = CCMenu::create();
    m_initialMenu->addChild(gdBtn);
    m_initialMenu->addChild(plusBtn);
    m_initialMenu->setPosition({140.f, 70.f});
    m_initialMenu->alignItemsVerticallyWithPadding(15.f);
    this->m_mainLayer->addChild(m_initialMenu);

    m_input = TextInput::create(200.f, "Unique Username");
    m_input->setPosition({140.f, 100.f});
    m_input->setVisible(false);
    this->m_mainLayer->addChild(m_input);

    auto submitBtn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Submit", "bigFont.fnt", "GJ_button_01.png", 0.8f),
        this, menu_selector(RegisterPopup::onSubmitPlus)
    );
    m_plusMenu = CCMenu::create();
    m_plusMenu->addChild(submitBtn);
    m_plusMenu->setPosition({140.f, 50.f});
    m_plusMenu->setVisible(false);
    this->m_mainLayer->addChild(m_plusMenu);
    return true;
}

void RegisterPopup::onShowPlusInput(cocos2d::CCObject*) {
    m_initialMenu->setVisible(false);
    m_input->setVisible(true);
    m_plusMenu->setVisible(true);
}

void RegisterPopup::onRegisterGD(cocos2d::CCObject*) {
    doRegister(GameManager::sharedState()->m_playerName);
}

void RegisterPopup::onSubmitPlus(cocos2d::CCObject*) {
    auto name = m_input->getString();
    if (name.empty()) {
        FLAlertLayer::create("Error", "Enter a username first.", "OK")->show();
        return;
    }
    doRegister(name);
}

void RegisterPopup::doRegister(const std::string& name) {
    if (name.empty() || name.size() > 32) {
        FLAlertLayer::create("Invalid username", "Username must contain 1-32 characters.", "OK")->show();
        return;
    }

    matjson::Value json;
    json["player_name"] = name;
    auto req = web::WebRequest();
    req.bodyJSON(json);
    Ref<RegisterPopup> self = this;

    async::spawn(req.post(GlobedPlusNetwork::url("/register")), [self, name](web::WebResponse res) {
        if (!self) return;
        if (res.ok()) {
            LobbyState::saveAccount(name);
            self->onClose(nullptr);
            FLAlertLayer::create("Success", fmt::format("Registered as {}", name).c_str(), "OK")->show();
        } else if (res.code() == 409 || res.code() == 400) {
            FLAlertLayer::create("Name unavailable", "This username is already registered. Choose another one.", "OK")->show();
        } else {
            FLAlertLayer::create("Server error", fmt::format("Could not register. HTTP {}", res.code()).c_str(), "OK")->show();
        }
    });
}
