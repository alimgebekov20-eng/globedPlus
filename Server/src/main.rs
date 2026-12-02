use axum::{
    extract::{ws::{Message, WebSocket, WebSocketUpgrade}, DefaultBodyLimit, Query, Request, State},
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::{get, post},
    Json, Router,
};
use futures_util::{SinkExt, StreamExt};
use serde::{Deserialize, Serialize};
use std::{
    collections::{HashMap, HashSet, VecDeque},
    net::SocketAddr,
    sync::{atomic::{AtomicU64, Ordering}, Arc},
    time::{Instant, SystemTime, UNIX_EPOCH},
};
use tokio::{net::TcpListener, sync::RwLock, time::{interval, Duration, MissedTickBehavior}};

const BUILD_ID: &str = "globedplus-api-2026-12-02-f";
const MAX_NAME_CHARS: usize = 32;
const MAX_LOBBY_NAME_CHARS: usize = 40;
const MIN_PLAYERS: u32 = 2;
const MAX_PLAYERS: u32 = 64;
const MEMBER_TIMEOUT_MS: u64 = 120_000;
const POSITION_TIMEOUT_MS: u64 = 12_000;
const FRAME_HISTORY_CAPACITY: usize = 64;
const SNAPSHOT_INTERVAL_MS: u64 = 33;
const MAX_COORDINATE: f64 = 100_000.0;
const MAX_LOCAL_LEVEL_CHARS: usize = 1_500_000;

static NEXT_LOBBY_ID: AtomicU64 = AtomicU64::new(1);

type AppState = Arc<RwLock<AppData>>;

#[derive(Default)]
struct AppData {
    lobbies: HashMap<String, Lobby>,
    registered_users: HashSet<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct Lobby {
    #[serde(default)]
    id: String,
    name: String,
    max_players: u32,
    players: Vec<String>,
    #[serde(default)]
    admin_name: String,
    #[serde(default)]
    in_level: bool,
    #[serde(default)]
    admin_level_id: u32,
    #[serde(default)]
    admin_level_type: String,
    #[serde(default)]
    admin_level_key: String,
    #[serde(default)]
    admin_level_name: String,
    #[serde(skip)]
    shared_local_level: Option<SharedLocalLevel>,
    #[serde(skip)]
    positions: HashMap<String, PlayerPosition>,
    #[serde(skip)]
    last_seen: HashMap<String, u64>,
    #[serde(skip)]
    admin_state_revision: u64,
}

#[derive(Debug, Clone)]
struct SharedLocalLevel {
    name: String,
    data: String,
    checksum: String,
    uploaded_at_ms: u64,
}

#[derive(Debug, Clone)]
struct PlayerPosition {
    x: f64,
    y: f64,
    paused: bool,
    rotation: f64,
    last_seen_ms: u64,
    sequence: u64,
    frames: VecDeque<PositionFrame>,
}

#[derive(Debug, Clone)]
struct PositionFrame {
    x: f64,
    y: f64,
    paused: bool,
    rotation: f64,
    sequence: u64,
    received_at: Instant,
}

#[derive(Debug, Serialize)]
struct RemoteFrame {
    x: f64,
    y: f64,
    paused: bool,
    rotation: f64,
    sequence: u64,
    age_ms: u64,
}

#[derive(Debug, Deserialize)]
struct RegisterRequest {
    player_name: String,
}

#[derive(Debug, Deserialize)]
struct CreateLobbyRequest {
    name: String,
    max_players: u32,
    #[serde(default)]
    player_name: String,
    #[serde(default)]
    players: Vec<String>,
}

#[derive(Debug, Deserialize)]
struct JoinRequest {
    lobby_id: String,
    player_name: String,
}

#[derive(Debug, Deserialize)]
struct StateUpdate {
    lobby_id: String,
    player_name: String,
    in_level: bool,
    level_id: u32,
    #[serde(default)]
    revision: u64,
    #[serde(default)]
    level_type: String,
    #[serde(default)]
    level_key: String,
    #[serde(default)]
    level_name: String,
}

#[derive(Debug, Deserialize)]
struct LocalLevelUploadRequest {
    lobby_id: String,
    player_name: String,
    level_name: String,
    level_string: String,
    checksum: String,
}

#[derive(Debug, Deserialize)]
struct LocalLevelDownloadRequest {
    lobby_id: String,
    player_name: String,
    checksum: String,
}

#[derive(Debug, Serialize)]
struct LocalLevelDownloadResponse {
    level_name: String,
    level_string: String,
    checksum: String,
}

#[derive(Debug, Deserialize)]
struct SyncData {
    lobby_id: String,
    player_name: String,
    x: f64,
    y: f64,
    paused: bool,
    #[serde(default)]
    rotation: f64,
}

#[derive(Debug, Deserialize)]
struct WsPosition {
    x: f64,
    y: f64,
    paused: bool,
    #[serde(default)]
    rotation: f64,
}

#[derive(Debug, Deserialize)]
struct WsQuery {
    lobby_id: String,
    player_name: String,
}

#[derive(Debug, Serialize)]
struct RemotePlayer {
    name: String,
    x: f64,
    y: f64,
    paused: bool,
    rotation: f64,
    sequence: u64,
    age_ms: u64,
    frames: Vec<RemoteFrame>,
}

#[derive(Serialize)]
struct HealthResponse {
    status: &'static str,
    build: &'static str,
    member_timeout_ms: u64,
    position_timeout_ms: u64,
    endpoints: &'static [&'static str],
}

#[tokio::main]
async fn main() {
    println!("[BOOT] Starting {BUILD_ID}");
    println!("[BOOT] member timeout={}ms, position timeout={}ms", MEMBER_TIMEOUT_MS, POSITION_TIMEOUT_MS);
    println!("[BOOT] WSS sends 30Hz snapshot batches; each peer retains up to {FRAME_HISTORY_CAPACITY} timestamped frames");

    let state: AppState = Arc::new(RwLock::new(AppData::default()));
    let app = Router::new()
        .route("/health", get(health))
        .route("/register", post(register_user))
        .route("/unregister", post(unregister_user))
        .route("/lobbies", get(get_lobbies).post(create_lobby))
        .route("/join", post(join_lobby))
        .route("/leave", post(leave_lobby))
        .route("/update_state", post(update_state))
        .route("/level_upload", post(upload_local_level))
        .route("/level_download", post(download_local_level))
        .route("/ping", post(ping_lobby))
        .route("/sync", post(sync_position))
        .route("/ws", get(websocket_handler))
        .fallback(route_not_found)
        .layer(DefaultBodyLimit::max(8 * 1024 * 1024))
        .layer(middleware::from_fn(trace_http))
        .with_state(state);

    let port = std::env::var("PORT")
        .ok()
        .and_then(|value| value.parse::<u16>().ok())
        .unwrap_or(10_000);
    let addr = SocketAddr::from(([0, 0, 0, 0], port));
    let listener = TcpListener::bind(addr)
        .await
        .expect("Failed to bind HTTP listener");

    println!("[BOOT] Listening on http://{}", addr);
    axum::serve(listener, app)
        .await
        .expect("HTTP server stopped unexpectedly");
}

async fn route_not_found(
    method: axum::http::Method,
    uri: axum::http::Uri,
) -> impl IntoResponse {
    let path = uri.path().to_string();
    println!("[HTTP][ROUTE_NOT_FOUND] method={} path={} build={}", method, path, BUILD_ID);
    (
        axum::http::StatusCode::NOT_FOUND,
        Json(serde_json::json!({
            "error": "route_not_found",
            "method": method.to_string(),
            "path": path,
            "build": BUILD_ID
        })),
    )
}

async fn trace_http(request: Request, next: Next) -> Response {
    let method = request.method().clone();
    let path = request.uri().path().to_string();
    let start = Instant::now();
    let response = next.run(request).await;
    println!(
        "[HTTP] {} {} -> {} in {}ms",
        method,
        path,
        response.status(),
        start.elapsed().as_millis()
    );
    response
}

async fn health() -> Json<HealthResponse> {
    println!("[HEALTH] build={}", BUILD_ID);
    Json(HealthResponse {
        status: "ok",
        build: BUILD_ID,
        member_timeout_ms: MEMBER_TIMEOUT_MS,
        position_timeout_ms: POSITION_TIMEOUT_MS,
        endpoints: &[
            "/register", "/unregister", "/lobbies", "/join", "/leave",
            "/update_state", "/level_upload", "/level_download", "/ping", "/sync", "/ws",
        ],
    })
}

async fn register_user(
    State(state): State<AppState>,
    Json(req): Json<RegisterRequest>,
) -> impl IntoResponse {
    let Some(name) = clean_name(&req.player_name) else {
        println!("[REGISTER][REJECT] invalid name={:?}", req.player_name);
        return (axum::http::StatusCode::BAD_REQUEST, "Invalid username").into_response();
    };
    let key = name.to_lowercase();
    let mut data = state.write().await;
    if !data.registered_users.insert(key) {
        println!("[REGISTER][REJECT] already registered name={}", name);
        return (axum::http::StatusCode::CONFLICT, "Username already registered").into_response();
    }
    println!("[REGISTER][OK] name={}", name);
    (axum::http::StatusCode::OK, "Registered successfully").into_response()
}

async fn unregister_user(
    State(state): State<AppState>,
    Json(req): Json<RegisterRequest>,
) -> axum::http::StatusCode {
    let key = req.player_name.trim().to_lowercase();
    if key.is_empty() {
        println!("[UNREGISTER][REJECT] empty name");
        return axum::http::StatusCode::BAD_REQUEST;
    }
    let mut data = state.write().await;
    let removed = data.registered_users.remove(&key);
    println!("[UNREGISTER] name={} removed={}", req.player_name, removed);
    axum::http::StatusCode::OK
}

async fn get_lobbies(State(state): State<AppState>) -> Json<Vec<Lobby>> {
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);
    let mut lobbies: Vec<Lobby> = data.lobbies.values().cloned().collect();
    lobbies.sort_by(|a, b| a.name.to_lowercase().cmp(&b.name.to_lowercase()));
    println!("[LOBBIES][LIST] count={}", lobbies.len());
    for lobby in &lobbies {
        println!(
            "[LOBBIES][ITEM] id={} name={:?} players={:?} admin={} in_level={} level_id={}",
            lobby.id, lobby.name, lobby.players, lobby.admin_name, lobby.in_level, lobby.admin_level_id
        );
    }
    Json(lobbies)
}

async fn create_lobby(
    State(state): State<AppState>,
    Json(req): Json<CreateLobbyRequest>,
) -> Result<Json<Lobby>, (axum::http::StatusCode, String)> {
    println!(
        "[LOBBY][CREATE][REQ] name={:?} max_players={} player_name={:?} legacy_players={:?}",
        req.name, req.max_players, req.player_name, req.players
    );
    let name = clean_lobby_name(&req.name)
        .ok_or_else(|| (axum::http::StatusCode::BAD_REQUEST, "Invalid lobby name".to_string()))?;
    if !(MIN_PLAYERS..=MAX_PLAYERS).contains(&req.max_players) {
        return Err((
            axum::http::StatusCode::BAD_REQUEST,
            format!("max_players must be between {MIN_PLAYERS} and {MAX_PLAYERS}"),
        ));
    }

    let requested_player = if req.player_name.trim().is_empty() {
        req.players.first().map(String::as_str).unwrap_or("")
    } else {
        req.player_name.as_str()
    };
    let player_name = clean_name(requested_player)
        .ok_or_else(|| (axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()))?;

    let now = now_ms();
    let sequence = NEXT_LOBBY_ID.fetch_add(1, Ordering::Relaxed);
    let id = format!("{}-{}-{}", slugify(&name), now, sequence);
    let mut lobby = Lobby {
        id: id.clone(),
        name,
        max_players: req.max_players,
        players: vec![player_name.clone()],
        admin_name: player_name.clone(),
        in_level: false,
        admin_level_id: 0,
        admin_level_type: "none".to_string(),
        admin_level_key: String::new(),
        admin_level_name: String::new(),
        shared_local_level: None,
        positions: HashMap::new(),
        last_seen: HashMap::new(),
        admin_state_revision: 0,
    };
    lobby.last_seen.insert(player_name.clone(), now);

    let mut data = state.write().await;
    data.lobbies.insert(id, lobby.clone());
    println!(
        "[LOBBY][CREATE][OK] id={} admin={} players={:?}",
        lobby.id, lobby.admin_name, lobby.players
    );
    Ok(Json(lobby))
}

async fn join_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> Result<Json<Lobby>, (axum::http::StatusCode, String)> {
    println!("[LOBBY][JOIN][REQ] lobby={} player={:?}", req.lobby_id, req.player_name);
    let player_name = clean_name(&req.player_name)
        .ok_or_else(|| (axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()))?;
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);

    let lobby = data.lobbies.get_mut(&req.lobby_id).ok_or_else(|| {
        println!("[LOBBY][JOIN][FAIL] lobby not found id={}", req.lobby_id);
        (axum::http::StatusCode::NOT_FOUND, "Lobby not found".to_string())
    })?;

    if lobby.players.iter().any(|name| name == &player_name) {
        lobby.last_seen.insert(player_name.clone(), now);
        println!(
            "[LOBBY][JOIN][DUPLICATE] name={} already present; this client will share that identity. roster={:?}",
            player_name, lobby.players
        );
        return Ok(Json(lobby.clone()));
    }
    if lobby.players.len() >= lobby.max_players as usize {
        println!("[LOBBY][JOIN][FAIL] full id={} players={:?}", lobby.id, lobby.players);
        return Err((axum::http::StatusCode::CONFLICT, "Lobby is full".to_string()));
    }

    lobby.players.push(player_name.clone());
    lobby.last_seen.insert(player_name.clone(), now);
    println!("[LOBBY][JOIN][OK] player={} lobby={} roster={:?}", player_name, lobby.id, lobby.players);
    Ok(Json(lobby.clone()))
}

async fn leave_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> impl IntoResponse {
    println!("[LOBBY][LEAVE][REQ] lobby={} player={}", req.lobby_id, req.player_name);
    let mut data = state.write().await;
    let mut remove_lobby = false;
    if let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) {
        lobby.players.retain(|name| name != &req.player_name);
        lobby.positions.remove(&req.player_name);
        lobby.last_seen.remove(&req.player_name);
        remove_lobby = lobby.admin_name == req.player_name || lobby.players.is_empty();
        println!("[LOBBY][LEAVE] remaining={:?} remove_lobby={}", lobby.players, remove_lobby);
    } else {
        println!("[LOBBY][LEAVE][WARN] lobby not found id={}", req.lobby_id);
    }
    if remove_lobby {
        data.lobbies.remove(&req.lobby_id);
        println!("[LOBBY][CLOSED] id={}", req.lobby_id);
    }
    axum::http::StatusCode::OK
}

async fn update_state(
    State(state): State<AppState>,
    Json(req): Json<StateUpdate>,
) -> Result<Json<Lobby>, (axum::http::StatusCode, String)> {
    println!(
        "[STATE][REQ] lobby={} player={} in_level={} level_id={} revision={}",
        req.lobby_id, req.player_name, req.in_level, req.level_id, req.revision
    );
    let now = now_ms();
    let mut data = state.write().await;
    let lobby = data.lobbies.get_mut(&req.lobby_id).ok_or_else(|| {
        println!("[STATE][FAIL] lobby not found id={}", req.lobby_id);
        (axum::http::StatusCode::NOT_FOUND, "Lobby not found".to_string())
    })?;
    if lobby.admin_name != req.player_name || !lobby.players.iter().any(|name| name == &req.player_name) {
        println!("[STATE][FAIL] caller={} is not active admin={} members={:?}", req.player_name, lobby.admin_name, lobby.players);
        return Err((axum::http::StatusCode::FORBIDDEN, "Only the active lobby admin can change level state".to_string()));
    }
    // Every state update also refreshes the admin heartbeat.
    lobby.last_seen.insert(req.player_name.clone(), now);

    // The client sends a monotonically increasing revision. Scene transitions
    // can dispatch the old level's "left" request and the new level's "entered"
    // request almost simultaneously; network completion order is not reliable.
    // Ignore an older request if a newer state has already reached the server.
    if req.revision != 0 && req.revision <= lobby.admin_state_revision {
        println!(
            "[STATE][STALE_IGNORED] admin={} incoming_revision={} current_revision={} incoming_in_level={} incoming_level_id={} current_in_level={} current_level_id={}",
            req.player_name, req.revision, lobby.admin_state_revision,
            req.in_level, req.level_id, lobby.in_level, lobby.admin_level_id
        );
        return Ok(Json(lobby.clone()));
    }

    if req.in_level {
        let level_type = if req.level_type.is_empty() && req.level_id > 0 { "online" } else { req.level_type.as_str() };
        match level_type {
            "online" if req.level_id > 0 => {
                lobby.admin_level_type = "online".to_string();
                lobby.admin_level_id = req.level_id;
                lobby.admin_level_key.clear();
                lobby.admin_level_name = req.level_name.clone();
                lobby.shared_local_level = None;
            }
            "local" if req.level_id == 0 => {
                let Some(local) = lobby.shared_local_level.as_ref() else {
                    return Err((axum::http::StatusCode::CONFLICT, "Local level has not been uploaded".to_string()));
                };
                if req.level_key != local.checksum {
                    return Err((axum::http::StatusCode::CONFLICT, "Local level checksum does not match uploaded data".to_string()));
                }
                lobby.admin_level_type = "local".to_string();
                lobby.admin_level_id = 0;
                lobby.admin_level_key = local.checksum.clone();
                lobby.admin_level_name = local.name.clone();
            }
            _ => return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid level descriptor".to_string())),
        }
        lobby.in_level = true;
    } else {
        lobby.in_level = false;
        lobby.admin_level_id = 0;
        lobby.admin_level_type = "none".to_string();
        lobby.admin_level_key.clear();
        lobby.admin_level_name.clear();
        lobby.shared_local_level = None;
    }
    if req.revision != 0 {
        lobby.admin_state_revision = req.revision;
    }
    println!("[STATE][OK] admin={} revision={} in_level={} type={} level_id={} key={} members={:?}",
        req.player_name, req.revision, lobby.in_level, lobby.admin_level_type,
        lobby.admin_level_id, lobby.admin_level_key, lobby.players);
    Ok(Json(lobby.clone()))
}

async fn upload_local_level(
    State(state): State<AppState>,
    Json(req): Json<LocalLevelUploadRequest>,
) -> Result<Json<serde_json::Value>, (axum::http::StatusCode, String)> {
    let Some(player_name) = clean_name(&req.player_name) else {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()));
    };
    let Some(level_name) = clean_lobby_name(&req.level_name) else {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid local level name".to_string()));
    };
    if req.level_string.is_empty() || req.level_string.len() > MAX_LOCAL_LEVEL_CHARS {
        return Err((axum::http::StatusCode::PAYLOAD_TOO_LARGE, "Local level data is empty or too large".to_string()));
    }
    let actual_checksum = fnv1a64(&req.level_string);
    if req.checksum != actual_checksum {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Local level checksum mismatch".to_string()));
    }

    let now = now_ms();
    let mut data = state.write().await;
    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        return Err((axum::http::StatusCode::GONE, "Lobby not found".to_string()));
    };
    if lobby.admin_name != player_name || !lobby.players.iter().any(|name| name == &player_name) {
        return Err((axum::http::StatusCode::FORBIDDEN, "Only the active admin can upload a local level".to_string()));
    }
    lobby.last_seen.insert(player_name.clone(), now);
    lobby.shared_local_level = Some(SharedLocalLevel {
        name: level_name.clone(),
        data: req.level_string,
        checksum: actual_checksum.clone(),
        uploaded_at_ms: now,
    });
    println!("[LEVEL][UPLOAD] lobby={} admin={} name={:?} chars={} checksum={}",
        req.lobby_id, player_name, level_name, lobby.shared_local_level.as_ref().map(|l| l.data.len()).unwrap_or(0), actual_checksum);
    Ok(Json(serde_json::json!({"ok": true, "checksum": actual_checksum})))
}

async fn download_local_level(
    State(state): State<AppState>,
    Json(req): Json<LocalLevelDownloadRequest>,
) -> Result<Json<LocalLevelDownloadResponse>, (axum::http::StatusCode, String)> {
    let Some(player_name) = clean_name(&req.player_name) else {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()));
    };
    let now = now_ms();
    let mut data = state.write().await;
    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        return Err((axum::http::StatusCode::GONE, "Lobby not found".to_string()));
    };
    if !lobby.players.iter().any(|name| name == &player_name) {
        return Err((axum::http::StatusCode::FORBIDDEN, "Player is not a member of this lobby".to_string()));
    }
    lobby.last_seen.insert(player_name, now);
    let Some(local) = lobby.shared_local_level.as_ref() else {
        return Err((axum::http::StatusCode::NOT_FOUND, "No shared local level".to_string()));
    };
    if local.checksum != req.checksum || local.checksum != lobby.admin_level_key {
        return Err((axum::http::StatusCode::CONFLICT, "Requested local level is no longer active".to_string()));
    }
    println!("[LEVEL][DOWNLOAD] lobby={} name={:?} chars={} checksum={} age_ms={}",
        req.lobby_id, local.name, local.data.len(), local.checksum, now.saturating_sub(local.uploaded_at_ms));
    Ok(Json(LocalLevelDownloadResponse {
        level_name: local.name.clone(),
        level_string: local.data.clone(),
        checksum: local.checksum.clone(),
    }))
}

fn fnv1a64(value: &str) -> String {
    let mut hash: u64 = 0xcbf29ce484222325;
    for byte in value.as_bytes() {
        hash ^= *byte as u64;
        hash = hash.wrapping_mul(0x100000001b3);
    }
    format!("{hash:016x}")
}

async fn ping_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> Json<Option<Lobby>> {
    let now = now_ms();
    let mut data = state.write().await;
    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        println!("[PING][MISS] lobby not found id={} player={}", req.lobby_id, req.player_name);
        return Json(None);
    };
    if !lobby.players.iter().any(|name| name == &req.player_name) {
        println!("[PING][DENY] player={} is not a member; lobby={} roster={:?}", req.player_name, req.lobby_id, lobby.players);
        return Json(None);
    }

    // Touch active member first. Never run stale cleanup before this update.
    lobby.last_seen.insert(req.player_name.clone(), now);
    println!("[PING][OK] lobby={} player={} roster={:?}", req.lobby_id, req.player_name, lobby.players);
    Json(Some(lobby.clone()))
}

async fn sync_position(
    State(state): State<AppState>,
    Json(req): Json<SyncData>,
) -> Result<Json<Vec<RemotePlayer>>, (axum::http::StatusCode, String)> {
    validate_position(req.x, req.y, req.rotation)?;
    let Some(player_name) = clean_name(&req.player_name) else {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()));
    };

    let now = now_ms();
    let mut data = state.write().await;
    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        return Err((axum::http::StatusCode::GONE, "Lobby expired or was closed; create/join a lobby again".to_string()));
    };
    if !lobby.players.iter().any(|name| name == &player_name) {
        return Err((axum::http::StatusCode::FORBIDDEN, "Player is not a member of this lobby".to_string()));
    }

    lobby.last_seen.insert(player_name.clone(), now);
    let sequence = record_position(lobby, &player_name, req.x, req.y, req.paused, req.rotation, now);
    lobby.positions.retain(|_, pos| now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS);
    let others = collect_remote_players(lobby, &player_name, now);
    if sequence == 1 || sequence % 30 == 0 {
        println!("[SYNC][HTTP_FALLBACK] lobby={} player={} seq={} peers={} history={}", req.lobby_id, player_name, sequence, others.len(), FRAME_HISTORY_CAPACITY);
    }
    Ok(Json(others))
}

async fn websocket_handler(
    State(state): State<AppState>,
    Query(query): Query<WsQuery>,
    ws: WebSocketUpgrade,
) -> Response {
    let Some(player_name) = clean_name(&query.player_name) else {
        return (axum::http::StatusCode::BAD_REQUEST, "Invalid player name").into_response();
    };
    {
        let mut data = state.write().await;
        let Some(lobby) = data.lobbies.get_mut(&query.lobby_id) else {
            return (axum::http::StatusCode::GONE, "Lobby not found").into_response();
        };
        if !lobby.players.iter().any(|name| name == &player_name) {
            return (axum::http::StatusCode::FORBIDDEN, "Player is not a member of this lobby").into_response();
        }
        lobby.last_seen.insert(player_name.clone(), now_ms());
    }
    println!("[WS][OPEN] lobby={} player={}", query.lobby_id, player_name);
    ws.on_upgrade(move |socket| websocket_session(socket, state, query.lobby_id, player_name))
}

async fn websocket_session(socket: WebSocket, state: AppState, lobby_id: String, player_name: String) {
    let (mut sender, mut receiver) = socket.split();
    let mut ticker = interval(Duration::from_millis(SNAPSHOT_INTERVAL_MS));
    ticker.set_missed_tick_behavior(MissedTickBehavior::Delay);
    // Per-connection cursors: send a short priming history once, then only new frames.
    let mut last_sent: HashMap<String, u64> = HashMap::new();
    loop {
        tokio::select! {
            incoming = receiver.next() => {
                match incoming {
                    Some(Ok(Message::Text(text))) => {
                        let Ok(position) = serde_json::from_str::<WsPosition>(text.as_str()) else {
                            println!("[WS][BAD_JSON] lobby={} player={}", lobby_id, player_name);
                            continue;
                        };
                        if validate_position(position.x, position.y, position.rotation).is_err() {
                            println!("[WS][BAD_POSITION] lobby={} player={}", lobby_id, player_name);
                            continue;
                        }
                        let now = now_ms();
                        let mut data = state.write().await;
                        let Some(lobby) = data.lobbies.get_mut(&lobby_id) else { break; };
                        if !lobby.players.iter().any(|name| name == &player_name) { break; }
                        lobby.last_seen.insert(player_name.clone(), now);
                        record_position(lobby, &player_name, position.x, position.y, position.paused, position.rotation, now);
                    }
                    Some(Ok(Message::Close(_))) | None | Some(Err(_)) => break,
                    Some(Ok(_)) => {}
                }
            }
            _ = ticker.tick() => {
                let payload = {
                    let now = now_ms();
                    let mut data = state.write().await;
                    let Some(lobby) = data.lobbies.get_mut(&lobby_id) else { break; };
                    if !lobby.players.iter().any(|name| name == &player_name) { break; }
                    lobby.last_seen.insert(player_name.clone(), now);
                    lobby.positions.retain(|_, pos| now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS);
                    let peers = collect_remote_players_since(lobby, &player_name, now, &mut last_sent);
                    match serde_json::to_string(&peers) {
                        Ok(payload) => payload,
                        Err(error) => {
                            println!("[WS][SERIALIZE_FAIL] lobby={} error={}", lobby_id, error);
                            continue;
                        }
                    }
                };
                if sender.send(Message::Text(payload.into())).await.is_err() { break; }
            }
        }
    }
    println!("[WS][CLOSE] lobby={} player={}", lobby_id, player_name);
}

fn validate_position(x: f64, y: f64, rotation: f64) -> Result<(), (axum::http::StatusCode, String)> {
    if !x.is_finite() || !y.is_finite() || !rotation.is_finite()
        || x.abs() > MAX_COORDINATE || y.abs() > MAX_COORDINATE || rotation.abs() > 100_000.0 {
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player coordinates or rotation".to_string()));
    }
    Ok(())
}

fn record_position(lobby: &mut Lobby, player_name: &str, x: f64, y: f64, paused: bool, rotation: f64, now: u64) -> u64 {
    let position = lobby.positions.entry(player_name.to_string()).or_insert_with(|| PlayerPosition {
        x, y, paused, rotation, last_seen_ms: now, sequence: 0, frames: VecDeque::new(),
    });
    position.sequence = position.sequence.saturating_add(1);
    position.x = x;
    position.y = y;
    position.paused = paused;
    position.rotation = rotation;
    position.last_seen_ms = now;
    position.frames.push_back(PositionFrame {
        x, y, paused, rotation, sequence: position.sequence, received_at: Instant::now(),
    });
    while position.frames.len() > FRAME_HISTORY_CAPACITY {
        position.frames.pop_front();
    }
    position.sequence
}

fn collect_remote_players(lobby: &Lobby, current_player: &str, now: u64) -> Vec<RemotePlayer> {
    let frame_now = Instant::now();
    lobby.positions.iter()
        .filter(|(name, pos)| name.as_str() != current_player
            && now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS)
        .map(|(name, pos)| RemotePlayer {
            name: name.clone(),
            x: pos.x,
            y: pos.y,
            paused: pos.paused,
            rotation: pos.rotation,
            sequence: pos.sequence,
            age_ms: now.saturating_sub(pos.last_seen_ms),
            // HTTP fallback is deliberately compact; the complete 64-frame ring
            // remains on the server and WSS streams only new samples.
            frames: pos.frames.iter().skip(pos.frames.len().saturating_sub(8)).map(|frame| RemoteFrame {
                x: frame.x,
                y: frame.y,
                paused: frame.paused,
                rotation: frame.rotation,
                sequence: frame.sequence,
                age_ms: frame_now.saturating_duration_since(frame.received_at).as_millis() as u64,
            }).collect(),
        })
        .collect()
}

fn collect_remote_players_since(
    lobby: &Lobby,
    current_player: &str,
    now: u64,
    last_sent: &mut HashMap<String, u64>,
) -> Vec<RemotePlayer> {
    let frame_now = Instant::now();
    let mut active = HashSet::new();
    let mut players = Vec::new();
    for (name, pos) in &lobby.positions {
        if name == current_player || now.saturating_sub(pos.last_seen_ms) > POSITION_TIMEOUT_MS {
            continue;
        }
        active.insert(name.clone());
        let cursor = last_sent.entry(name.clone()).or_insert(0);
        let selected: Vec<&PositionFrame> = if *cursor == 0 {
            let start = pos.frames.len().saturating_sub(8);
            pos.frames.iter().skip(start).collect()
        } else {
            pos.frames.iter().filter(|frame| frame.sequence > *cursor).collect()
        };
        if let Some(last) = selected.last() {
            *cursor = last.sequence;
        }
        players.push(RemotePlayer {
            name: name.clone(),
            x: pos.x,
            y: pos.y,
            paused: pos.paused,
            rotation: pos.rotation,
            sequence: pos.sequence,
            age_ms: now.saturating_sub(pos.last_seen_ms),
            frames: selected.into_iter().map(|frame| RemoteFrame {
                x: frame.x,
                y: frame.y,
                paused: frame.paused,
                rotation: frame.rotation,
                sequence: frame.sequence,
                age_ms: frame_now.saturating_duration_since(frame.received_at).as_millis() as u64,
            }).collect(),
        });
    }
    last_sent.retain(|name, _| active.contains(name));
    players
}

fn cleanup_stale_lobbies(data: &mut AppData, now: u64) {
    let mut remove_ids = Vec::new();
    for (id, lobby) in data.lobbies.iter_mut() {
        let before_players = lobby.players.len();
        let seen = &lobby.last_seen;
        lobby.players.retain(|name| seen.get(name)
            .is_some_and(|last_seen| now.saturating_sub(*last_seen) <= MEMBER_TIMEOUT_MS));
        if lobby.players.len() != before_players {
            println!("[CLEANUP][STALE_MEMBERS] lobby={} timeout_ms={} old_player_count={} new_players={:?}", id, MEMBER_TIMEOUT_MS, before_players, lobby.players);
        }
        let active: HashSet<String> = lobby.players.iter().cloned().collect();
        lobby.last_seen.retain(|name, last_seen| active.contains(name)
            && now.saturating_sub(*last_seen) <= MEMBER_TIMEOUT_MS);
        let before_positions = lobby.positions.len();
        lobby.positions.retain(|name, pos| active.contains(name)
            && now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS);
        if lobby.positions.len() != before_positions {
            println!("[CLEANUP] lobby={} positions {} -> {}", id, before_positions, lobby.positions.len());
        }
        if lobby.players.is_empty() || !active.contains(&lobby.admin_name) {
            remove_ids.push(id.clone());
        }
    }
    for id in remove_ids {
        data.lobbies.remove(&id);
        println!("[LOBBY][EXPIRED] removed inactive lobby id={} reason=admin_or_all_members_stale timeout_ms={}", id, MEMBER_TIMEOUT_MS);
    }
}

fn clean_name(value: &str) -> Option<String> {
    let name = value.trim();
    let count = name.chars().count();
    if count == 0 || count > MAX_NAME_CHARS || name.chars().any(char::is_control) { return None; }
    Some(name.to_string())
}

fn clean_lobby_name(value: &str) -> Option<String> {
    let name = value.trim();
    let count = name.chars().count();
    if count == 0 || count > MAX_LOBBY_NAME_CHARS || name.chars().any(char::is_control) { return None; }
    Some(name.to_string())
}

fn slugify(value: &str) -> String {
    let slug: String = value.chars().filter(|c| c.is_ascii_alphanumeric())
        .take(16).collect::<String>().to_lowercase();
    if slug.is_empty() { "lobby".to_string() } else { slug }
}

fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_millis() as u64
}
