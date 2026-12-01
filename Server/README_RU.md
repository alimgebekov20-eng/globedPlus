# GlobedPlus Diagnostic Server (Render)

Сервер — Rust + Axum, сборка через Docker. В этой диагностической версии добавлены HTTP access logs, подробные логи создания/входа/выхода из лобби и сводки координат `/sync`.

## Render настройки

- New → Web Service
- Repository: репозиторий с проектом
- Root Directory: `Server`
- Runtime: Docker
- Dockerfile Path: `./Dockerfile`
- Instance Type: Free
- Health Check Path: `/health`

Сервер слушает `0.0.0.0:$PORT`, поэтому отдельный порт в Render указывать не нужно.

## Проверка после Deploy

Открой `https://ТВОЙ-СЕРВИС.onrender.com/health`. Ожидается JSON:

```json
{
  "status": "ok",
  "build": "globedplus-diag-2026-12-01-a",
  "endpoints": ["/register", "...", "/sync"]
}
```

Если значение `build` другое, запущена не эта диагностическая версия. Клиент тоже проверяет build ID при старте и пишет об этом в Geode log.

## Где читать серверные логи

Render Dashboard → Web Service → Logs. Ищи `[HTTP]`, `[LOBBY]`, `[STATE]`, `[PING]`, `[SYNC]`, `[CLEANUP]`.

Главная диагностическая строка — `[SYNC][OK]`. В ней отображаются:

- `members` — участники лобби по heartbeat;
- `stored_positions` — число свежих позиций, которые сервер хранит;
- `peers` — сколько других игроков сервер вернул текущему клиенту;
- `[...]` — имена и координаты возвращённых игроков.

При двух клиентах с никами Host_A и Guest_B ожидается `members=["Host_A", "Guest_B"]`, `stored_positions=2`, `peers=1` на каждом клиенте.

## Важные детали

- Ники в GlobedPlus должны быть разными. Сервер хранит позиции по имени игрока.
- Лобби и позиции находятся в оперативной памяти. После перезапуска/перевыкатки Render лобби исчезают.
- Бесплатный сервис Render может засыпать без запросов; первый запрос после сна может задержаться.
- Подробная интерпретация логов и шаги двухоконного теста — в `../DIAGNOSTICS_RU.md`.
