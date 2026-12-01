#pragma once
#include <string>

namespace GlobedPlusNetwork {
// После публикации сервера замени адрес ниже на свой HTTPS URL Render.
// Пример: https://globedplus-api.onrender.com
inline constexpr char SERVER_BASE_URL[] = "https://YOUR-SERVICE.onrender.com";

inline std::string url(const char* path) {
    std::string base = SERVER_BASE_URL;
    while (!base.empty() && base.back() == '/') base.pop_back();
    return base + (path ? path : "");
}
}
