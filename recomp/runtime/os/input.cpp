// Entrées hôte pour la manette émulée (svc_hid.cpp) : clavier et manettes, fusionnés, lus seulement si la fenêtre du
// jeu a le focus. Manettes : SDL3 (SDL3.dll, chargée dynamiquement, fournie avec le paquet) reconnaît les manettes
// Xbox, PlayStation 4 et 5 (DualShock 4, DualSense), Pro de la Switch et bien d'autres, branchées ou en Bluetooth ;
// sans SDL3.dll, manettes XInput (xinput1_4.dll, Xbox seulement). Co-op local (local_players, 4 par défaut) : chaque
// manette rejoint à son premier appui comme le plus petit joueur libre (voir repartir) ; local_players = 1 : toutes les
// manettes branchées pilotent le joueur 1. Les vibrations du jeu (nn::hid::SendVibrationValue, svc_hid.cpp) vont à la
// manette du joueur visé, par SDL_RumbleGamepad ou XInputSetState.
//
// Clavier : une touche par action (settings().keys, clés key_… de recomp.ini, changées depuis la page Contrôles du
// launcher), par position des touches (scancodes). Sans réglage, les positions de toujours, identiques en QWERTY et
// en AZERTY :
//   stick gauche   W A S D   (AZERTY : Z Q S D)        stick droit  I J K L
//   croix          flèches                              clics sticks F (gauche), H (droit)
//   A  C      B  X      X  V      Y  Z (AZERTY : W)
//   L  Q (AZERTY : A)   R  E      ZL  R      ZR  T      +  M (AZERTY : ,)      -  N
// En plus, pour les menus : Entrée = A, Retour arrière = B, Échap = +, Tab = -, tant que le joueur n'a pas donné
// cette touche à une autre action.
// Manettes, disposition par position (comme une manette Nintendo) : bouton du bas = B, droite = A, gauche = Y,
// haut = X ; LB/RB (L1/R1) = L/R ; gâchettes = ZL/ZR ; Start/Options/+ = +, Back/Share/Create/- = -.
// Sur une manette Pro de la Switch, chaque bouton fait donc ce qui est écrit dessus. Chaque bouton de la Switch peut
// être donné à une autre entrée de la manette (settings().pad, clés pad_… de recomp.ini, page Contrôles du launcher,
// onglet Manette) ; les sticks restent les sticks.
// SDL3.dll est fournie depuis la version qui suit la 1.0.3 (launcher/outils.py, outils\sdl3) : avant, elle n'était
// cherchée que là, sans y être, et seules les manettes Xbox marchaient. Joy-Con : une paire est réunie en une manette
// (SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS) ; un Joy-Con seul se tient à l'horizontale, comme une petite manette.
#include "gfx.h"
#include "menu.h"
#include "settings.h"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <xinput.h>
#else
// Linux : SDL3 est liée au jeu (fenêtre, son) : ses fonctions sont prises dans le processus ; clavier lu par SDL, en
// scancodes (scancodes.h fait la correspondance avec ceux de recomp.ini) ; pas de XInput
#include "plat_linux.h"
#include "scancodes.h"
#include <SDL3/SDL_keyboard.h>
#include <dlfcn.h>
#define XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE 7849
#define XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE 8689
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <type_traits>
#include <string>
#include <vector>

namespace hos {
namespace {

enum : uint64_t {
    BTN_A = 1ull << 0, BTN_B = 1ull << 1, BTN_X = 1ull << 2, BTN_Y = 1ull << 3,
    BTN_LSTICK = 1ull << 4, BTN_RSTICK = 1ull << 5, BTN_L = 1ull << 6, BTN_R = 1ull << 7,
    BTN_ZL = 1ull << 8, BTN_ZR = 1ull << 9, BTN_PLUS = 1ull << 10, BTN_MINUS = 1ull << 11,
    BTN_LEFT = 1ull << 12, BTN_UP = 1ull << 13, BTN_RIGHT = 1ull << 14, BTN_DOWN = 1ull << 15,
    // directions des sticks (16-19 gauche, 20-23 droit : gauche, haut, droite, bas)
    BTN_LS_LEFT = 1ull << 16, BTN_RS_LEFT = 1ull << 20,
    // SL et SR du Joy-Con gauche (24, 25) et du droit (26, 27), ordre K_LSL … K_RSR de Settings
    BTN_LEFT_SL = 1ull << 24,
};
constexpr int32_t STICK_MAX = 0x7FFF;
// bits des boutons de la Switch, dans l'ordre K_A … K_RIGHT de Settings (touches du clavier, boutons de la manette)
const uint64_t kBoutons[16] = {BTN_A, BTN_B, BTN_X, BTN_Y, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_PLUS, BTN_MINUS,
                               BTN_LSTICK, BTN_RSTICK, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT};
// boutons de la Switch appuyés, d'après les entrées d'une manette par position (un bit par Settings::P_*) et les
// boutons d'un joueur (pad_de : chaque joueur les siens)
uint64_t boutons_de(uint32_t brut, const uint8_t* m) {
    uint64_t b = 0;
    for (int i = 0; i < 16; i++)
        if (m[i] && (brut >> m[i] & 1)) b |= kBoutons[i];
    return b;
}

#ifdef _WIN32
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
typedef DWORD(WINAPI* XInputSetStateFn)(DWORD, XINPUT_VIBRATION*);
XInputGetStateFn g_xget = nullptr;
XInputSetStateFn g_xset = nullptr;
#else
void* g_xget = nullptr;   // (pas de XInput sous Linux)
#endif
std::once_flag g_once;

// ---------------------------------------------------------------- SDL3 (prototypes de l'ABI stable de SDL 3)
namespace sdl {
struct Gamepad;
typedef uint32_t JoystickID;
constexpr uint32_t INIT_GAMEPAD = 0x2000;
enum Button {
    SOUTH, EAST, WEST, NORTH, BACK, GUIDE, START, LEFT_STICK, RIGHT_STICK, LEFT_SHOULDER, RIGHT_SHOULDER,
    DPAD_UP, DPAD_DOWN, DPAD_LEFT, DPAD_RIGHT, MISC1, RIGHT_PADDLE1, LEFT_PADDLE1, RIGHT_PADDLE2, LEFT_PADDLE2, TOUCHPAD,
};
enum Axis { LEFTX, LEFTY, RIGHTX, RIGHTY, LEFT_TRIGGER, RIGHT_TRIGGER };
constexpr int TYPE_SWITCH_PRO = 7;
const char* const kTypes[] = {"unknown", "standard", "Xbox 360", "Xbox One/Series", "PS3", "PS4", "PS5", "Switch Pro",
                              "left Joy-Con", "right Joy-Con", "Joy-Con pair", "GameCube"};
bool (*Init)(uint32_t);
bool (*SetHint)(const char*, const char*);
const char* (*GetError)();
int (*GetVersion)();
void (*PumpEvents)();
void (*UpdateGamepads)();
JoystickID* (*GetGamepads)(int*);
Gamepad* (*OpenGamepad)(JoystickID);
void (*CloseGamepad)(Gamepad*);
bool (*GamepadConnected)(Gamepad*);
bool (*GetGamepadButton)(Gamepad*, int);
int16_t (*GetGamepadAxis)(Gamepad*, int);
bool (*RumbleGamepad)(Gamepad*, uint16_t, uint16_t, uint32_t);
const char* (*GetGamepadName)(Gamepad*);
int (*GetGamepadType)(Gamepad*);
bool (*SetGamepadPlayerIndex)(Gamepad*, int);   // facultative : voyant du joueur (PlayStation, Pro de la Switch)
const char* (*GetGamepadPath)(Gamepad*);         // facultative : chemin du périphérique (joueurs choisis dans le launcher)
void (*Free)(void*);
}  // namespace sdl

struct Pad {
    sdl::Gamepad* g = nullptr;
    sdl::JoystickID id = 0;
    std::string nom;
    std::string ident;   // même manette pour le launcher et le jeu (identite) : chemin du périphérique, sinon nom#n
    int type = 0;
    uint16_t vib[2] = {0, 0};   // dernière vibration envoyée (bande basse, bande haute)
    uint64_t t_vib = 0;
};
bool g_sdl = false;
std::vector<Pad> g_pads;

#ifdef _WIN32
std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// SDL3.dll : à côté de l'exécutable, puis dans les outils du paquet (<racine>\outils\sdl3), puis dans ceux des sources
// (<racine>\recomp\outils\sdl3). L'exécutable est dans <racine>\recomp\build\full.
std::wstring chercher_sdl() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::wstring racine = dir;
    for (int i = 0; i < 3 && racine.find_last_of(L"\\/") != std::wstring::npos; i++)
        racine = racine.substr(0, racine.find_last_of(L"\\/"));
    for (const std::wstring& c : {dir + L"\\SDL3.dll", racine + L"\\outils\\sdl3\\SDL3.dll",
                                  racine + L"\\recomp\\outils\\sdl3\\SDL3.dll"})
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) return c;
    return L"";
}

#else
std::string utf8(const std::string& s) { return s; }
#define GetProcAddress dlsym
#endif

bool charger_sdl() {
#ifdef _WIN32
    if (getenv("RECOMP_NO_SDL")) {
        HLOG("input", "SDL3 disabled (RECOMP_NO_SDL): XInput controller only");
        return false;
    }
    const std::wstring chemin = chercher_sdl();
    HMODULE m = chemin.empty() ? nullptr : LoadLibraryExW(chemin.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        HLOG("input", "SDL3.dll %s: PlayStation and Switch Pro controllers not recognized, XInput controller only",
             chemin.empty() ? "not found (neither next to the game nor in outils\\sdl3)" : "refused at load time");
        return false;
    }
#else
    if (getenv("RECOMP_NO_SDL")) {
        HLOG("input", "controllers disabled (RECOMP_NO_SDL): keyboard only");
        return false;
    }
    Dl_info di{};
    const std::string chemin = dladdr((void*)&SDL_GetKeyboardState, &di) && di.dli_fname ? di.dli_fname : "libSDL3.so.0";
    void* m = RTLD_DEFAULT;
#endif
    bool ok = true;
    auto f = [&](auto& ptr, const char* nom) {
        ptr = reinterpret_cast<std::remove_reference_t<decltype(ptr)>>((void*)GetProcAddress(m, nom));
        if (!ptr) {
            HLOG("input", "SDL3.dll: function %s missing", nom);
            ok = false;
        }
    };
    f(sdl::Init, "SDL_Init");
    f(sdl::SetHint, "SDL_SetHint");
    f(sdl::GetError, "SDL_GetError");
    f(sdl::GetVersion, "SDL_GetVersion");
    f(sdl::PumpEvents, "SDL_PumpEvents");
    f(sdl::UpdateGamepads, "SDL_UpdateGamepads");
    f(sdl::GetGamepads, "SDL_GetGamepads");
    f(sdl::OpenGamepad, "SDL_OpenGamepad");
    f(sdl::CloseGamepad, "SDL_CloseGamepad");
    f(sdl::GamepadConnected, "SDL_GamepadConnected");
    f(sdl::GetGamepadButton, "SDL_GetGamepadButton");
    f(sdl::GetGamepadAxis, "SDL_GetGamepadAxis");
    f(sdl::RumbleGamepad, "SDL_RumbleGamepad");
    f(sdl::GetGamepadName, "SDL_GetGamepadName");
    f(sdl::GetGamepadType, "SDL_GetGamepadType");
    f(sdl::Free, "SDL_free");
    if (!ok) return false;
    sdl::SetGamepadPlayerIndex =
        reinterpret_cast<decltype(sdl::SetGamepadPlayerIndex)>((void*)GetProcAddress(m, "SDL_SetGamepadPlayerIndex"));
    sdl::GetGamepadPath = reinterpret_cast<decltype(sdl::GetGamepadPath)>((void*)GetProcAddress(m, "SDL_GetGamepadPath"));
    const int v = sdl::GetVersion();
    if (v / 1000000 != 3) {
        HLOG("input", "SDL3.dll: unexpected version %d, skipped", v);
        return false;
    }
    // Aucune fenêtre SDL : la manette est lue même sans « focus » SDL (le jeu filtre lui-même sur sa fenêtre), et la
    // détection des branchements tourne dans un fil de SDL (pas de boucle d'événements SDL dans le jeu).
    sdl::SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    sdl::SetHint("SDL_JOYSTICK_THREAD", "1");
    // Joy-Con : les deux d'une paire forment une seule manette (valeur par défaut de SDL 3, écrite pour le dire) ; un
    // Joy-Con seul, à l'horizontale
    sdl::SetHint("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", "1");
    sdl::SetHint("SDL_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS", "0");
    if (!sdl::Init(sdl::INIT_GAMEPAD)) {
        HLOG("input", "SDL_Init (controllers) failed: %s; XInput controller only", sdl::GetError());
        return false;
    }
    HLOG("input", "SDL %d.%d.%d loaded (%s): Xbox, PlayStation 4 and 5, Switch Pro and Joy-Con controllers…",
         v / 1000000, v / 1000 % 1000, v % 1000, utf8(chemin).c_str());
    return true;
}

// Entrée d'une manette SDL (Settings::P_*) appuyée ? Boutons : P_SUD … P_PAVE = SDL_GAMEPAD_BUTTON_SOUTH … TOUCHPAD ;
// gâchettes : au-delà d'un quart de course.
bool entree_sdl(sdl::Gamepad* g, int e) {
    if (e >= Settings::P_SUD && e <= Settings::P_PAVE) return sdl::GetGamepadButton(g, e - Settings::P_SUD);
    if (e == Settings::P_GACHETTE_G) return sdl::GetGamepadAxis(g, sdl::LEFT_TRIGGER) > 8000;
    if (e == Settings::P_GACHETTE_D) return sdl::GetGamepadAxis(g, sdl::RIGHT_TRIGGER) > 8000;
    return false;
}

#ifdef _WIN32
// Entrées appuyées d'une manette XInput (sans SDL3.dll), une par bit Settings::P_*
uint32_t entrees_xinput(const XINPUT_GAMEPAD& x) {
    static const struct { WORD x; int e; } map[] = {
        {XINPUT_GAMEPAD_A, Settings::P_SUD}, {XINPUT_GAMEPAD_B, Settings::P_EST}, {XINPUT_GAMEPAD_X, Settings::P_OUEST},
        {XINPUT_GAMEPAD_Y, Settings::P_NORD}, {XINPUT_GAMEPAD_BACK, Settings::P_BACK},
        {XINPUT_GAMEPAD_START, Settings::P_START}, {XINPUT_GAMEPAD_LEFT_THUMB, Settings::P_STICK_G},
        {XINPUT_GAMEPAD_RIGHT_THUMB, Settings::P_STICK_D}, {XINPUT_GAMEPAD_LEFT_SHOULDER, Settings::P_EPAULE_G},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, Settings::P_EPAULE_D}, {XINPUT_GAMEPAD_DPAD_UP, Settings::P_HAUT},
        {XINPUT_GAMEPAD_DPAD_DOWN, Settings::P_BAS}, {XINPUT_GAMEPAD_DPAD_LEFT, Settings::P_GAUCHE},
        {XINPUT_GAMEPAD_DPAD_RIGHT, Settings::P_DROITE},
    };
    uint32_t m = 0;
    for (auto& e : map)
        if (x.wButtons & e.x) m |= 1u << e.e;
    if (x.bLeftTrigger > 30) m |= 1u << Settings::P_GACHETTE_G;
    if (x.bRightTrigger > 30) m |= 1u << Settings::P_GACHETTE_D;
    return m;
}
#endif

// Manettes branchées ou débranchées (toutes les 0,5 s) : chaque changement est noté dans le journal.
void suivre_pads() {
    int n = 0;
    sdl::JoystickID* ids = sdl::GetGamepads(&n);
    std::vector<sdl::JoystickID> vus;
    if (ids) {
        vus.assign(ids, ids + n);
        sdl::Free(ids);
    }
    for (size_t i = 0; i < g_pads.size();) {
        Pad& p = g_pads[i];
        if (std::find(vus.begin(), vus.end(), p.id) == vus.end() || !sdl::GamepadConnected(p.g)) {
            HLOG("input", "controller disconnected: %s", p.nom.c_str());
            sdl::CloseGamepad(p.g);
            g_pads.erase(g_pads.begin() + i);
        } else {
            i++;
        }
    }
    for (sdl::JoystickID id : vus) {
        if (std::any_of(g_pads.begin(), g_pads.end(), [&](const Pad& p) { return p.id == id; })) continue;
        Pad p;
        p.g = sdl::OpenGamepad(id);
        if (!p.g) {
            HLOG("input", "controller %u: cannot open (%s)", id, sdl::GetError());
            continue;
        }
        p.id = id;
        const char* nom = sdl::GetGamepadName(p.g);
        p.nom = nom ? nom : "?";
        p.type = sdl::GetGamepadType(p.g);
        // identité partagée avec le launcher (launcher/manette.cpp, même règle) : le chemin du périphérique, sinon le nom
        // et son rang parmi les manettes de ce nom sans chemin
        const char* chemin = sdl::GetGamepadPath ? sdl::GetGamepadPath(p.g) : nullptr;
        if (chemin && *chemin) {
            p.ident = chemin;
        } else {
            int rang = 0;
            for (const Pad& o : g_pads) rang += o.nom == p.nom && o.ident.rfind(o.nom + "#", 0) == 0;
            p.ident = p.nom + "#" + std::to_string(rang);
        }
        const bool vib = sdl::RumbleGamepad(p.g, 0, 0, 0);
        HLOG("input", "controller connected: %s (type %s, rumble %s)", p.nom.c_str(),
             p.type >= 0 && p.type < (int)(sizeof sdl::kTypes / sizeof *sdl::kTypes) ? sdl::kTypes[p.type] : "?",
             vib ? "yes" : "no");
        g_pads.push_back(p);
    }
}

void init() {
    g_sdl = charger_sdl();
#ifdef _WIN32
    if (!g_sdl) {
        HMODULE m = LoadLibraryW(L"xinput1_4.dll");
        if (!m) m = LoadLibraryW(L"xinput9_1_0.dll");
        if (m) {
            g_xget = (XInputGetStateFn)(void*)GetProcAddress(m, "XInputGetState");
            g_xset = (XInputSetStateFn)(void*)GetProcAddress(m, "XInputSetState");
        }
    } else {
        suivre_pads();
    }
#else
    if (g_sdl) suivre_pads();
#endif
    HLOG("input", "inputs: keyboard%s, read when the window is active%s; rumble %d %%; local players: %d%s",
         g_sdl ? " + controllers (SDL3)" : g_xget ? " + XInput controllers" : "",
         getenv("RECOMP_BACKGROUND_INPUT") ? " (controller also in the background: RECOMP_BACKGROUND_INPUT)" : "",
         settings().vibration, std::clamp(settings().local_players, 1, HOST_MAX_PLAYERS),
         settings().local_players > 1 ? " (a controller joins as the next player on its first press)" : "");
}

// ---------------------------------------------------------------- vibrations
// Dernière valeur envoyée par le jeu pour chaque joueur et chaque côté de sa manette (0 gauche, 1 droite) : amplitude et
// fréquence des bandes basse (≈ 160 Hz) et haute (≈ 320 Hz) de la vibration HD. Une manette à deux moteurs reçoit la bande basse sur
// son gros moteur (basse fréquence) et la bande haute sur le petit ; SDL fait de même avec les deux moteurs linéaires
// de la manette Pro. Les fréquences exactes de la vibration HD ne passent pas : SDL n'en donne pas l'accès.
std::mutex g_vib_lk;
float g_vib[HOST_MAX_PLAYERS][2][4] = {};
uint64_t g_vib_n = 0;

uint16_t amplitude(float a, bool lineaire) {
    if (!(a > 0.0f)) return 0;
    a = std::min(a, 1.0f);
    // moteurs classiques : courbe relevée, sans quoi les faibles amplitudes de la vibration HD seraient imperceptibles
    const float v = lineaire ? a : 0.5f * (a + std::pow(a, 0.35f));
    return (uint16_t)std::min(65535.0f, v * 65535.0f * (float)settings().vibration / 100.0f);
}

// Joueur (0 à 3) que pilote la manette `cle` (« sdl:<id> », « xinput:<n> ») ; -1 : aucun (co-op local, pas encore
// jointe). Défini avec le co-op local, plus bas.
int joueur_de(const std::string& cle);

void appliquer_vibrations(bool actif) {
    float v[HOST_MAX_PLAYERS][2][4];
    {
        std::lock_guard<std::mutex> lk(g_vib_lk);
        memcpy(v, g_vib, sizeof v);
    }
    if (!actif || settings().vibration <= 0) memset(v, 0, sizeof v);   // fenêtre en arrière-plan : rien
    // bandes basse et haute du joueur de la manette `cle` (les deux côtés réunis) ; rien pour une manette sans joueur
    auto bandes = [&](const std::string& cle, float* bas, float* haut) {
        const int j = joueur_de(cle);
        *bas = j < 0 ? 0.0f : std::max(v[j][0][0], v[j][1][0]);
        *haut = j < 0 ? 0.0f : std::max(v[j][0][2], v[j][1][2]);
    };
    const uint64_t t = GetTickCount64();
    if (g_sdl) {
        for (Pad& p : g_pads) {
            float bas, haut;
            bandes("sdl:" + std::to_string(p.id), &bas, &haut);
            const bool pro = p.type == sdl::TYPE_SWITCH_PRO;
            const uint16_t b = amplitude(bas, pro), h = amplitude(haut, pro);
            // renvoyée à chaque changement, et toutes les 150 ms tant qu'elle dure (durée 250 ms : elle s'arrête
            // seule si le jeu se fige)
            if (b != p.vib[0] || h != p.vib[1] || ((b || h) && t - p.t_vib >= 150)) {
                sdl::RumbleGamepad(p.g, b, h, 250);
                p.vib[0] = b, p.vib[1] = h, p.t_vib = t;
            }
        }
        return;
    }
#ifdef _WIN32
    static uint16_t avant[XUSER_MAX_COUNT][2] = {};
    for (DWORD n = 0; g_xset && n < XUSER_MAX_COUNT; n++) {
        float bas, haut;
        bandes("xinput:" + std::to_string(n), &bas, &haut);
        XINPUT_VIBRATION x{amplitude(bas, false), amplitude(haut, false)};
        if (x.wLeftMotorSpeed != avant[n][0] || x.wRightMotorSpeed != avant[n][1]) {
            g_xset(n, &x);
            avant[n][0] = x.wLeftMotorSpeed, avant[n][1] = x.wRightMotorSpeed;
        }
    }
#endif
}

#ifndef _WIN32
// Linux : état du clavier tenu par SDL (fil principal, present.cpp), par scancode
bool sdl_appuyee(int s) {
    int n = 0;
    const bool* k = SDL_GetKeyboardState(&n);
    return k && s > 0 && s < n && k[s];
}
bool key_sc(unsigned sc) { return sc && sdl_appuyee(scancodes::vers_sdl(sc)); }
enum { VK_RETURN, VK_BACK, VK_ESCAPE, VK_TAB, VK_SHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU };
bool key_vk(int vk) {
    switch (vk) {
    case VK_RETURN: return sdl_appuyee(SDL_SCANCODE_RETURN) || sdl_appuyee(SDL_SCANCODE_KP_ENTER);
    case VK_BACK: return sdl_appuyee(SDL_SCANCODE_BACKSPACE);
    case VK_ESCAPE: return sdl_appuyee(SDL_SCANCODE_ESCAPE);
    case VK_TAB: return sdl_appuyee(SDL_SCANCODE_TAB);
    // modificateurs des combinaisons de touches (host_modifiers_held)
    case VK_SHIFT: return sdl_appuyee(SDL_SCANCODE_LSHIFT) || sdl_appuyee(SDL_SCANCODE_RSHIFT);
    case VK_LCONTROL: return sdl_appuyee(SDL_SCANCODE_LCTRL);
    case VK_RCONTROL: return sdl_appuyee(SDL_SCANCODE_RCTRL);
    case VK_LMENU: return sdl_appuyee(SDL_SCANCODE_LALT);
    case VK_RMENU: return sdl_appuyee(SDL_SCANCODE_RALT);
    }
    return false;
}
#else
bool key_sc(UINT sc) {   // sc : scancode, 0xE0xx pour une touche étendue (flèches…) ; 0 : aucune touche
    if (!sc) return false;
    // pavé numérique (scancodes non étendus 0x47 à 0x53) : selon le verrouillage numérique, Windows rapporte la touche en
    // chiffre (VK_NUMPAD8) ou en déplacement (VK_UP) ; les deux comptent
    static const int pave[13] = {VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, 0, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, 0,
                                 VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD0, VK_DECIMAL};
    if (sc >= 0x47 && sc <= 0x53 && pave[sc - 0x47] && (GetAsyncKeyState(pave[sc - 0x47]) & 0x8000)) return true;
    UINT vk = MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX);
    return vk && (GetAsyncKeyState((int)vk) & 0x8000);
}
bool key_vk(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
#endif

// Modificateur que la touche `sc` est elle-même (Ctrl, Maj, Alt, gauche ou droite), 0 sinon
unsigned modificateur(unsigned sc) {
    switch (sc) {
    case 0x1D: case 0xE01D: return Settings::MODIF_CTRL;
    case 0x2A: case 0x36: return Settings::MODIF_SHIFT;
    case 0x38: case 0xE038: return Settings::MODIF_ALT;
    }
    return 0;
}

// AltGr (claviers AZERTY, QWERTZ, US international…) : Windows le rapporte comme Ctrl gauche + Alt droit. Une disposition
// a AltGr si l'un de ses caractères se tape avec Ctrl+Alt. Vu une fois par disposition (le joueur peut en changer).
bool disposition_altgr() {
#ifndef _WIN32
    // SDL (Linux) : AltGr arrive comme Alt droit seul, sans le Ctrl gauche qu'ajoute Windows ; il reste un modificateur
    return false;
#else
    static std::mutex lk;
    static HKL vue = nullptr;
    static bool altgr = false;
    const HKL hkl = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
    std::lock_guard<std::mutex> g(lk);
    if (hkl != vue) {
        vue = hkl;
        altgr = false;
        for (wchar_t c = 0x21; c <= 0xFF && !altgr; c++) {
            const SHORT r = VkKeyScanExW(c, hkl);
            altgr = r != -1 && (HIBYTE(r) & 6) == 6;
        }
        if (!altgr) altgr = [&] { const SHORT r = VkKeyScanExW(0x20AC, hkl); return r != -1 && (HIBYTE(r) & 6) == 6; }();
        HLOG("input", "keyboard layout %p: %s", (void*)hkl, altgr ? "AltGr (right Alt) is not Ctrl+Alt" : "no AltGr");
    }
    return altgr;
#endif
}
bool altgr_tenu() { return key_vk(VK_RMENU) && disposition_altgr(); }

}  // namespace

// Ctrl, Maj et Alt tenus (Settings::MODIF_*). AltGr tenu ne compte ni comme Ctrl ni comme Alt : une action liée à
// ctrl+X ne part pas avec AltGr+X ; Ctrl droit et Alt gauche restent des modificateurs.
unsigned host_modifiers_held() {
    const bool altgr = altgr_tenu();
    const bool ctrl = key_vk(VK_RCONTROL) || (key_vk(VK_LCONTROL) && !altgr);
    const bool alt = key_vk(VK_LMENU) || (key_vk(VK_RMENU) && !altgr);
    return (ctrl ? Settings::MODIF_CTRL : 0) | (key_vk(VK_SHIFT) ? Settings::MODIF_SHIFT : 0) | (alt ? Settings::MODIF_ALT : 0);
}

namespace {

// Actions de la manette dont la touche (avec ses modificateurs) est appuyée. Une touche liée sans modificateur compte
// aussi quand d'autres sont tenus (Maj tenu pour un boost, W pour monter) ; mais si la même touche est liée ailleurs
// avec plus de modificateurs, tous tenus, cette combinaison plus précise l'emporte seule (W : stick gauche, Maj+W :
// stick droit). Une touche modificatrice liée seule ne compte pas pendant une combinaison qui se sert d'elle.
void touches_actives(bool actif[Settings::K_NB]) {
    const unsigned* K = settings().keys;
    const unsigned tenus = host_modifiers_held();
    const bool altgr = altgr_tenu();
    bool brut[Settings::K_NB];
    for (int i = 0; i < Settings::K_NB; i++) {
        const unsigned sc = K[i] & 0xFFFF, m = K[i] & Settings::MODIF_MASK;
        // le Ctrl gauche qu'envoie AltGr n'appuie pas une touche liée à Ctrl gauche
        brut[i] = sc && (m & ~tenus) == 0 && key_sc(sc) && !(altgr && sc == 0x1D);
    }
    unsigned servis = 0;   // modificateurs d'une combinaison active
    for (int i = 0; i < Settings::K_NB; i++) {
        actif[i] = brut[i];
        const unsigned m = K[i] & Settings::MODIF_MASK;
        for (int j = 0; j < Settings::K_NB && actif[i]; j++) {
            const unsigned mj = K[j] & Settings::MODIF_MASK;
            if (j != i && brut[j] && (K[j] & 0xFFFF) == (K[i] & 0xFFFF) && mj != m && (mj & m) == m) actif[i] = false;
        }
        if (actif[i]) servis |= m;
    }
    for (int i = 0; i < Settings::K_NB; i++)
        if (actif[i] && !(K[i] & Settings::MODIF_MASK) && (modificateur(K[i] & 0xFFFF) & servis)) actif[i] = false;
}

int32_t axis(bool neg, bool pos) { return (pos ? STICK_MAX : 0) - (neg ? STICK_MAX : 0); }

int32_t dead(int32_t v, int32_t dz) {
    if (v > -dz && v < dz) return 0;
    return std::max(-STICK_MAX, std::min(STICK_MAX, v));
}

// bits de direction déduits d'un stick (seuil à mi-course)
uint64_t stick_dirs(int32_t x, int32_t y, uint64_t base) {
    constexpr int32_t T = STICK_MAX / 2;
    uint64_t b = 0;
    if (x < -T) b |= base << 0;
    if (y > T) b |= base << 1;
    if (x > T) b |= base << 2;
    if (y < -T) b |= base << 3;
    return b;
}

// noms des boutons de RECOMP_KEY_SCRIPT et de RECOMP_INPUT_RECORD ; LSL/LSU/LSR/LSD (RS…) : stick gauche (droit)
// penché à fond à gauche, en haut, à droite, en bas
const struct { const char* n; uint64_t b; } kNomsBoutons[] = {
    {"A", BTN_A}, {"B", BTN_B}, {"X", BTN_X}, {"Y", BTN_Y}, {"L", BTN_L}, {"R", BTN_R}, {"ZL", BTN_ZL},
    {"ZR", BTN_ZR}, {"PLUS", BTN_PLUS}, {"MINUS", BTN_MINUS}, {"LEFT", BTN_LEFT}, {"UP", BTN_UP},
    {"RIGHT", BTN_RIGHT}, {"DOWN", BTN_DOWN}, {"LSTICK", BTN_LSTICK}, {"RSTICK", BTN_RSTICK},
    {"LSL", BTN_LS_LEFT}, {"LSU", BTN_LS_LEFT << 1}, {"LSR", BTN_LS_LEFT << 2}, {"LSD", BTN_LS_LEFT << 3},
    {"RSL", BTN_RS_LEFT}, {"RSU", BTN_RS_LEFT << 1}, {"RSR", BTN_RS_LEFT << 2}, {"RSD", BTN_RS_LEFT << 3}};

// RECOMP_KEY_SCRIPT="40:A,44:-A,50.5:PLUS,50.6:-PLUS" : boutons appuyés (nom) puis relâchés (-nom) aux
// instants donnés, en secondes depuis la première lecture des entrées (comme EDEN_NX2_KEY_SCRIPT de
// Lichii, avec des noms de boutons). Ex. : tenir A 4 s pendant une cinématique la passe.
// RECOMP_KEY_SCRIPT=@fichier : le script est lu dans ce fichier (celui qu'écrit RECOMP_INPUT_RECORD).
uint64_t key_script_buttons(uint64_t ms) {
    struct Ev { uint64_t ms; uint64_t bit; bool down; };
    static const std::vector<Ev> evs = [] {
        std::vector<Ev> v;
        const char* s = getenv("RECOMP_KEY_SCRIPT");
        if (!s) return v;
        std::string all(s), item;
        if (!all.empty() && all[0] == '@') {
            all.clear();
            if (FILE* f = fopen(s + 1, "rb")) {
                char buf[4096];
                for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) all.append(buf, n);
                fclose(f);
            } else {
                HLOG("input", "RECOMP_KEY_SCRIPT: cannot open %s", s + 1);
            }
        }
        size_t pos = 0;
        while (pos <= all.size()) {
            size_t c = all.find(',', pos);
            item = all.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
            pos = c == std::string::npos ? all.size() + 1 : c + 1;
            item.erase(std::remove_if(item.begin(), item.end(), [](char ch) { return isspace((unsigned char)ch); }),
                       item.end());
            const size_t colon = item.find(':');
            if (colon == std::string::npos) continue;
            const double t = atof(item.substr(0, colon).c_str());
            std::string name = item.substr(colon + 1);
            const bool down = name.empty() || name[0] != '-';
            if (!down) name = name.substr(1);
            for (auto& n : kNomsBoutons)
                if (name == n.n) v.push_back({(uint64_t)(t * 1000.0), n.b, down});
        }
        std::stable_sort(v.begin(), v.end(), [](const Ev& a, const Ev& b) { return a.ms < b.ms; });
        HLOG("input", "RECOMP_KEY_SCRIPT: %zu events", v.size());
        return v;
    }();
    uint64_t held = 0;
    for (const Ev& e : evs) {
        if (e.ms > ms) break;
        held = e.down ? (held | e.bit) : (held & ~e.bit);
    }
    return held;
}

// RECOMP_INPUT_RECORD=fichier : chaque bouton (et direction de stick, seuil à mi-course) appuyé ou relâché par le
// joueur est écrit au format de RECOMP_KEY_SCRIPT, au même instant de référence ; rejoué avec
// RECOMP_KEY_SCRIPT=@fichier. Seulement les entrées données au jeu (pas celles du menu en jeu).
void input_record(uint64_t ms, uint64_t buttons) {
    static FILE* f = [] {
        const char* path = getenv("RECOMP_INPUT_RECORD");
        FILE* out = path && *path ? fopen(path, "w") : nullptr;
        if (path && *path) HLOG("input", "RECOMP_INPUT_RECORD: %s%s", path, out ? "" : " (cannot open)");
        return out;
    }();
    static uint64_t prev = 0;
    if (!f || buttons == prev) return;
    for (auto& n : kNomsBoutons)
        if ((buttons ^ prev) & n.b) fprintf(f, "%.3f:%s%s,\n", ms / 1000.0, buttons & n.b ? "" : "-", n.n);
    fflush(f);   // le jeu est souvent quitté par un signal : rien ne doit rester dans le tampon
    prev = buttons;
}

}  // namespace

void host_set_vibration(int player, int side, float amp_low, float freq_low, float amp_high, float freq_high) {
    if (player < 0 || player >= HOST_MAX_PLAYERS || side < 0 || side > 1) return;
    std::lock_guard<std::mutex> lk(g_vib_lk);
    float* v = g_vib[player][side];
    v[0] = std::isfinite(amp_low) ? amp_low : 0.0f;
    v[1] = freq_low;
    v[2] = std::isfinite(amp_high) ? amp_high : 0.0f;
    v[3] = freq_high;
    // la première valeur reçue est notée ; RECOMP_INPUT_LOG=1 : les 20 premières
    static const bool log = getenv("RECOMP_INPUT_LOG") != nullptr;
    if (g_vib_n++ < 20 && (log || g_vib_n == 1))
        HLOG("input", "rumble player %d %s: low %.2f at %.0f Hz, high %.2f at %.0f Hz%s", player + 1,
             side ? "right" : "left", amp_low, freq_low, amp_high, freq_high,
             g_vib_n == 1 && !log ? " (first value from the game)" : "");
}

namespace {

// ---------------------------------------------------------------- co-op local
// Joueurs (réglage local_players, 1 à 4 ; 4 par défaut), comme sur la console : une manette branchée attend un appui,
// puis rejoint comme le plus petit joueur libre et le garde tant qu'elle reste branchée (la première à appuyer est le
// joueur 1). Le clavier pilote toujours le joueur 1. Tant qu'aucune manette ne tient le joueur 1, toutes celles qui
// ne tiennent pas un autre joueur le pilotent, tout de suite (comme avant : rien ne se perd au premier appui, ni
// après le débranchement de sa manette). L'appui qui fait rejoindre les joueurs 2 à 4 ne passe au jeu qu'une fois tous
// les boutons relâchés. Une manette qui appuie sur
// la même chose qu'une manette déjà jointe, au même moment (MIROIR_MS), est la même manette vue deux fois (Steam Input,
// DS4Windows) : elle ne rejoint pas. local_players = 1 : toutes les manettes pilotent le joueur 1, personne ne rejoint
// (comportement d'avant le co-op local). Fait comme kart-recomp (host/services/gamepads_sdl.cpp), qui joue de même le
// multijoueur local de son jeu.
constexpr uint64_t MIROIR_MS = 50;

struct Source {           // une manette lue à ce tour
    std::string cle;      // « sdl:<id> » ou « xinput:<n> » : stable tant qu'elle reste branchée
    std::string ident;    // identité partagée avec le launcher (Pad::ident ; vide en XInput)
    std::string nom;
    HostPad etat;         // boutons (réglages pad_… appliqués) et sticks ; vide sans le focus
    uint32_t brut = 0;    // entrées par position (un bit par Settings::P_*), pour le menu en jeu
    int32_t brut_lx = 0, brut_ly = 0;
    sdl::Gamepad* g = nullptr;
};
struct Place {             // un joueur tenu par une manette (cle vide : libre)
    std::string cle, nom;
    bool retenu = false;   // l'appui qui l'a fait rejoindre, pas encore relâché
    // identité de la manette de ce joueur, gardée quand elle est débranchée (recomp.ini, player1_controller…, partagé
    // avec le launcher) : rebranchée, elle reprend son joueur sans appui ; vide : joueur libre
    std::string ident;
};
struct Appui {             // dernier appui d'une manette
    uint64_t boutons = 0, appuyes = 0, t = 0;
    bool attente = false;  // appui d'une manette sans joueur, à examiner MIROIR_MS plus tard
    int voyant = -1;       // joueur montré par le voyant de la manette (-1 : aucun)
};

std::mutex g_places_lk;    // g_places, g_partis et g_joueurs : lus aussi par les fils du jeu (svc_hid.cpp) et le menu
Place g_places[HOST_MAX_PLAYERS];
// manettes renvoyées (DisconnectNpad du jeu, menu en jeu) : rejoignent à un nouvel appui, une fois relâchées
std::vector<std::string> g_partis;
std::map<std::string, Appui> g_appuis;
HostPad g_joueurs[HOST_MAX_PLAYERS];   // état des joueurs 2 à 4 (le joueur 1 est rendu par host_poll_input)
std::vector<std::string> g_vues;       // manettes du tour précédent (annonce d'une manette branchée)
std::atomic<int> g_nb_manettes{0};     // manettes branchées (menu en jeu)
// Manettes des joueurs gardées dans recomp.ini (player1_controller…, section [players]), comme le launcher
// (launcher/manette.cpp) : lues au premier tour ; chaque manette reprend son joueur dès qu'elle est vue, sans appui.
// Pendant GARDE_MS (le temps que SDL voie toutes les manettes), le joueur d'une manette pas encore vue n'est pris par
// aucune autre ; ensuite, une manette qui rejoint prend d'abord un joueur sans manette gardée, sinon celui d'une manette
// gardée mais débranchée. RECOMP_PLAYERS (identités séparées par « | ») passe devant recomp.ini, pour les essais.
constexpr uint64_t GARDE_MS = 3000;
uint64_t g_garde_fin = 0;
std::string g_ecrites[HOST_MAX_PLAYERS];   // manettes des joueurs telles qu'écrites dans recomp.ini

int nb_joueurs() { return std::clamp(settings().local_players, 1, HOST_MAX_PLAYERS); }

void memoire_lire(uint64_t t) {
    g_garde_fin = t + GARDE_MS;
    std::string v[HOST_MAX_PLAYERS];
    const char* e = getenv("RECOMP_PLAYERS");
    if (e && *e) {
        std::string s = e;
        for (int i = 0; i < HOST_MAX_PLAYERS && !s.empty(); i++) {
            const size_t k = s.find('|');
            v[i] = s.substr(0, k);
            s = k == std::string::npos ? std::string() : s.substr(k + 1);
        }
    } else {
        for (int i = 0; i < HOST_MAX_PLAYERS; i++) v[i] = settings().players[i];
    }
    for (int i = 0; i < HOST_MAX_PLAYERS; i++) {
        g_places[i].ident = v[i];
        g_ecrites[i] = settings().players[i];   // ce que recomp.ini contient (RECOMP_PLAYERS y est donc écrit)
        if (!v[i].empty()) HLOG("input", "player %d: controller %s remembered%s", i + 1, v[i].c_str(), e && *e ? " (RECOMP_PLAYERS)" : "");
    }
}

// Un joueur perd sa manette (g_places_lk tenu) : elle rejoint à son prochain appui, une fois relâchée ; le joueur
// l'oublie
void liberer(int j, const char* pourquoi) {
    Place& pl = g_places[j];
    pl.ident.clear();
    if (pl.cle.empty()) return;
    HLOG("input", "player %d left (%s): %s joins again on its next press", j + 1, pourquoi, pl.nom.c_str());
    menu::annonce(menu::AN_PARTI, j, pl.nom);
    g_partis.push_back(pl.cle);
    pl = Place{};
}
void echanger(int a, int b, const char* qui) {
    if (a < 0 || b < 0 || a >= HOST_MAX_PLAYERS || b >= HOST_MAX_PLAYERS || a == b) return;
    std::swap(g_places[a], g_places[b]);
    g_places[a].retenu = g_places[b].retenu = false;
    HLOG("input", "players %d and %d swapped by %s: %s, %s", a + 1, b + 1, qui,
         g_places[a].cle.empty() ? "no controller" : g_places[a].nom.c_str(),
         g_places[b].cle.empty() ? "no controller" : g_places[b].nom.c_str());
}

int joueur_de(const std::string& cle) {
    if (nb_joueurs() == 1) return 0;
    std::lock_guard<std::mutex> lk(g_places_lk);
    for (int i = 0; i < HOST_MAX_PLAYERS; i++)
        if (g_places[i].cle == cle) return i;
    return -1;
}

void voyant(sdl::Gamepad* g, int joueur) {   // numéro du joueur sur la manette (-1 : éteint)
    if (g && sdl::SetGamepadPlayerIndex) sdl::SetGamepadPlayerIndex(g, joueur);
}

// Manettes branchées. Sans le focus (et sans RECOMP_BACKGROUND_INPUT), elles restent listées, état vide : un joueur ne
// perd pas sa place quand la fenêtre passe en arrière-plan.
std::vector<Source> lire_sources(bool lire) {
    std::vector<Source> v;
    if (g_sdl) {
        static int tour = 0;
#ifdef _WIN32
        sdl::PumpEvents();
#endif   // (Linux : les événements de SDL sont traités par le fil principal, present.cpp)
        if (++tour % 30 == 0) suivre_pads();
        sdl::UpdateGamepads();
        for (Pad& pd : g_pads) {
            Source s;
            s.cle = "sdl:" + std::to_string(pd.id);
            s.ident = pd.ident;
            s.nom = pd.nom;
            s.g = pd.g;
            s.etat.xinput = true;
            if (lire) {
                // chaque bouton de la Switch : l'entrée choisie (settings().pad ; par défaut, la disposition par position)
                for (int i = 0; i < Settings::PAD_NB; i++)
                    if (entree_sdl(pd.g, settings().pad[i])) s.etat.buttons |= kBoutons[i];
                for (int e = Settings::P_SUD; e < Settings::P_NB; e++)
                    if (entree_sdl(pd.g, e)) s.brut |= 1u << e;
                // SDL : y positif vers le bas ; Switch : vers le haut
                auto ax = [&](int a, bool inv, int32_t dz) {
                    int32_t x = sdl::GetGamepadAxis(pd.g, a);
                    if (inv) x = -x;
                    return dead(std::max(-STICK_MAX, std::min(STICK_MAX, x)), dz);
                };
                s.etat.lx = ax(sdl::LEFTX, false, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
                s.etat.ly = ax(sdl::LEFTY, true, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
                s.etat.rx = ax(sdl::RIGHTX, false, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
                s.etat.ry = ax(sdl::RIGHTY, true, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
                s.brut_lx = s.etat.lx, s.brut_ly = s.etat.ly;
            }
            v.push_back(s);
        }
        return v;
    }
#ifdef _WIN32
    // XInput (sans SDL3.dll) : les 4 emplacements ; un emplacement vide n'est réinterrogé que toutes les 2 s
    // (XInputGetState sur un emplacement vide est lent)
    static uint64_t prochain[XUSER_MAX_COUNT] = {};
    const uint64_t t = GetTickCount64();
    for (DWORD n = 0; g_xget && n < XUSER_MAX_COUNT; n++) {
        if (t < prochain[n]) continue;
        XINPUT_STATE st{};
        if (g_xget(n, &st) != ERROR_SUCCESS) {
            prochain[n] = t + 2000;
            continue;
        }
        prochain[n] = 0;
        Source s;
        s.cle = "xinput:" + std::to_string(n);
        s.nom = "XInput controller " + std::to_string(n + 1);
        s.etat.xinput = true;
        if (lire) {
            const uint32_t e = entrees_xinput(st.Gamepad);   // mêmes réglages que les manettes SDL
            for (int i = 0; i < Settings::PAD_NB; i++)
                if (settings().pad[i] && (e >> settings().pad[i] & 1)) s.etat.buttons |= kBoutons[i];
            s.etat.lx = dead(st.Gamepad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
            s.etat.ly = dead(st.Gamepad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
            s.etat.rx = dead(st.Gamepad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
            s.etat.ry = dead(st.Gamepad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
            s.brut = e;
            s.brut_lx = s.etat.lx, s.brut_ly = s.etat.ly;
        }
        v.push_back(s);
    }
#else
    (void)lire;
#endif
    return v;
}

// Les manettes de ce tour réparties entre les joueurs : `p1` reçoit celle du joueur 1 (toutes si local_players = 1),
// g_joueurs celles des joueurs 2 à 4.
void repartir(const std::vector<Source>& src, HostPad& p1, uint64_t t) {
    auto mix = [](int32_t a, int32_t b) { return a ? a : b; };
    auto ajouter = [&](HostPad& d, const HostPad& e) {
        d.buttons |= e.buttons;
        d.lx = mix(d.lx, e.lx), d.ly = mix(d.ly, e.ly), d.rx = mix(d.rx, e.rx), d.ry = mix(d.ry, e.ry);
    };
    auto trouver = [&](const std::string& cle) -> const Source* {
        for (const Source& s : src)
            if (s.cle == cle) return &s;
        return nullptr;
    };
    const int n = nb_joueurs();
    std::lock_guard<std::mutex> lk(g_places_lk);
    g_nb_manettes = (int)src.size();
    for (HostPad& j : g_joueurs) j = HostPad{};
    const bool premier = !g_garde_fin;
    if (premier) memoire_lire(t);
    if (n == 1) {   // (les manettes gardées le restent, pour quand le co-op revient)
        for (const Source& s : src) ajouter(p1, s.etat);
        for (Place& pl : g_places) pl.cle.clear(), pl.nom.clear(), pl.retenu = false;
        g_appuis.clear();
        g_vues.clear();
        return;
    }
    auto tenu = [&](const std::string& cle) {
        return std::any_of(std::begin(g_places), std::end(g_places), [&](const Place& pl) { return pl.cle == cle; });
    };
    // appuis : nouveaux boutons de chaque manette ; une manette sans joueur est examinée MIROIR_MS plus tard
    for (auto it = g_appuis.begin(); it != g_appuis.end();)
        it = trouver(it->first) ? std::next(it) : g_appuis.erase(it);
    for (const Source& s : src) {
        Appui& a = g_appuis[s.cle];
        if (s.etat.buttons & ~a.boutons) {
            a.appuyes = s.etat.buttons;
            a.t = t;
            a.attente = !tenu(s.cle);
        }
        a.boutons = s.etat.buttons;
    }
    // manettes débranchées : leur joueur est libre, mais la garde (elle le reprend rebranchée)
    for (int i = 0; i < HOST_MAX_PLAYERS; i++) {
        Place& pl = g_places[i];
        if (pl.cle.empty() || trouver(pl.cle)) continue;
        HLOG("input", "player %d left (%s disconnected; it takes the player back when plugged in again)", i + 1, pl.nom.c_str());
        menu::annonce(menu::AN_PARTI, i, pl.nom);
        pl.cle.clear(), pl.nom.clear(), pl.retenu = false;
    }
    // moins de joueurs (local_players baissé depuis le menu en jeu) : les joueurs en trop rendent leur manette
    for (int i = n; i < HOST_MAX_PLAYERS; i++) liberer(i, "fewer local players");
    // manettes gardées (recomp.ini, launcher, débranchées puis rebranchées) : reprennent leur joueur dès qu'elles sont vues
    for (int i = 0; i < n; i++) {
        Place& pl = g_places[i];
        if (pl.ident.empty() || !pl.cle.empty()) continue;
        for (const Source& s : src)
            if (s.ident == pl.ident && !tenu(s.cle)) {
                pl.cle = s.cle, pl.nom = s.nom, pl.retenu = false;
                HLOG("input", "player %d: %s (remembered, no press needed)", i + 1, s.nom.c_str());
                menu::annonce(menu::AN_REJOINT, i, s.nom);
                g_appuis[s.cle].attente = false;
                break;
            }
    }
    const bool garde = t < g_garde_fin;
    // manettes renvoyées par le jeu : rejoignent de nouveau une fois tous leurs boutons relâchés
    g_partis.erase(std::remove_if(g_partis.begin(), g_partis.end(),
                                  [&](const std::string& cle) {
                                      const Source* s = trouver(cle);
                                      return !s || s->etat.buttons == 0;
                                  }),
                   g_partis.end());
    // la place du joueur dont `a` répète l'appui (même manette vue deux fois), ou null
    auto copie_de = [&](const Appui& a) -> const Place* {
        for (const Place& pl : g_places) {
            if (pl.cle.empty()) continue;
            const Appui& o = g_appuis[pl.cle];
            const uint64_t ecart = a.t > o.t ? a.t - o.t : o.t - a.t;
            if (o.appuyes == a.appuyes && ecart <= MIROIR_MS) return &pl;
        }
        return nullptr;
    };
    // manettes sans joueur : rejoignent, à leur appui, comme le plus petit joueur libre
    for (const Source& s : src) {
        Appui& a = g_appuis[s.cle];
        if (!a.attente || t - a.t < MIROIR_MS) continue;
        a.attente = false;
        if (tenu(s.cle) || std::find(g_partis.begin(), g_partis.end(), s.cle) != g_partis.end()) continue;
        // le plus petit joueur sans manette gardée ; à défaut (après GARDE_MS), celui d'une manette gardée débranchée. Le
        // joueur 1 n'attend sa manette gardée que pendant GARDE_MS : ensuite, la première manette qui appuie le prend.
        int libre = 0;
        while (libre < n && (!g_places[libre].cle.empty() || (!g_places[libre].ident.empty() && (garde || libre > 0))))
            libre++;
        if (libre == n && !garde) {
            libre = 0;
            while (libre < n && !g_places[libre].cle.empty()) libre++;
        }
        if (libre == n) continue;
        if (const Place* o = copie_de(a)) {
            HLOG("input", "%s pressed with %s: the same controller twice (Steam Input?), not a new player",
                 s.nom.c_str(), o->nom.c_str());
            continue;
        }
        g_places[libre] = Place{s.cle, s.nom, libre > 0, s.ident};
        HLOG("input", "player %d: %s", libre + 1, s.nom.c_str());
        // annonce à l'écran : un joueur 2 à 4, ou le joueur 1 quand d'autres manettes sont branchées (seul, rien à dire)
        if (libre > 0 || src.size() > 1) menu::annonce(menu::AN_REJOINT, libre, s.nom);
    }
    // voyants : le numéro de son joueur sur chaque manette, éteint sans joueur ; une manette branchée pendant la partie
    // est annoncée quand un joueur peut encore la prendre
    bool place_libre = false, quelquun = false;
    for (int i = 0; i < n; i++) (g_places[i].cle.empty() ? place_libre : quelquun) = true;
    for (const Source& s : src) {
        Appui& a = g_appuis[s.cle];
        int j = -1;
        for (int i = 0; i < n; i++)
            if (g_places[i].cle == s.cle) j = i;
        if (j != a.voyant) voyant(s.g, j), a.voyant = j;
        if (!premier && j < 0 && place_libre && quelquun && std::find(g_vues.begin(), g_vues.end(), s.cle) == g_vues.end())
            menu::annonce(menu::AN_BRANCHEE, -1, s.nom);
    }
    g_vues.clear();
    for (const Source& s : src) g_vues.push_back(s.cle);
    if (g_places[0].cle.empty())   // joueur 1 sans manette : toutes les manettes sans joueur le pilotent
        for (const Source& s : src)
            if (!tenu(s.cle)) ajouter(p1, s.etat);
    for (int i = 0; i < n; i++) {
        Place& pl = g_places[i];
        const Source* s = pl.cle.empty() ? nullptr : trouver(pl.cle);
        if (!s) continue;
        if (pl.retenu && s->etat.buttons == 0) pl.retenu = false;
        if (pl.retenu) continue;
        HostPad& d = i == 0 ? p1 : g_joueurs[i];
        HostPad e = s->etat;   // boutons de la manette de ce joueur (p2_pad_… ; lire_sources a appliqué ceux du joueur 1)
        e.buttons = boutons_de(s->brut, pad_de(settings(), i));
        ajouter(d, e);
        d.xinput = true;
        if (i > 0) d.buttons |= stick_dirs(d.lx, d.ly, BTN_LS_LEFT) | stick_dirs(d.rx, d.ry, BTN_RS_LEFT);
    }
}

// Manettes des joueurs changées (rejointe, échangée, rendue) : écrites dans recomp.ini (player1_controller…), où le
// launcher les relit à la fin de la partie (launcher/lanceur.cpp, reglages_lire). Une manette XInput n'a pas
// d'identité : son joueur s'écrit libre.
void memoire_ecrire() {
    std::vector<std::pair<std::string, std::string>> cles;
    {
        std::lock_guard<std::mutex> lk(g_places_lk);
        if (!g_garde_fin) return;
        for (int i = 0; i < HOST_MAX_PLAYERS; i++)
            if (g_places[i].ident != g_ecrites[i]) {
                g_ecrites[i] = g_places[i].ident;
                cles.push_back({cle_joueur(i), g_ecrites[i]});
            }
    }
    if (cles.empty()) return;
    const bool ok = settings_enregistrer(cles);
    HLOG("input", "players' controllers %s recomp.ini (%d change(s))", ok ? "written to" : "could NOT be written to", (int)cles.size());
}

}  // namespace

// stick droit du joueur 1 au dernier host_poll_input (clavier et manettes compris), pour sa visée au stick
std::atomic<int32_t> g_p1_rx{0}, g_p1_ry{0};

bool host_player_aim(int player, int32_t* rx, int32_t* ry) {
    if (player == 0) {
        *rx = g_p1_rx.load(std::memory_order_relaxed), *ry = g_p1_ry.load(std::memory_order_relaxed);
        return true;
    }
    HostPad p;
    if (!host_player_input(player, &p)) return false;
    *rx = p.rx, *ry = p.ry;
    return true;
}

bool host_player_input(int player, HostPad* out) {
    if (player < 1 || player >= HOST_MAX_PLAYERS) return false;
    std::lock_guard<std::mutex> lk(g_places_lk);
    if (g_places[player].cle.empty()) return false;
    *out = g_joueurs[player];
    return true;
}

int host_players_connected() {
    std::lock_guard<std::mutex> lk(g_places_lk);
    int n = 1;
    while (n < nb_joueurs() && !g_places[n].cle.empty()) n++;
    return n;
}

bool host_players_compact() {
    std::lock_guard<std::mutex> lk(g_places_lk);
    bool change = false;
    const int n = nb_joueurs();
    for (int i = 1; i < n; i++) {
        if (!g_places[i].cle.empty()) continue;
        for (int k = i + 1; k < n; k++)
            if (!g_places[k].cle.empty()) {
                HLOG("input", "player %d becomes player %d (the controller applet numbers the players in order): %s", k + 1,
                     i + 1, g_places[k].nom.c_str());
                std::swap(g_places[i], g_places[k]);
                change = true;
                break;
            }
    }
    return change;
}

void host_player_leave(int player) {
    if (player < 1 || player >= HOST_MAX_PLAYERS) return;
    std::lock_guard<std::mutex> lk(g_places_lk);
    liberer(player, "the game disconnected it");
}

void host_player_swap(int a, int b) {
    std::lock_guard<std::mutex> lk(g_places_lk);
    echanger(a, b, "the game");
}

// ---- joueurs pour le menu en jeu (menu.h, espace hote) : page Joueurs
namespace menu {
namespace hote {
std::vector<std::string> joueurs() {
    std::lock_guard<std::mutex> lk(g_places_lk);
    std::vector<std::string> v;
    for (int i = 0; i < nb_joueurs(); i++) v.push_back(g_places[i].nom);
    return v;
}
std::vector<bool> joueurs_gardes() {
    std::lock_guard<std::mutex> lk(g_places_lk);
    std::vector<bool> v;
    for (int i = 0; i < nb_joueurs(); i++) v.push_back(g_places[i].cle.empty() && !g_places[i].ident.empty());
    return v;
}
int manettes() { return g_nb_manettes.load(); }
void joueur_liberer(int j) {
    if (j < 0 || j >= HOST_MAX_PLAYERS) return;
    std::lock_guard<std::mutex> lk(g_places_lk);
    liberer(j, "released from the in-game menu");
}
void joueurs_echanger(int a, int b) {
    std::lock_guard<std::mutex> lk(g_places_lk);
    echanger(a, b, "the in-game menu");
}
}  // namespace hote
}  // namespace menu

HostPad host_poll_input() {
    std::call_once(g_once, init);
    HostPad p;
    if (gfx_window_focused()) {
        const unsigned* K = settings().keys;   // une touche par action (recomp.ini, page Contrôles du launcher)
        // actions appuyées : touches du clavier (et leurs combinaisons), puis entrées de la souris en mode souris
        // (hle_kbm.cpp), chacune donnée à une action de la manette (bouton, direction d'un stick, SL, SR)
        bool actif[Settings::K_NB];
        touches_actives(actif);
        const uint32_t souris = kbm_mouse_buttons();
        for (int i = 0; i < Settings::M_NB; i++)
            if ((souris >> i & 1) && settings().mouse_buttons[i] >= 0) actif[settings().mouse_buttons[i]] = true;
        for (int i = 0; i <= Settings::K_RIGHT; i++)
            if (actif[i]) p.buttons |= kBoutons[i];
        for (int i = Settings::K_LSL; i <= Settings::K_RSR; i++)
            if (actif[i]) p.buttons |= BTN_LEFT_SL << (i - Settings::K_LSL);
        // touches de confort des menus, sauf si le joueur a donné cette touche à une action (seule ou en combinaison)
        auto libre = [&](unsigned sc) {
            for (int i = 0; i < Settings::K_NB; i++)
                if ((K[i] & 0xFFFF) == sc) return false;
            return true;
        };
        if (libre(0x1C) && libre(0xE01C) && key_vk(VK_RETURN)) p.buttons |= BTN_A;   // Entrée, et celle du pavé
        if (libre(0x0E) && key_vk(VK_BACK)) p.buttons |= BTN_B;
        if (libre(0x01) && key_vk(VK_ESCAPE)) p.buttons |= BTN_PLUS;
        if (libre(0x0F) && key_vk(VK_TAB)) p.buttons |= BTN_MINUS;
        p.lx = axis(actif[Settings::K_LS_LEFT], actif[Settings::K_LS_RIGHT]);
        p.ly = axis(actif[Settings::K_LS_DOWN], actif[Settings::K_LS_UP]);
        p.rx = axis(actif[Settings::K_RS_LEFT], actif[Settings::K_RS_RIGHT]);
        p.ry = axis(actif[Settings::K_RS_DOWN], actif[Settings::K_RS_UP]);
    }
    // Manettes lues seulement quand la fenêtre du jeu est active, comme le clavier : sinon une partie jouée ailleurs
    // avec la même manette pilotait aussi le jeu (le 2026-11-09, 17 appuis sur Start = « + » pendant un test en
    // arrière-plan avaient mis la cinématique en pause).
    // RECOMP_BACKGROUND_INPUT=1 : manettes lues même sans le focus (ancien comportement).
    static const bool background = getenv("RECOMP_BACKGROUND_INPUT") != nullptr;
    const bool lire = background || gfx_window_focused();
    auto mix = [](int32_t a, int32_t b) { return a ? a : b; };   // le clavier prime
    const std::vector<Source> sources = lire_sources(lire);
    // pour le menu en jeu (menu.h) : entrées de toutes les manettes par position (un bit par Settings::P_*), sans les
    // réglages du joueur, et stick gauche de la première manette qui le penche
    uint32_t brut = 0;
    int32_t brut_lx = 0, brut_ly = 0;
    for (const Source& s : sources) {
        p.xinput = true;
        brut |= s.brut;
        brut_lx = mix(brut_lx, s.brut_lx), brut_ly = mix(brut_ly, s.brut_ly);
    }
    HostPad p1;
    repartir(sources, p1, GetTickCount64());
    memoire_ecrire();
    p.buttons |= p1.buttons;
    p.lx = mix(p.lx, p1.lx), p.ly = mix(p.ly, p1.ly), p.rx = mix(p.rx, p1.rx), p.ry = mix(p.ry, p1.ry);
    appliquer_vibrations(lire && !menu::ouvert());   // pas de vibrations pendant que le menu en jeu est ouvert
    // Menu en jeu : il lit la manette lui-même (le clavier lui vient de la fenêtre) ; ouvert, le jeu ne reçoit rien, et
    // rien non plus juste après sa fermeture tant qu'un bouton reste appuyé (celui qui l'a fermé ne passe pas au jeu).
    menu::manette(brut, brut_lx, brut_ly);
    {   // entrées de la manette de chaque joueur (page Manette du menu : le bouton d'un joueur se prend sur la sienne)
        uint32_t bj[HOST_MAX_PLAYERS] = {};
        std::lock_guard<std::mutex> lk(g_places_lk);
        for (int i = 0; i < HOST_MAX_PLAYERS; i++)
            for (const Source& s : sources)
                if (!g_places[i].cle.empty() && s.cle == g_places[i].cle) bj[i] = s.brut;
        menu::manettes_joueurs(bj);
    }
    if (menu::masquer((p.buttons & 0xFFFF) == 0)) {
        const bool branchee = p.xinput;
        p = HostPad{};
        p.xinput = branchee;
        std::lock_guard<std::mutex> lk(g_places_lk);   // les joueurs 2 à 4 non plus
        for (HostPad& j : g_joueurs) j.buttons = 0, j.lx = j.ly = j.rx = j.ry = 0;
    }
    // diagnostic : RECOMP_AUTOPRESS=1 appuie sur A 100 ms toutes les 2 s (tests sans écran) ;
    // RECOMP_AUTOPRESS_UNTIL=s : seulement pendant les s premières secondes (écran titre), le jeu se
    // déroule ensuite sans passer les cinématiques
    static const bool autopress = getenv("RECOMP_AUTOPRESS") != nullptr;
    static const long press_until = getenv("RECOMP_AUTOPRESS_UNTIL") ? atol(getenv("RECOMP_AUTOPRESS_UNTIL")) : -1;
    static const uint64_t t_first = GetTickCount64();
    bool pressing = autopress || (press_until >= 0 && GetTickCount64() - t_first < (uint64_t)press_until * 1000);
    const uint64_t ms = GetTickCount64() - t_first;
    input_record(ms, p.buttons | stick_dirs(p.lx, p.ly, BTN_LS_LEFT) | stick_dirs(p.rx, p.ry, BTN_RS_LEFT));
    if (pressing && (GetTickCount64() % 2000) < 100) p.buttons |= BTN_A;
    const uint64_t script = key_script_buttons(ms);
    p.buttons |= script & ~((BTN_LS_LEFT | BTN_RS_LEFT) * 0xF);
    // directions de stick du script : stick penché à fond, sauf si le joueur le penche déjà
    auto dir = [&](uint64_t base, int i) { return (script & base << i) != 0; };
    if (!p.lx && !p.ly) p.lx = axis(dir(BTN_LS_LEFT, 0), dir(BTN_LS_LEFT, 2)), p.ly = axis(dir(BTN_LS_LEFT, 3), dir(BTN_LS_LEFT, 1));
    if (!p.rx && !p.ry) p.rx = axis(dir(BTN_RS_LEFT, 0), dir(BTN_RS_LEFT, 2)), p.ry = axis(dir(BTN_RS_LEFT, 3), dir(BTN_RS_LEFT, 1));
    p.buttons |= stick_dirs(p.lx, p.ly, BTN_LS_LEFT) | stick_dirs(p.rx, p.ry, BTN_RS_LEFT);
    g_p1_rx.store(p.rx, std::memory_order_relaxed), g_p1_ry.store(p.ry, std::memory_order_relaxed);
    return p;
}

}  // namespace hos
