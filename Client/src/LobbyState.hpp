#pragma once
#include <Geode/Geode.hpp>
#include <cstdint>
#include <string>
#include <vector>

class LobbyState {
public:
    static bool isInLobby;
    static bool isRegistered;
    static std::string lobbyId;
    static std::string lobbyName;
    static std::string adminName;
    static bool isAdmin;
    static std::string playerName;
    static std::vector<std::string> currentPlayers;
    static uint32_t adminLevelId;
    static uint32_t lastAdminLevel;
    static bool isTeleporting;
    static bool manuallyLeftLevel;

    static void loadAccount() {
        isRegistered = geode::Mod::get()->getSavedValue<bool>("is_registered", false);
        playerName = geode::Mod::get()->getSavedValue<std::string>("account_name", "");
    }

    static void saveAccount(const std::string& name) {
        playerName = name;
        isRegistered = true;
        geode::Mod::get()->setSavedValue("account_name", name);
        geode::Mod::get()->setSavedValue("is_registered", true);
    }

    static void logout() {
        playerName.clear();
        isRegistered = false;
        geode::Mod::get()->setSavedValue("account_name", std::string(""));
        geode::Mod::get()->setSavedValue("is_registered", false);
        reset();
    }

    static void reset() {
        isInLobby = false;
        lobbyId.clear();
        lobbyName.clear();
        adminName.clear();
        isAdmin = false;
        adminLevelId = 0;
        lastAdminLevel = 0;
        isTeleporting = false;
        manuallyLeftLevel = false;
        currentPlayers.clear();
    }
};
