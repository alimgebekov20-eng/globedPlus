use axum::{
    extract::{DefaultBodyLimit, Request, State},
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::{get, post},
    Json, Router,
};
use serde::{Deserialize, Serialize};
use std::{
    collections::{HashMap, HashSet},
    net::SocketAddr,
    sync::{atomic::{AtomicU64, Ordering}, Arc},
    time::{Instant, SystemTime, UNIX_EPOCH},
};
use tokio::{net::TcpListener, sync::RwLock};

const BUILD_ID: &str = "globedplus-api-2026-12-02-d";
const MAX_NAME_CHARS: usize = 32;
const MAX_LOBBY_NAME_CHARS: usize = 40;
const MIN_PLAYERS: u32 = 2;
const MAX_PLAYERS: u32 = 64;
const MEMBER_TIMEOUT_MS: u64 = 120_000;
const POSITION_TIMEOUT_MS: u64 = 12_000;
const MAX_COORDINATE: f64 = 100_000.0;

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
    #[serde(skip)]
    positions: HashMap<String, PlayerPosition>,
    #[serde(skip)]
    last_seen: HashMap<String, u64>,
    #[serde(skip)]
    admin_state_revision: u64,
}

#[derive(Debug, Clone)]
struct PlayerPosition {
    x: f64,
    y: f64,
    paused: bool,
    last_seen_ms: u64,
    sync_count: u64,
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
}

#[derive(Debug, Deserialize)]
struct SyncData {
    lobby_id: String,
    player_name: String,
    x: f64,
    y: f64,
    paused: bool,
}

#[derive(Debug, Serialize)]
struct RemotePlayer {
    name: String,
    x: f64,
    y: f64,
    paused: bool,
    sequence: u64,
    age_ms: u64,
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
    println!("[BOOT] /sync returns per-peer sequence and server-computed age_ms for snapshot interpolation");

    let state: AppState = Arc::new(RwLock::new(AppData::default()));
    let app = Router::new()
        .route("/health", get(health))
        .route("/register", post(register_user))
        .route("/unregister", post(unregister_user))
        .route("/lobbies", get(get_lobbies).post(create_lobby))
        .route("/join", post(join_lobby))
        .route("/leave", post(leave_lobby))
        .route("/update_state", post(update_state))
        .route("/ping", post(ping_lobby))
        .route("/sync", post(sync_position))
        .fallback(route_not_found)
        .layer(DefaultBodyLimit::max(16 * 1024))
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
            "/update_state", "/ping", "/sync",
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

    if req.revision != 0 {
        lobby.admin_state_revision = req.revision;
    }
    lobby.in_level = req.in_level;
    lobby.admin_level_id = if req.in_level { req.level_id } else { 0 };
    println!(
        "[STATE][OK] admin={} revision={} in_level={} level_id={} members={:?}",
        req.player_name, req.revision, lobby.in_level, lobby.admin_level_id, lobby.players
    );
    Ok(Json(lobby.clone()))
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
    if !req.x.is_finite() || !req.y.is_finite() || req.x.abs() > MAX_COORDINATE || req.y.abs() > MAX_COORDINATE {
        println!("[SYNC][REJECT] invalid coords player={} x={} y={}", req.player_name, req.x, req.y);
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player coordinates".to_string()));
    }
    let Some(player_name) = clean_name(&req.player_name) else {
        println!("[SYNC][REJECT] invalid player name={:?}", req.player_name);
        return Err((axum::http::StatusCode::BAD_REQUEST, "Invalid player name".to_string()));
    };

    let now = now_ms();
    let mut data = state.write().await;
    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        println!("[SYNC][LOBBY_GONE] id={} player={} build={}", req.lobby_id, player_name, BUILD_ID);
        return Err((axum::http::StatusCode::GONE, "Lobby expired or was closed; create/join a lobby again".to_string()));
    };
    if !lobby.players.iter().any(|name| name == &player_name) {
        println!("[SYNC][NOT_MEMBER] player={} lobby={} roster={:?}", player_name, req.lobby_id, lobby.players);
        return Err((axum::http::StatusCode::FORBIDDEN, "Player is not a member of this lobby".to_string()));
    }

    // CRITICAL: the /sync request itself renews this player's membership.
    // The old implementation pruned stale sessions BEFORE updating last_seen,
    // so the first packet after the 20s timeout could delete the active lobby
    // and receive 404. There is deliberately no member cleanup on the hot path.
    lobby.last_seen.insert(player_name.clone(), now);

    let position = lobby.positions.entry(player_name.clone()).or_insert(PlayerPosition {
        x: req.x,
        y: req.y,
        paused: req.paused,
        last_seen_ms: now,
        sync_count: 0,
    });
    position.x = req.x;
    position.y = req.y;
    position.paused = req.paused;
    position.last_seen_ms = now;
    position.sync_count += 1;
    let sync_count = position.sync_count;

    // Expire only stale position samples, not the lobby membership itself.
    lobby.positions.retain(|_, pos| now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS);
    let others: Vec<RemotePlayer> = lobby.positions.iter()
        .filter(|(name, pos)| name.as_str() != player_name.as_str()
            && now.saturating_sub(pos.last_seen_ms) <= POSITION_TIMEOUT_MS)
        .map(|(name, pos)| RemotePlayer {
            name: name.clone(),
            x: pos.x,
            y: pos.y,
            paused: pos.paused,
            sequence: pos.sync_count,
            age_ms: now.saturating_sub(pos.last_seen_ms),
        })
        .collect();

    if sync_count == 1 || sync_count % 10 == 0 {
        let peer_info = others.iter().map(|p| {
            format!("{}@({:.1},{:.1}) paused={} seq={} age={}ms", p.name, p.x, p.y, p.paused, p.sequence, p.age_ms)
        }).collect::<Vec<_>>().join(", ");
        println!(
            "[SYNC][OK] lobby={} player={} count={} pos=({:.1},{:.1}) paused={} members={:?} stored_positions={} peers={} [{}] heartbeat=refreshed",
            req.lobby_id, player_name, sync_count, req.x, req.y, req.paused,
            lobby.players, lobby.positions.len(), others.len(), peer_info
        );
    }
    Ok(Json(others))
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
