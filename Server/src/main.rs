use axum::{
    extract::{DefaultBodyLimit, State},
    http::StatusCode,
    response::IntoResponse,
    routing::{get, post},
    Json, Router,
};
use serde::{Deserialize, Serialize};
use std::{
    collections::{HashMap, HashSet},
    net::SocketAddr,
    sync::{
        atomic::{AtomicU64, Ordering},
        Arc,
    },
    time::{SystemTime, UNIX_EPOCH},
};
use tokio::{net::TcpListener, sync::RwLock};

const MAX_NAME_CHARS: usize = 32;
const MAX_LOBBY_NAME_CHARS: usize = 40;
const MIN_PLAYERS: u32 = 2;
const MAX_PLAYERS: u32 = 64;
const MEMBER_TIMEOUT_MS: u64 = 20_000;
const POSITION_TIMEOUT_MS: u64 = 2_500;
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
}

#[derive(Debug, Clone)]
struct PlayerPosition {
    x: f64,
    y: f64,
    paused: bool,
    last_seen_ms: u64,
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
    // Backward compatibility with the first client version.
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
}

#[tokio::main]
async fn main() {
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
        .layer(DefaultBodyLimit::max(16 * 1024))
        .with_state(state);

    let port = std::env::var("PORT")
        .ok()
        .and_then(|value| value.parse::<u16>().ok())
        .unwrap_or(10_000);
    let addr = SocketAddr::from(([0, 0, 0, 0], port));
    let listener = TcpListener::bind(addr)
        .await
        .expect("Failed to bind HTTP listener");

    println!("[SERVER] GlobedPlus API listening on http://{}", addr);
    axum::serve(listener, app)
        .await
        .expect("HTTP server stopped unexpectedly");
}

async fn health() -> &'static str {
    "ok"
}

async fn register_user(
    State(state): State<AppState>,
    Json(req): Json<RegisterRequest>,
) -> impl IntoResponse {
    let Some(name) = clean_name(&req.player_name) else {
        return (StatusCode::BAD_REQUEST, "Invalid username").into_response();
    };
    let key = name.to_lowercase();
    let mut data = state.write().await;
    if !data.registered_users.insert(key) {
        return (StatusCode::CONFLICT, "Username already registered").into_response();
    }
    println!("[REGISTER] {}", name);
    (StatusCode::OK, "Registered successfully").into_response()
}

async fn unregister_user(
    State(state): State<AppState>,
    Json(req): Json<RegisterRequest>,
) -> StatusCode {
    let key = req.player_name.trim().to_lowercase();
    if key.is_empty() {
        return StatusCode::BAD_REQUEST;
    }
    let mut data = state.write().await;
    data.registered_users.remove(&key);
    StatusCode::OK
}

async fn get_lobbies(State(state): State<AppState>) -> Json<Vec<Lobby>> {
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);
    let mut lobbies: Vec<Lobby> = data.lobbies.values().cloned().collect();
    lobbies.sort_by(|a, b| a.name.to_lowercase().cmp(&b.name.to_lowercase()));
    Json(lobbies)
}

async fn create_lobby(
    State(state): State<AppState>,
    Json(req): Json<CreateLobbyRequest>,
) -> Result<Json<Lobby>, (StatusCode, String)> {
    let name = clean_lobby_name(&req.name)
        .ok_or_else(|| (StatusCode::BAD_REQUEST, "Invalid lobby name".to_string()))?;
    if !(MIN_PLAYERS..=MAX_PLAYERS).contains(&req.max_players) {
        return Err((
            StatusCode::BAD_REQUEST,
            format!("max_players must be between {MIN_PLAYERS} and {MAX_PLAYERS}"),
        ));
    }

    let requested_player = if req.player_name.trim().is_empty() {
        req.players.first().map(String::as_str).unwrap_or("")
    } else {
        req.player_name.as_str()
    };
    let player_name = clean_name(requested_player)
        .ok_or_else(|| (StatusCode::BAD_REQUEST, "Invalid player name".to_string()))?;

    let now = now_ms();
    let sequence = NEXT_LOBBY_ID.fetch_add(1, Ordering::Relaxed);
    let slug = slugify(&name);
    let id = format!("{}-{}-{}", slug, now, sequence);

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
    };
    lobby.last_seen.insert(player_name, now);

    let mut data = state.write().await;
    data.lobbies.insert(id, lobby.clone());
    println!("[LOBBY] Created {} ({})", lobby.name, lobby.id);
    Ok(Json(lobby))
}

async fn join_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> Result<Json<Lobby>, (StatusCode, String)> {
    let player_name = clean_name(&req.player_name)
        .ok_or_else(|| (StatusCode::BAD_REQUEST, "Invalid player name".to_string()))?;
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);

    let lobby = data
        .lobbies
        .get_mut(&req.lobby_id)
        .ok_or_else(|| (StatusCode::NOT_FOUND, "Lobby not found".to_string()))?;

    if lobby.players.iter().any(|name| name == &player_name) {
        lobby.last_seen.insert(player_name, now);
        return Ok(Json(lobby.clone()));
    }
    if lobby.players.len() >= lobby.max_players as usize {
        return Err((StatusCode::CONFLICT, "Lobby is full".to_string()));
    }

    lobby.players.push(player_name.clone());
    lobby.last_seen.insert(player_name.clone(), now);
    println!("[LOBBY] {} joined {}", player_name, lobby.id);
    Ok(Json(lobby.clone()))
}

async fn leave_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> impl IntoResponse {
    let mut data = state.write().await;
    let mut remove_lobby = false;

    if let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) {
        lobby.players.retain(|name| name != &req.player_name);
        lobby.positions.remove(&req.player_name);
        lobby.last_seen.remove(&req.player_name);
        remove_lobby = lobby.admin_name == req.player_name || lobby.players.is_empty();
    }

    if remove_lobby {
        data.lobbies.remove(&req.lobby_id);
        println!("[LOBBY] Closed {}", req.lobby_id);
    }
    StatusCode::OK
}

async fn update_state(
    State(state): State<AppState>,
    Json(req): Json<StateUpdate>,
) -> Result<Json<Lobby>, (StatusCode, String)> {
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);

    let lobby = data
        .lobbies
        .get_mut(&req.lobby_id)
        .ok_or_else(|| (StatusCode::NOT_FOUND, "Lobby not found".to_string()))?;
    if lobby.admin_name != req.player_name {
        return Err((StatusCode::FORBIDDEN, "Only the lobby admin can change level state".to_string()));
    }

    lobby.in_level = req.in_level;
    lobby.admin_level_id = if req.in_level { req.level_id } else { 0 };
    lobby.last_seen.insert(req.player_name.clone(), now);
    println!(
        "[STATE] admin={} in_level={} level_id={}",
        req.player_name, lobby.in_level, lobby.admin_level_id
    );
    Ok(Json(lobby.clone()))
}

async fn ping_lobby(
    State(state): State<AppState>,
    Json(req): Json<JoinRequest>,
) -> Json<Option<Lobby>> {
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);

    let Some(lobby) = data.lobbies.get_mut(&req.lobby_id) else {
        return Json(None);
    };
    if !lobby.players.iter().any(|name| name == &req.player_name) {
        return Json(None);
    }

    lobby.last_seen.insert(req.player_name, now);
    Json(Some(lobby.clone()))
}

async fn sync_position(
    State(state): State<AppState>,
    Json(req): Json<SyncData>,
) -> Result<Json<Vec<RemotePlayer>>, (StatusCode, String)> {
    if !req.x.is_finite()
        || !req.y.is_finite()
        || req.x.abs() > MAX_COORDINATE
        || req.y.abs() > MAX_COORDINATE
    {
        return Err((StatusCode::BAD_REQUEST, "Invalid player coordinates".to_string()));
    }
    let player_name = clean_name(&req.player_name)
        .ok_or_else(|| (StatusCode::BAD_REQUEST, "Invalid player name".to_string()))?;
    let now = now_ms();
    let mut data = state.write().await;
    cleanup_stale_lobbies(&mut data, now);

    let lobby = data
        .lobbies
        .get_mut(&req.lobby_id)
        .ok_or_else(|| (StatusCode::NOT_FOUND, "Lobby not found".to_string()))?;
    if !lobby.players.iter().any(|name| name == &player_name) {
        return Err((StatusCode::FORBIDDEN, "Player is not a member of this lobby".to_string()));
    }

    lobby.last_seen.insert(player_name.clone(), now);
    lobby.positions.insert(
        player_name.clone(),
        PlayerPosition {
            x: req.x,
            y: req.y,
            paused: req.paused,
            last_seen_ms: now,
        },
    );

    let others = lobby
        .positions
        .iter()
        .filter(|(name, position)| {
            name.as_str() != player_name.as_str()
                && now.saturating_sub(position.last_seen_ms) <= POSITION_TIMEOUT_MS
        })
        .map(|(name, position)| RemotePlayer {
            name: name.clone(),
            x: position.x,
            y: position.y,
            paused: position.paused,
        })
        .collect();

    Ok(Json(others))
}

fn cleanup_stale_lobbies(data: &mut AppData, now: u64) {
    let mut remove_ids = Vec::new();
    for (id, lobby) in data.lobbies.iter_mut() {
        let member_seen = &lobby.last_seen;
        lobby.players.retain(|name| {
            member_seen
                .get(name)
                .is_some_and(|last_seen| now.saturating_sub(*last_seen) <= MEMBER_TIMEOUT_MS)
        });

        let active_players: HashSet<String> = lobby.players.iter().cloned().collect();
        lobby.last_seen.retain(|name, last_seen| {
            active_players.contains(name)
                && now.saturating_sub(*last_seen) <= MEMBER_TIMEOUT_MS
        });
        lobby.positions.retain(|name, position| {
            active_players.contains(name)
                && now.saturating_sub(position.last_seen_ms) <= POSITION_TIMEOUT_MS
        });

        if lobby.players.is_empty() || !active_players.contains(&lobby.admin_name) {
            remove_ids.push(id.clone());
        }
    }
    for id in remove_ids {
        data.lobbies.remove(&id);
        println!("[LOBBY] Removed inactive lobby {}", id);
    }
}

fn clean_name(value: &str) -> Option<String> {
    let name = value.trim();
    let count = name.chars().count();
    if count == 0 || count > MAX_NAME_CHARS || name.chars().any(char::is_control) {
        return None;
    }
    Some(name.to_string())
}

fn clean_lobby_name(value: &str) -> Option<String> {
    let name = value.trim();
    let count = name.chars().count();
    if count == 0 || count > MAX_LOBBY_NAME_CHARS || name.chars().any(char::is_control) {
        return None;
    }
    Some(name.to_string())
}

fn slugify(value: &str) -> String {
    let slug: String = value
        .chars()
        .filter(|character| character.is_ascii_alphanumeric())
        .take(16)
        .collect::<String>()
        .to_lowercase();
    if slug.is_empty() { "lobby".to_string() } else { slug }
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}
