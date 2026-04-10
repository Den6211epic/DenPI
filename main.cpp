#define WIN32_LEAN_AND_MEAN
#define WINSOCKAPI

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <ctime>

#ifdef GEODE_IS_WINDOWS
#include <windows.h>
#include <winsock.h>
#pragma comment(lib, "wsock32.lib")
using SocketType = SOCKET;
#define SOCK_INVALID INVALID_SOCKET
inline void closeSocket(SocketType s) { closesocket(s); }

static bool ensureSocketsReady() {
    static bool initialized = false;
    static bool ok = false;
    if (!initialized) {
        WSADATA wsaData{};
        ok = WSAStartup(MAKEWORD(1, 1), &wsaData) == 0;
        initialized = true;
    }
    return ok;
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
using SocketType = int;
#define SOCK_INVALID (-1)
inline void closeSocket(SocketType s) { ::close(s); }
static bool ensureSocketsReady() { return true; }
#endif

using namespace geode::prelude;

static int loadOrInitPort() {
    auto saved = Mod::get()->getSavedValue<int>("denpi-port", -1);
    if (saved >= 49152 && saved <= 65535) return saved;
    std::srand((unsigned int)std::time(nullptr));
    int fresh = 49152 + std::rand() % (65535 - 49152 + 1);
    Mod::get()->setSavedValue<int>("denpi-port", fresh);
    return fresh;
}

static std::string trimString(std::string s) {
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](unsigned char c){ return !std::isspace(c); }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](unsigned char c){ return !std::isspace(c); }).base(), s.end());
    return s;
}

static std::string escapeJson(const std::string& s) {
    std::string o;
    for (char c : s) {
        if      (c == '"')  o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o += c;
    }
    return o;
}

struct PlayerStats {
    std::atomic<int>   clicks{ 0 };
    std::atomic<int>   jumps{ 0 };
    std::atomic<float> x{ 0.f };
    std::atomic<float> y{ 0.f };
    std::atomic<bool>  dead{ false };
    std::atomic<bool>  mini{ false };
    std::atomic<bool>  upsideDown{ false };
    char gamemode[32]{ "cube" };
};

struct GameState {
    std::atomic<bool>  inLevel{ false };
    std::atomic<bool>  inPause{ false };
    std::atomic<bool>  isPractice{ false };
    std::atomic<int>   attempt{ -1 };
    std::atomic<int>   percentage{ -1 };
    std::atomic<int>   bestPct{ 0 };
    std::atomic<int>   coinsCollected{ 0 };
    std::atomic<float> gameSpeed{ 1.f };
    std::atomic<int>   levelId{ -1 };
    char levelName[256]{};
    char levelAuthor[256]{};
    std::atomic<int> bgR{ 0 }, bgG{ 0 }, bgB{ 0 };
    std::atomic<int> grR{ 0 }, grG{ 0 }, grB{ 0 };
    std::atomic<int> iconCube{ 0 }, iconShip{ 0 }, iconBall{ 0 }, iconUfo{ 0 };
    std::atomic<int> iconWave{ 0 }, iconRobot{ 0 }, iconSpider{ 0 }, iconSwing{ 0 };
    PlayerStats p1;
    PlayerStats p2;
};

static GameState g_state;

static void copyStringSafe(char* dst, size_t size, const std::string& src) {
    if (!dst || size == 0) return;
    std::snprintf(dst, size, "%s", src.c_str());
}

static void copyCStringSafe(char* dst, size_t size, const char* src) {
    if (!dst || size == 0) return;
    std::snprintf(dst, size, "%s", src ? src : "");
}

static void setGamemodeFor(PlayerStats& ps, PlayerObject* pl) {
    if (!pl) { copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "none"); return; }
    if      (pl->m_isShip)   copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "ship");
    else if (pl->m_isBall)   copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "ball");
    else if (pl->m_isBird)   copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "ufo");
    else if (pl->m_isDart)   copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "wave");
    else if (pl->m_isRobot)  copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "robot");
    else if (pl->m_isSpider) copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "spider");
    else if (pl->m_isSwing)  copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "swing");
    else                     copyCStringSafe(ps.gamemode, sizeof(ps.gamemode), "cube");
}

static void updatePlayerSnapshot(PlayerStats& ps, PlayerObject* pl) {
    if (!pl) return;
    ps.x          = pl->getPositionX();
    ps.y          = pl->getPositionY();
    ps.upsideDown = pl->m_isUpsideDown;
    ps.mini       = pl->m_vehicleSize < 0.9f;
    setGamemodeFor(ps, pl);
}

static void updateLiveColors(PlayLayer* layer) {
    if (!layer || !layer->m_effectManager) return;

    ColorAction* bg = layer->m_effectManager->getColorAction(1000);
    if (bg) {
        g_state.bgR = bg->m_color.r;
        g_state.bgG = bg->m_color.g;
        g_state.bgB = bg->m_color.b;
    }

    ColorAction* gr = layer->m_effectManager->getColorAction(1001);
    if (gr) {
        g_state.grR = gr->m_color.r;
        g_state.grG = gr->m_color.g;
        g_state.grB = gr->m_color.b;
    }
}

static std::string buildJson() {
    char bgHex[10], grHex[10];
    std::snprintf(bgHex, sizeof(bgHex), "#%02X%02X%02X",
        g_state.bgR.load(), g_state.bgG.load(), g_state.bgB.load());
    std::snprintf(grHex, sizeof(grHex), "#%02X%02X%02X",
        g_state.grR.load(), g_state.grG.load(), g_state.grB.load());

    std::ostringstream j;
    j << "{"
      << "\"in-level\":"        << (g_state.inLevel.load()    ? "true":"false") << ","
      << "\"in-pause\":"        << (g_state.inPause.load()    ? "true":"false") << ","
      << "\"is-practice\":"     << (g_state.isPractice.load() ? "true":"false") << ","
      << "\"attempt\":"         << g_state.attempt.load()      << ","
      << "\"percentage\":"      << g_state.percentage.load()   << ","
      << "\"best-percentage\":" << g_state.bestPct.load()      << ","
      << "\"coins-collected\":" << g_state.coinsCollected.load()<< ","
      << "\"game-speed\":"      << g_state.gameSpeed.load()    << ","
      << "\"level-id\":"        << g_state.levelId.load()      << ","
      << "\"level-name\":\""    << escapeJson(g_state.levelName)   << "\","
      << "\"level-author\":\""  << escapeJson(g_state.levelAuthor) << "\","
      << "\"bg-color-rgb\":["   << g_state.bgR.load() << "," << g_state.bgG.load() << "," << g_state.bgB.load() << "],"
      << "\"bg-color-hex\":\""  << bgHex << "\","
      << "\"ground-color-rgb\":[" << g_state.grR.load() << "," << g_state.grG.load() << "," << g_state.grB.load() << "],"
      << "\"ground-color-hex\":\"" << grHex << "\","
      << "\"icon-kit\":["
        << g_state.iconCube.load()   << "," << g_state.iconShip.load()   << ","
        << g_state.iconBall.load()   << "," << g_state.iconUfo.load()    << ","
        << g_state.iconWave.load()   << "," << g_state.iconRobot.load()  << ","
        << g_state.iconSpider.load() << "," << g_state.iconSwing.load()  << "],"
      << "\"is-dead\":"         << (g_state.p1.dead.load()       ? "true":"false") << ","
      << "\"clicks\":"          << g_state.p1.clicks.load()  << ","
      << "\"jumps\":"           << g_state.p1.jumps.load()   << ","
      << "\"player-x\":"        << g_state.p1.x.load()       << ","
      << "\"player-y\":"        << g_state.p1.y.load()       << ","
      << "\"is-mini\":"         << (g_state.p1.mini.load()       ? "true":"false") << ","
      << "\"gravity-flipped\":" << (g_state.p1.upsideDown.load() ? "true":"false") << ","
      << "\"gamemode\":\""      << escapeJson(g_state.p1.gamemode) << "\""
      << "}";
    return j.str();
}

static const std::string APP_HTML = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>DenPI</title>
<style>
@import url('https://fonts.googleapis.com/css2?family=Inter:wght@300;400;500;600;700&family=JetBrains+Mono:wght@400;600&display=swap');
*,*::before,*::after{box-sizing:border-box;margin:0;padding:0}
:root{
--bg:#0f0f13;--surface:#18181f;--surface2:#22222c;--border:#2e2e3e;
--text:#e8e8f0;--muted:#8a8aa8;--green:#4ade80;--red:#f87171;--blue:#60a5fa;
--yellow:#fbbf24;--purple:#a78bfa;--teal:#2dd4bf;--orange:#fb923c;
}
html,body{height:100%;background:var(--bg);color:var(--text);font-family:Inter,sans-serif;font-size:14px;line-height:1.5}
body{display:grid;grid-template-rows:auto auto 1fr auto;min-height:100vh}
header{display:flex;align-items:center;justify-content:space-between;padding:14px 24px;border-bottom:1px solid var(--border);background:var(--surface)}
.logo{display:flex;align-items:center;gap:10px;font-weight:700;font-size:16px}
.logo-dot{width:10px;height:10px;border-radius:50%;background:var(--green);transition:background .3s}
.topnav{display:flex;gap:8px;padding:10px 24px;border-bottom:1px solid var(--border);background:var(--surface2)}
.topnav a{color:var(--text);text-decoration:none;padding:8px 12px;border-radius:8px;cursor:pointer}
.topnav a.active{background:rgba(96,165,250,.12);border:1px solid rgba(96,165,250,.25);color:var(--blue)}
.page-home{padding:40px 24px}
main{padding:20px 24px;display:grid;gap:16px;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));align-content:start}
.card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:16px}
.card-title{font-size:10px;font-weight:600;letter-spacing:1px;text-transform:uppercase;color:var(--muted);margin-bottom:12px}
.card-wide{grid-column:1/-1}
.kpi-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(120px,1fr));gap:10px}
.kpi{background:var(--surface2);border-radius:8px;padding:12px;display:flex;flex-direction:column;gap:4px}
.kpi-label{font-size:10px;color:var(--muted);font-weight:500;letter-spacing:.5px;text-transform:uppercase}
.kpi-value{font-family:'JetBrains Mono',monospace;font-size:20px;font-weight:600}
.pill{display:inline-flex;align-items:center;gap:6px;padding:4px 10px;border-radius:999px;font-size:11px;font-weight:600}
.pill.on{background:rgba(74,222,128,.12);color:var(--green)}
.pill.off{background:rgba(113,113,122,.12);color:#b5b5c5}
.pill.warn{background:rgba(248,113,113,.12);color:var(--red)}
.color-block{margin-bottom:14px}
.color-block:last-child{margin-bottom:0}
.color-block-label{font-size:10px;color:var(--muted);text-transform:uppercase;letter-spacing:.5px;margin-bottom:6px;font-weight:600}
.color-row{display:flex;align-items:center;gap:12px}
.swatch{width:44px;height:44px;border-radius:10px;border:1px solid var(--border);transition:background .08s;flex-shrink:0}
.color-info{font-family:'JetBrains Mono',monospace}
.color-info .hex{font-size:15px;font-weight:600;letter-spacing:.5px}
.color-info .rgb{font-size:11px;color:var(--muted);margin-top:2px}
.icon-grid{display:grid;grid-template-columns:repeat(4,1fr);gap:8px}
.icon-slot{background:var(--surface2);border-radius:8px;padding:8px;text-align:center}
.icon-slot-label{font-size:9px;color:var(--muted);text-transform:uppercase;margin-bottom:4px}
.icon-slot-val{font-family:'JetBrains Mono',monospace;font-size:16px;font-weight:600;color:var(--purple)}
.progress-wrap{margin-top:8px;background:var(--surface2);border-radius:999px;height:8px;overflow:hidden}
.progress-fill{height:100%;background:linear-gradient(90deg,var(--teal),var(--blue));border-radius:999px;transition:width .12s ease}
pre.jsonbox{white-space:pre-wrap;word-break:break-word;background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:16px;font-family:'JetBrains Mono',monospace;color:var(--teal)}
code{font-family:'JetBrains Mono',monospace;color:var(--teal)}
.home-copy{color:var(--muted);max-width:72rem}
.home-copy h1{font-size:28px;color:var(--text);margin-bottom:16px}
.home-copy h2{font-size:20px;color:var(--text);margin-top:28px;margin-bottom:10px}
.home-copy h3{font-size:16px;color:var(--text);margin-top:14px;margin-bottom:6px}
.home-copy p{margin-bottom:14px}
.home-copy ul{margin-left:18px;margin-bottom:12px}
.home-copy hr{border:0;border-top:1px solid var(--border);margin:18px 0}
.kw-table{width:100%;border-collapse:collapse;margin-top:10px;font-size:13px}
.kw-table th{text-align:left;padding:8px 12px;font-size:10px;font-weight:600;letter-spacing:.8px;text-transform:uppercase;color:var(--muted);border-bottom:1px solid var(--border)}
.kw-table td{padding:8px 12px;border-bottom:1px solid #1e1e28;vertical-align:top}
.kw-table tr:last-child td{border-bottom:none}
.kw-table tr:hover td{background:var(--surface2)}
.kw-table .kw-name{font-family:'JetBrains Mono',monospace;color:var(--teal);font-size:12px}
.kw-table .kw-type{font-family:'JetBrains Mono',monospace;color:var(--purple);font-size:11px}
.kw-table .kw-desc{color:var(--muted)}
</style>
</head>
<body>
<header>
  <div class="logo"><div class="logo-dot" id="logo-dot"></div>DenPI</div>
  <div id="last-update" style="color:#8a8aa8">--</div>
</header>
<nav class="topnav">
  <a id="nav-home"      onclick="activate('home')">Home</a>
  <a id="nav-dashboard" onclick="activate('dashboard')">Dashboard</a>
  <a id="nav-data"      onclick="activate('data')">Data</a>
</nav>

<div id="page-home" class="page-home home-copy" style="display:none">
  <h1>DenPI</h1>
  <p>DenPI is a Geometry Dash mod that exposes real-time game events to Python — letting you react to in-game moments with code. Make your LED strip pulse when you die, match your room lighting to the level's background color, and much more.</p>
  <hr>
  <h2>Getting Started</h2>
  <h3>Step 1 — Install the Mod</h3>
  <p>Click <strong>Install</strong> inside Geometry Dash. After installation, a new button will appear:</p>
  <ul>
    <li>At the <strong>bottom of the main menu</strong></li>
    <li>Inside the <strong>pause menu</strong></li>
  </ul>
  <p>Click it to reveal your <strong>API key</strong>. Keep it safe!</p>
  <hr>
  <h3>Step 2 — Install the Python Package</h3>
  <p>Open your terminal and run:</p>
  <pre class="jsonbox">pip install DenPI</pre>
  <hr>
  <h3>Step 3 — Set Up Your Project</h3>
  <p>Add the following to the <strong>top of your Python file</strong>:</p>
  <pre class="jsonbox">import DenPI

KEY = "your-DenPI-key-here"</pre>
  <hr>
  <h3>Step 4 — Listen for Events</h3>
  <p>Use <code>DenPI.call()</code> with one keyword to listen for game events:</p>
  <pre class="jsonbox">result = DenPI.call(KEY, "keyword1")</pre>
  <h2>Quick Example</h2>
  <pre class="jsonbox">import DenPI
from your_ledstrip_provider import set_led_color

KEY = "your-DenPI-key-here"

while True:
    bg = DenPI.call(KEY, "bg-color-rgb")
    set_led_color(bg)

    if DenPI.call(KEY, "is-dead") == True:
        set_led_color((255, 0, 0))
        while DenPI.call(KEY, "is-dead") == True:
            pass</pre>
  <hr>
  <h2>All Keywords</h2>
  <table class="kw-table">
    <thead><tr><th>Keyword</th><th>Type</th><th>Description</th></tr></thead>
    <tbody>
      <tr><td class="kw-name">in-level</td><td class="kw-type">bool</td><td class="kw-desc">Whether the player is currently inside a level.</td></tr>
      <tr><td class="kw-name">in-pause</td><td class="kw-type">bool</td><td class="kw-desc">Whether the pause menu is currently open.</td></tr>
      <tr><td class="kw-name">is-practice</td><td class="kw-type">bool</td><td class="kw-desc">Whether practice mode is active.</td></tr>
      <tr><td class="kw-name">attempt</td><td class="kw-type">int</td><td class="kw-desc">Current attempt number (1-based, matches the in-game counter). -1 when not in a level.</td></tr>
      <tr><td class="kw-name">percentage</td><td class="kw-type">int</td><td class="kw-desc">Current completion percentage. -1 when not in a level.</td></tr>
      <tr><td class="kw-name">best-percentage</td><td class="kw-type">int</td><td class="kw-desc">Best recorded completion percentage for this level.</td></tr>
      <tr><td class="kw-name">coins-collected</td><td class="kw-type">int</td><td class="kw-desc">Number of coins collected in the current attempt.</td></tr>
      <tr><td class="kw-name">game-speed</td><td class="kw-type">float</td><td class="kw-desc">Current game speed multiplier.</td></tr>
      <tr><td class="kw-name">level-id</td><td class="kw-type">int</td><td class="kw-desc">ID of the current level. -1 when not in a level.</td></tr>
      <tr><td class="kw-name">level-name</td><td class="kw-type">str</td><td class="kw-desc">Name of the current level.</td></tr>
      <tr><td class="kw-name">level-author</td><td class="kw-type">str</td><td class="kw-desc">Creator name of the current level.</td></tr>
      <tr><td class="kw-name">bg-color-rgb</td><td class="kw-type">list[int]</td><td class="kw-desc">Live background color as [R, G, B] integers (0–255).</td></tr>
      <tr><td class="kw-name">bg-color-hex</td><td class="kw-type">str</td><td class="kw-desc">Live background color as a hex string, e.g. "#1A2B3C".</td></tr>
      <tr><td class="kw-name">ground-color-rgb</td><td class="kw-type">list[int]</td><td class="kw-desc">Live ground color as [R, G, B] integers (0–255).</td></tr>
      <tr><td class="kw-name">ground-color-hex</td><td class="kw-type">str</td><td class="kw-desc">Live ground color as a hex string, e.g. "#1A2B3C".</td></tr>
      <tr><td class="kw-name">icon-kit</td><td class="kw-type">list[int]</td><td class="kw-desc">Icon IDs in order: cube, ship, ball, ufo, wave, robot, spider, swing.</td></tr>
      <tr><td class="kw-name">is-dead</td><td class="kw-type">bool</td><td class="kw-desc">Whether the player is currently in a death state.</td></tr>
      <tr><td class="kw-name">clicks</td><td class="kw-type">int</td><td class="kw-desc">Number of click inputs in the current attempt.</td></tr>
      <tr><td class="kw-name">jumps</td><td class="kw-type">int</td><td class="kw-desc">Number of jumps performed in the current attempt.</td></tr>
      <tr><td class="kw-name">player-x</td><td class="kw-type">float</td><td class="kw-desc">Player's current X position in the level.</td></tr>
      <tr><td class="kw-name">player-y</td><td class="kw-type">float</td><td class="kw-desc">Player's current Y position in the level.</td></tr>
      <tr><td class="kw-name">is-mini</td><td class="kw-type">bool</td><td class="kw-desc">Whether the player is currently in mini mode.</td></tr>
      <tr><td class="kw-name">gravity-flipped</td><td class="kw-type">bool</td><td class="kw-desc">Whether the player's gravity is currently flipped.</td></tr>
      <tr><td class="kw-name">gamemode</td><td class="kw-type">str</td><td class="kw-desc">Current gamemode: cube, ship, ball, ufo, wave, robot, spider, or swing.</td></tr>
    </tbody>
  </table>
  <hr>
  <p>&gt; Found a bug? Report it in my <a href="https://discord.gg/tY9kfGUxmp" target="_blank" rel="noopener noreferrer" style="color:var(--purple);text-decoration:none;font-weight:600">Discord server</a>.</p>
</div>

<main id="page-dashboard" style="display:none">
  <div class="card">
    <div class="card-title">Level Status</div>
    <div style="display:flex;flex-wrap:wrap;gap:8px">
      <span class="pill off" id="pill-inlevel">Not in level</span>
      <span class="pill off" id="pill-dead">Alive</span>
      <span class="pill off" id="pill-pause">Playing</span>
      <span class="pill off" id="pill-practice">Practice Mode: Off</span>
    </div>
  </div>
  <div class="card">
    <div class="card-title">Level Info</div>
    <div class="kpi-grid">
      <div class="kpi"><div class="kpi-label">Name</div><div class="kpi-value" id="level-name" style="font-size:14px;font-family:Inter">—</div></div>
      <div class="kpi"><div class="kpi-label">Author</div><div class="kpi-value" id="level-author" style="font-size:14px;font-family:Inter">—</div></div>
      <div class="kpi"><div class="kpi-label">ID</div><div class="kpi-value" id="level-id">—</div></div>
      <div class="kpi"><div class="kpi-label">Attempt</div><div class="kpi-value" id="attempt">—</div></div>
    </div>
  </div>
  <div class="card">
    <div class="card-title">Completion</div>
    <div style="display:flex;align-items:baseline;gap:6px">
      <span class="kpi-value" id="pct-val" style="font-size:36px;color:var(--teal)">—</span>
      <span style="color:#8a8aa8;font-size:14px">%</span>
    </div>
    <div class="progress-wrap"><div class="progress-fill" id="pct-bar" style="width:0%"></div></div>
  </div>
  <div class="card">
    <div class="card-title">Colors</div>
    <div class="color-block">
      <div class="color-block-label">Background</div>
      <div class="color-row">
        <div class="swatch" id="bg-swatch" style="background:#000000"></div>
        <div class="color-info">
          <div class="hex" id="bg-hex">#000000</div>
          <div class="rgb" id="bg-rgb">rgb(0, 0, 0)</div>
        </div>
      </div>
    </div>
    <div class="color-block">
      <div class="color-block-label">Ground</div>
      <div class="color-row">
        <div class="swatch" id="gr-swatch" style="background:#000000"></div>
        <div class="color-info">
          <div class="hex" id="gr-hex">#000000</div>
          <div class="rgb" id="gr-rgb">rgb(0, 0, 0)</div>
        </div>
      </div>
    </div>
  </div>
  <div class="card card-wide">
    <div class="card-title">Player</div>
    <div class="kpi-grid">
      <div class="kpi"><div class="kpi-label">Clicks</div><div class="kpi-value" id="p1-clicks">0</div></div>
      <div class="kpi"><div class="kpi-label">Jumps</div><div class="kpi-value" id="p1-jumps">0</div></div>
      <div class="kpi"><div class="kpi-label">X</div><div class="kpi-value" id="p1-x">0.0</div></div>
      <div class="kpi"><div class="kpi-label">Y</div><div class="kpi-value" id="p1-y">0.0</div></div>
      <div class="kpi"><div class="kpi-label">Gamemode</div><div class="kpi-value" id="p1-mode" style="font-size:16px">cube</div></div>
      <div class="kpi"><div class="kpi-label">Dead</div><div class="kpi-value" id="p1-dead" style="font-size:16px">No</div></div>
    </div>
  </div>
  <div class="card card-wide">
    <div class="card-title">Icon Kit</div>
    <div class="icon-grid">
      <div class="icon-slot"><div class="icon-slot-label">Cube</div><div class="icon-slot-val" id="ic-cube">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Ship</div><div class="icon-slot-val" id="ic-ship">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Ball</div><div class="icon-slot-val" id="ic-ball">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">UFO</div><div class="icon-slot-val" id="ic-ufo">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Wave</div><div class="icon-slot-val" id="ic-wave">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Robot</div><div class="icon-slot-val" id="ic-robot">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Spider</div><div class="icon-slot-val" id="ic-spider">—</div></div>
      <div class="icon-slot"><div class="icon-slot-label">Swing</div><div class="icon-slot-val" id="ic-swing">—</div></div>
    </div>
  </div>
</main>

<div id="page-data" style="display:none;padding:20px 24px">
  <pre class="jsonbox" id="json-raw">Loading...</pre>
</div>

<script>
function activate(which){
  document.getElementById('page-home').style.display      = which==='home'      ? 'block':'none';
  document.getElementById('page-dashboard').style.display = which==='dashboard' ? 'grid' :'none';
  document.getElementById('page-data').style.display      = which==='data'      ? 'block':'none';
  ['home','dashboard','data'].forEach(p=>
    document.getElementById('nav-'+p).classList.toggle('active', p===which));
}
activate('dashboard');

function setVal(id,val){const e=document.getElementById(id);if(e)e.textContent=val;}
function pill(id,active,onText,offText,warn=false){
  const e=document.getElementById(id);if(!e)return;
  e.textContent=active?onText:offText;
  e.className='pill '+(active?(warn?'warn':'on'):'off');
}

async function fetchData(){
  try{
    const res=await fetch('/api/data',{cache:'no-store'});
    if(!res.ok)return;
    const d=await res.json();
    setVal('last-update',new Date().toLocaleTimeString());
    const dot=document.getElementById('logo-dot');
    if(dot) dot.style.background=d['in-level']?(d['bg-color-hex']||'#4ade80'):'#4ade80';
    const raw=document.getElementById('json-raw');
    if(raw)raw.textContent=JSON.stringify(d,null,2);
    pill('pill-inlevel',d['in-level'],'In Level','Not in level');
    pill('pill-dead',d['is-dead'],'Dead','Alive',true);
    pill('pill-pause',d['in-pause'],'Paused','Playing');
    pill('pill-practice',d['is-practice'],'Practice Mode: On','Practice Mode: Off');
    setVal('level-name',d['level-name']||'—');
    setVal('level-author',d['level-author']||'—');
    setVal('level-id',d['level-id']>=0?d['level-id']:'—');
    setVal('attempt',d['attempt']>=1?d['attempt']:'—');
    const pct=d['percentage'];
    setVal('pct-val',pct>=0?pct:'—');
    document.getElementById('pct-bar').style.width=(pct>=0?Math.min(pct,100):0)+'%';
    const bg=d['bg-color-rgb']||[0,0,0];
    const gr=d['ground-color-rgb']||[0,0,0];
    const bgHex=d['bg-color-hex']||'#000000';
    const grHex=d['ground-color-hex']||'#000000';
    document.getElementById('bg-swatch').style.background=bgHex;
    setVal('bg-hex',bgHex);
    setVal('bg-rgb','rgb('+bg.join(', ')+')');
    document.getElementById('gr-swatch').style.background=grHex;
    setVal('gr-hex',grHex);
    setVal('gr-rgb','rgb('+gr.join(', ')+')');
    setVal('p1-clicks',d['clicks']??0);
    setVal('p1-jumps',d['jumps']??0);
    setVal('p1-x',Number(d['player-x']??0).toFixed(1));
    setVal('p1-y',Number(d['player-y']??0).toFixed(1));
    setVal('p1-mode',d['gamemode']??'cube');
    setVal('p1-dead',d['is-dead']?'Yes':'No');
    const icons=d['icon-kit']||[];
    ['cube','ship','ball','ufo','wave','robot','spider','swing'].forEach((n,i)=>
      setVal('ic-'+n,icons[i]??'—'));
  }catch{}
}
fetchData();
setInterval(fetchData,100);
</script>
</body>
</html>
)HTML";

static std::atomic<bool>       s_serverRunning{ false };
static std::atomic<SocketType> s_listenSock{ SOCK_INVALID };
static int         s_port   = 0;
static std::string s_apiKey;

static void sendResponse(SocketType client, int code,
    const std::string& contentType, const std::string& body)
{
    std::string status = code == 200 ? "200 OK" : "404 Not Found";
    std::ostringstream r;
    r << "HTTP/1.1 " << status << "\r\n"
      << "Content-Type: "   << contentType << "\r\n"
      << "Content-Length: " << body.size() << "\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Connection: close\r\n\r\n"
      << body;
    auto rs = r.str();
    ::send(client, rs.c_str(), (int)rs.size(), 0);
}

static bool tryBindPort(int port, SocketType& outSock) {
    if (!ensureSocketsReady()) return false;
    SocketType sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == SOCK_INVALID) return false;
    int opt = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port        = htons((uint16_t)port);
    if (::bind(sock, (sockaddr*)&addr, sizeof(addr)) != 0) { closeSocket(sock); return false; }
    if (::listen(sock, 16) != 0)                           { closeSocket(sock); return false; }
    outSock = sock;
    return true;
}

static void handleClient(SocketType client) {
    char buf[4096]{};
    ::recv(client, buf, sizeof(buf) - 1, 0);
    std::string req(buf);
    std::string path = "/";
    size_t s = req.find(' ');
    size_t e = s != std::string::npos ? req.find(' ', s + 1) : std::string::npos;
    if (s != std::string::npos && e != std::string::npos)
        path = req.substr(s + 1, e - s - 1);
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);
    if      (path == "/api/data") sendResponse(client, 200, "application/json", buildJson());
    else if (path == "/" || path == "/home" || path == "/dashboard" || path == "/data")
        sendResponse(client, 200, "text/html; charset=utf-8", APP_HTML);
    else
        sendResponse(client, 404, "text/plain", "Not found");
    closeSocket(client);
}

static void serverThread(SocketType sock, int port) {
    s_listenSock = sock;
    log::info("DenPI server running at http://127.0.0.1:{}/dashboard", port);
    while (s_serverRunning.load()) {
        fd_set fds; FD_ZERO(&fds); FD_SET(sock, &fds);
        timeval tv{}; tv.tv_sec = 0; tv.tv_usec = 200000;
        if (::select((int)(sock + 1), &fds, nullptr, nullptr, &tv) > 0) {
            SocketType client = ::accept(sock, nullptr, nullptr);
            if (client != SOCK_INVALID)
                std::thread(handleClient, client).detach();
        }
    }
    closeSocket(sock);
    s_listenSock = SOCK_INVALID;
}

static bool startServer(int port, bool showError = true) {
    SocketType newSock = SOCK_INVALID;
    if (!tryBindPort(port, newSock)) {
        if (showError) Notification::create("Port already in use.", NotificationIcon::Error)->show();
        return false;
    }
    if (s_serverRunning.load()) {
        s_serverRunning = false;
        auto old = s_listenSock.load();
        if (old != SOCK_INVALID) ::shutdown(old, 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
    s_serverRunning = true;
    std::thread(serverThread, newSock, port).detach();
    return true;
}

static constexpr int TAG_URL_LABEL = 2001;

class DenPIPopup : public Popup {
protected:
    TextInput* m_portInput = nullptr;

    bool init() {
        if (!Popup::init(370.f, 190.f)) return false;
        this->setTitle("DenPI Key");

        auto prefix = CCLabelBMFont::create("DenPI-GD2.2081-127.0.0.1:", "chatFont.fnt");
        prefix->setScale(0.65f);
        prefix->setAnchorPoint({ 1.f, 0.5f });
        prefix->setPosition({ 162.f, 125.f });
        m_mainLayer->addChild(prefix);

        m_portInput = TextInput::create(62.f, "number", "chatFont.fnt");
        m_portInput->setCommonFilter(CommonFilter::Uint);
        m_portInput->setMaxCharCount(5);
        m_portInput->setString(std::to_string(s_port));
        m_portInput->setLabel("Port");
        m_portInput->setTextAlign(TextInputAlign::Left);
        m_portInput->setPosition({ 203.f, 125.f });
        m_mainLayer->addChild(m_portInput);

        auto hint = CCLabelBMFont::create("Range: 49152 - 65535", "chatFont.fnt");
        hint->setScale(0.45f);
        hint->setOpacity(150);
        hint->setPosition({ 185.f, 98.f });
        m_mainLayer->addChild(hint);

        std::string dashUrl = "http://127.0.0.1:" + std::to_string(s_port) + "/dashboard";

        auto dashPrefix = CCLabelBMFont::create("Dashboard:", "chatFont.fnt");
        dashPrefix->setScale(0.60f);
        dashPrefix->setAnchorPoint({ 1.f, 0.5f });
        dashPrefix->setPosition({ 108.f, 68.f });
        m_mainLayer->addChild(dashPrefix);

        auto urlLabel = CCLabelBMFont::create(dashUrl.c_str(), "chatFont.fnt");
        urlLabel->setScale(0.60f);
        urlLabel->setColor({ 170, 130, 255 });
        urlLabel->setAnchorPoint({ 0.f, 0.5f });
        urlLabel->setTag(TAG_URL_LABEL);

        auto urlBtn = CCMenuItemSpriteExtra::create(
            urlLabel, this, menu_selector(DenPIPopup::onOpenDashboard));
        urlBtn->setAnchorPoint({ 0.f, 0.5f });

        auto urlMenu = CCMenu::create();
        urlMenu->setAnchorPoint({ 0.f, 0.5f });
        urlMenu->setPosition({ 112.f, 68.f });
        urlMenu->addChild(urlBtn);
        urlMenu->setContentSize({ 260.f, 24.f });
        m_mainLayer->addChild(urlMenu);

        auto randSpr  = ButtonSprite::create("Random", 0x32, true, "goldFont.fnt", "GJ_button_01.png", 28.f, 0.7f);
        auto applySpr = ButtonSprite::create("Apply",  0x32, true, "goldFont.fnt", "GJ_button_01.png", 28.f, 0.7f);
        auto copySpr  = ButtonSprite::create("Copy",   0x32, true, "goldFont.fnt", "GJ_button_01.png", 28.f, 0.7f);

        auto menu = CCMenu::create();
        menu->addChild(CCMenuItemSpriteExtra::create(randSpr,  this, menu_selector(DenPIPopup::onRandomize)));
        menu->addChild(CCMenuItemSpriteExtra::create(applySpr, this, menu_selector(DenPIPopup::onApply)));
        menu->addChild(CCMenuItemSpriteExtra::create(copySpr,  this, menu_selector(DenPIPopup::onCopy)));
        menu->alignItemsHorizontallyWithPadding(8.f);
        menu->setPosition({ 185.f, 20.f });
        m_mainLayer->addChild(menu);

        return true;
    }

    void refreshUrlLabel() {
        std::string dashUrl = "http://127.0.0.1:" + std::to_string(s_port) + "/dashboard";
        if (auto* label = findTaggedLabel(m_mainLayer, TAG_URL_LABEL))
            label->setString(dashUrl.c_str());
    }

    static CCLabelBMFont* findTaggedLabel(CCNode* node, int tag) {
        if (!node) return nullptr;
        auto children = node->getChildren();
        if (!children) return nullptr;
        for (unsigned int i = 0; i < children->count(); ++i) {
            auto child = static_cast<CCNode*>(children->objectAtIndex(i));
            if (child->getTag() == tag)
                if (auto* label = typeinfo_cast<CCLabelBMFont*>(child)) return label;
            if (auto* found = findTaggedLabel(child, tag)) return found;
        }
        return nullptr;
    }

    void onOpenDashboard(CCObject*) {
        utils::web::openLinkInBrowser("http://127.0.0.1:" + std::to_string(s_port) + "/dashboard");
    }

    void onRandomize(CCObject*) {
        std::srand((unsigned int)std::time(nullptr));
        m_portInput->setString(std::to_string(49152 + std::rand() % (65535 - 49152 + 1)));
    }

    void onApply(CCObject*) {
        std::string raw = trimString(m_portInput->getString());
        if (raw.empty() || !std::all_of(raw.begin(), raw.end(), [](unsigned char c){ return std::isdigit(c); })) {
            Notification::create("Enter a valid number.", NotificationIcon::Error)->show();
            return;
        }
        int newPort = -1;
        try {
            long p = std::stol(raw);
            if (p < 49152 || p > 65535) throw std::out_of_range("port");
            newPort = (int)p;
        } catch (...) {
            Notification::create("Only 49152-65535 allowed.", NotificationIcon::Error)->show();
            return;
        }
        if (!startServer(newPort, true)) return;
        s_port   = newPort;
        s_apiKey = "DenPI-GD2.2081-127.0.0.1:" + std::to_string(s_port);
        Mod::get()->setSavedValue<int>("denpi-port", s_port);
        refreshUrlLabel();
        Notification::create("DenPI key applied!", NotificationIcon::Success)->show();
    }

    void onCopy(CCObject*) {
        if (!clipboard::write(s_apiKey)) {
            Notification::create("Clipboard write failed.", NotificationIcon::Error)->show();
            return;
        }
        Notification::create("Copied!", NotificationIcon::Success)->show();
    }

public:
    static DenPIPopup* create() {
        auto ret = new DenPIPopup();
        if (ret && ret->init()) { ret->autorelease(); return ret; }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(MyPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        g_state.inLevel    = true;
        g_state.inPause    = false;
        g_state.isPractice = false;
        g_state.percentage = 0;
        g_state.bestPct    = level ? level->m_normalPercent : 0;
        g_state.coinsCollected = 0;
        g_state.gameSpeed  = 1.f;
        g_state.levelId    = level ? level->m_levelID : -1;
        copyStringSafe(g_state.levelName,   sizeof(g_state.levelName),   level ? level->m_levelName   : "");
        copyStringSafe(g_state.levelAuthor, sizeof(g_state.levelAuthor), level ? level->m_creatorName : "");
        g_state.attempt = level ? level->m_attempts : 1;
        g_state.p1.clicks = 0; g_state.p1.jumps = 0; g_state.p1.dead = false;
        g_state.p2.clicks = 0; g_state.p2.jumps = 0; g_state.p2.dead = false;
        if (auto gm = GameManager::get()) {
            g_state.iconCube   = gm->getPlayerFrame();
            g_state.iconShip   = gm->getPlayerShip();
            g_state.iconBall   = gm->getPlayerBall();
            g_state.iconUfo    = gm->getPlayerBird();
            g_state.iconWave   = gm->getPlayerDart();
            g_state.iconRobot  = gm->getPlayerRobot();
            g_state.iconSpider = gm->getPlayerSpider();
            g_state.iconSwing  = gm->getPlayerSwing();
        }
        updateLiveColors(this);
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (this->m_level) g_state.attempt = this->m_level->m_attempts;
        g_state.p1.dead = false; g_state.p2.dead = false;
        g_state.p1.clicks = 0;   g_state.p2.clicks = 0;
        g_state.p1.jumps  = 0;   g_state.p2.jumps  = 0;
        g_state.coinsCollected = 0;
        g_state.percentage = 0;
        updateLiveColors(this);
    }

    void onQuit() {
        PlayLayer::onQuit();
        g_state.inLevel    = false;
        g_state.inPause    = false;
        g_state.percentage = -1;
        g_state.attempt    = -1;
        g_state.p1.dead    = false;
        g_state.p2.dead    = false;
        g_state.bgR = 0; g_state.bgG = 0; g_state.bgB = 0;
        g_state.grR = 0; g_state.grG = 0; g_state.grB = 0;
    }

    void togglePracticeMode(bool practiceMode) {
        PlayLayer::togglePracticeMode(practiceMode);
        g_state.isPractice = practiceMode;
    }

    void update(float dt) {
        PlayLayer::update(dt);
        g_state.inLevel = true;
        updateLiveColors(this);
        if (this->m_player1) updatePlayerSnapshot(g_state.p1, this->m_player1);
        if (this->m_player2) updatePlayerSnapshot(g_state.p2, this->m_player2);
    }

    void updateProgressbar() {
        PlayLayer::updateProgressbar();
        g_state.percentage = (int)this->getCurrentPercent();
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        g_state.percentage = 100;
        g_state.p1.dead = false;
        g_state.p2.dead = false;
    }
};

class $modify(MyPlayerObject, PlayerObject) {
    void playerDestroyed(bool p0) {
        if (this->m_isSecondPlayer) g_state.p2.dead = true;
        else                        g_state.p1.dead = true;
        PlayerObject::playerDestroyed(p0);
    }

    void incrementJumps() {
        if (this->m_isSecondPlayer) g_state.p2.jumps = g_state.p2.jumps.load() + 1;
        else                        g_state.p1.jumps = g_state.p1.jumps.load() + 1;
        PlayerObject::incrementJumps();
    }

    void pushButton(PlayerButton btn) {
        if (this->m_isSecondPlayer) g_state.p2.clicks = g_state.p2.clicks.load() + 1;
        else                        g_state.p1.clicks = g_state.p1.clicks.load() + 1;
        PlayerObject::pushButton(btn);
    }

    void update(float dt) {
        PlayerObject::update(dt);
        if (this->m_isSecondPlayer) updatePlayerSnapshot(g_state.p2, this);
        else                        updatePlayerSnapshot(g_state.p1, this);
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        g_state.inPause = true;
        auto logoSprite = CCSprite::create("logo.png"_spr);
        if (!logoSprite) return;
        logoSprite->setScale(0.5f);
        auto myButton = CCMenuItemSpriteExtra::create(
            logoSprite, this, menu_selector(MyPauseLayer::onMyButton));
        myButton->setID("api-button"_spr);
        auto btnMenu = CCMenu::create();
        btnMenu->addChild(myButton);
        auto winSize = CCDirector::get()->getWinSize();
        btnMenu->setPosition(winSize.width - 30.f, winSize.height / 2.f);
        this->addChild(btnMenu);
    }

    void onResume(CCObject* sender) {
        g_state.inPause = false;
        PauseLayer::onResume(sender);
    }

    void onMyButton(CCObject*) { DenPIPopup::create()->show(); }
};

class $modify(MyMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        static bool s_started = false;
        if (!s_started) {
            s_started = true;
            s_port   = loadOrInitPort();
            s_apiKey = "DenPI-GD2.2081-127.0.0.1:" + std::to_string(s_port);
            startServer(s_port, false);
        }
        g_state.attempt = -1;
        auto logoSprite = CCSprite::create("logo.png"_spr);
        if (!logoSprite) return true;
        logoSprite->setScale(0.5f);
        auto myButton = CCMenuItemSpriteExtra::create(
            logoSprite, this, menu_selector(MyMenuLayer::onMyButton));
        if (auto menu = this->getChildByID("bottom-menu")) {
            menu->addChild(myButton);
            myButton->setID("api-button"_spr);
            menu->updateLayout();
        }
        return true;
    }

    void onMyButton(CCObject*) { DenPIPopup::create()->show(); }
};
