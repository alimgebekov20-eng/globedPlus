#include "LobbyState.hpp"

bool LobbyState::isInLobby = false;
bool LobbyState::isRegistered = false;
std::string LobbyState::lobbyId;
std::string LobbyState::lobbyName;
std::string LobbyState::adminName;
bool LobbyState::isAdmin = false;
std::string LobbyState::playerName;
std::vector<std::string> LobbyState::currentPlayers;
uint32_t LobbyState::adminLevelId = 0;
uint32_t LobbyState::lastAdminLevel = 0;
bool LobbyState::isTeleporting = false;
bool LobbyState::manuallyLeftLevel = false;
