# GlobedPlus Diagnostic Client

## Настройка адреса сервера

Открой `src/ServerConfig.hpp` и замени значение:

```cpp
inline constexpr char SERVER_BASE_URL[] = "https://YOUR-SERVICE.onrender.com";
```

на HTTPS URL своего Render Web Service. Указывай только корневой адрес сайта, без `/sync`, `/ping` и других путей. Не оставляй `YOUR-SERVICE`.

## Сборка

1. Установи совместимый Geode SDK.
2. Установи переменную окружения `GEODE_SDK` на папку SDK.
3. Собери проект с CMake из этой папки.
4. Установи собранный `.geode` в обе копии Geometry Dash.

## Диагностические логи

Ищи строки с `[GP]` в самом свежем файле из папки `Geometry Dash/geode/logs`.

Ключевые метки: `[GP][BOOT]`, `[GP][HEALTH]`, `[GP][JOIN]`, `[GP][TELEPORT]`, `[GP][SYNC]`, `[GP][RENDER]`.

Полный сценарий проверки указан в `../DIAGNOSTICS_RU.md`.
