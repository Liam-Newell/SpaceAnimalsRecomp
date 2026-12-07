// Service HLE des entrées (hid) : ressource d'applet et sa mémoire partagée, que le SDK lit
// directement. On y présente une manette Pro (style FullKey) connectée en joueur 1, alimentée à
// 60 Hz par le clavier et les manettes de l'hôte (input.cpp). Co-op local (réglage local_players) : les joueurs 2 à 4
// (Npad No2 à No4) sont connectés tant qu'une manette de l'hôte les tient, dans un style que le jeu accepte
// (style_autres) ; l'applet « manettes » du jeu (nn::hid::ShowControllerSupport) répond avec ces joueurs.
//
// Disposition de la mémoire partagée (lue dans NpadSharedMemoryAccessor::Attach du SDK 21, identique
// à celle de la Switch 1 pour les Npad) :
//   0x9A00 + i × 0x5000 : état interne du Npad i (No1..No8 = 0..7, Handheld = 8, Other = 9)
//   0x3E200            : NpadCondition (nouveau) { u32 dernier Npad actif, u8 valide (+4),
//                        u32 type de maintien (+8), u8 initialisé (+0xc) }
// État interne Npad : +0 style, +4 mode d'assignation, +8 couleurs FullKey, +0x14 couleurs Joy-Con,
// +0x28 LIFO FullKey (puis Handheld, JoyDual… de 0x350 octets), +0x4188 type de périphérique,
// +0x4190 propriétés système, +0x419c batteries.
// LIFO : { u64 horodatage, u64 capacité (17), u64 queue, u64 nombre, 17 × { u64 séquence (impaire
// pendant l'écriture), état 0x28 } } ; état = { u64 n° d'échantillon, u64 boutons, sticks
// gauche/droit (s32 x, y), u32 attributs (bit 0 connecté), u32 réservé }. Le SDK exige des numéros
// d'échantillon consécutifs.
//
// Réglage mouse_keyboard (mode souris, hle_kbm.cpp) : la manette est présentée comme une paire de Joy-Con 2, seul
// type de manette avec lequel le jeu joue à la souris (« joycon-dual-ms », style bit 12) quand il accepte ce style,
// comme une paire de Joy-Con ordinaire (bit 2) sinon (style_npad). Le SDK lit ces deux styles avec
// GetNpadState(NpadJoyDualState) dans le LIFO JoyDual (+0x6c8, lu dans le SDK 21 : queue +0x6d8, nombre +0x6e0) ; le
// jeu exige les attributs « Joy-Con gauche et droit connectés » (bits 2 et 4). Mêmes boutons et sticks.
#include "gfx.h"
#include "settings.h"
#include "svc_util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

namespace hos {
namespace {

constexpr uint64_t HID_SHMEM_SIZE = 0x40000;
constexpr uint64_t NPAD_BASE = 0x9A00, NPAD_STRIDE = 0x5000, NPAD_COND = 0x3E200;
constexpr uint64_t LIFO_FULLKEY = 0x28, LIFO_N = 17, LIFO_ENTRY = 0x30;
constexpr uint32_t STYLE_FULLKEY = 1u << 0, DEVICE_FULLKEY = 1u << 0;
// paire de Joy-Con 2 (mode souris) : style « joycon-dual-ms » du jeu, LIFO JoyDual, Joy-Con gauche et droit (types de
// périphérique de la Switch 1) ; attributs : connectée, Joy-Con gauche connecté, Joy-Con droit connecté
constexpr uint64_t LIFO_JOYDUAL = 0x6c8;
constexpr uint32_t STYLE_JOYDUAL2 = 1u << 12, DEVICE_JOYDUAL = (1u << 4) | (1u << 5);
constexpr uint32_t ATTR_CONNECTE = 1u << 0, ATTR_JOYDUAL = ATTR_CONNECTE | (1u << 2) | (1u << 4);

constexpr uint32_t STYLE_JOYDUAL = 1u << 2;

// Paire de Joy-Con 2 présentée comme le fait la console : selon les styles que le jeu accepte à cet instant
// (SetSupportedNpadStyleSet, commande 100), « joycon-dual-ms » (bit 12) s'il est accepté, sinon une paire de Joy-Con
// ordinaire (bit 2), sinon une manette Pro. Le jeu n'accepte le bit 12 que pour son mode souris (input.set_joycon_mode,
// main+0xba66538 : type 2 du jeu → 0x1000) ; ailleurs, la campagne solo par exemple, il demande une paire ordinaire et
// refuse sans rien dire une manette d'un autre style (le 2026-11-19 : « Einzelspieler » sans effet). Les deux LIFO
// (FullKey et JoyDual) reçoivent chaque état.
std::atomic<uint32_t> g_styles_acceptes{STYLE_JOYDUAL};
bool joycon2() { return settings().mouse_keyboard; }
uint32_t style_npad() {
    if (!joycon2()) return STYLE_FULLKEY;
    static std::atomic<uint32_t> dernier{STYLE_JOYDUAL};   // aucun style connu accepté (0 pendant un changement) : on garde
    const uint32_t a = g_styles_acceptes.load();
    if (a & STYLE_JOYDUAL2) dernier = STYLE_JOYDUAL2;
    else if (a & STYLE_JOYDUAL) dernier = STYLE_JOYDUAL;
    else if (a & STYLE_FULLKEY) dernier = STYLE_FULLKEY;
    return dernier.load();
}

std::shared_ptr<KObject>& hid_shmem() {
    static std::shared_ptr<KObject> s;
    if (!s) kernel_create_shared_memory(HID_SHMEM_SIZE, &s);
    return s;
}

std::atomic<uint32_t> g_hold_type{1};   // NpadJoyHoldType : 0 vertical, 1 horizontal

// Style des joueurs 2 à 4 (co-op local) : une manette Pro si le jeu l'accepte (ou n'a encore rien dit), sinon une paire
// de Joy-Con ordinaire, que le jeu demande dans certains modes et sans laquelle il refuse la manette sans rien dire
// (voir style_npad) ; jamais le style souris (bit 12), réservé au joueur 1.
uint32_t style_autres() {
    const uint32_t a = g_styles_acceptes.load();
    if (!a || (a & STYLE_FULLKEY)) return STYLE_FULLKEY;
    if (a & (STYLE_JOYDUAL | STYLE_JOYDUAL2)) return STYLE_JOYDUAL;
    return STYLE_FULLKEY;
}

// Événement « styles des Npad changés » (AcquireNpadStyleSetUpdateEventHandle, commande 106) : signalé quand un joueur
// se connecte ou se déconnecte, pour que le jeu relise les Npad.
Event& evenement_styles() {
    static Event e(false, "hid:106 (styles des Npad)");
    return e;
}

template <class T>
void st(uint8_t* p, T v) { __atomic_store_n((T*)p, v, __ATOMIC_RELEASE); }
template <class T>
T ld(const uint8_t* p) { return __atomic_load_n((const T*)p, __ATOMIC_ACQUIRE); }

// Npad du joueur `joueur` (0 : No1 … 3 : No4)
uint8_t* npad(uint8_t* m, int joueur) { return m + NPAD_BASE + (uint64_t)joueur * NPAD_STRIDE; }

// Manette connectée : joueur 1 (style_npad, et NpadCondition), ou joueurs 2 à 4 (style_autres) ; les deux LIFO
// (FullKey et JoyDual) prêts : push_npad écrit dans les deux pour une paire de Joy-Con
void write_static(uint8_t* m, int joueur = 0) {
    uint8_t* n = npad(m, joueur);
    const uint32_t style = joueur ? style_autres() : style_npad();
    const bool dual = joueur ? style == STYLE_JOYDUAL : joycon2();
    st<uint32_t>(n + 0x00, style);
    st<uint32_t>(n + 0x04, 0);            // assignation : double
    st<uint32_t>(n + 0x08, 0);            // couleurs FullKey : valides
    st<uint32_t>(n + 0x0c, 0x2d2d2d);     // corps
    st<uint32_t>(n + 0x10, 0xe6e6e6);     // boutons
    st<uint32_t>(n + 0x14, 0);            // couleurs Joy-Con : valides (corps, boutons du gauche puis du droit)
    st<uint32_t>(n + 0x18, 0x2d2d2d);
    st<uint32_t>(n + 0x1c, 0xe6e6e6);
    st<uint32_t>(n + 0x20, 0x2d2d2d);
    st<uint32_t>(n + 0x24, 0xe6e6e6);
    st<uint64_t>(n + LIFO_FULLKEY + 8, LIFO_N);
    if (dual || joueur) st<uint64_t>(n + LIFO_JOYDUAL + 8, LIFO_N);
    st<uint32_t>(n + 0x4188, dual ? DEVICE_JOYDUAL : DEVICE_FULLKEY);
    st<uint64_t>(n + 0x4190, (1u << 13) | (1u << 14) | (1u << 15));   // utilise +, -, croix
    for (int i = 0; i < 3; i++) st<uint32_t>(n + 0x419c + 4 * i, 4);   // batteries pleines
    if (joueur) return;
    uint8_t* c = m + NPAD_COND;
    st<uint32_t>(c + 0x0, 0);             // dernier actif : No1
    st<uint8_t>(c + 0x4, 1);
    st<uint32_t>(c + 0x8, g_hold_type.load());
    st<uint8_t>(c + 0xc, 1);
}

void lifo_push(uint8_t* L, uint64_t sample, const HostPad& p, uint32_t attr) {
    uint64_t tail = ld<uint64_t>(L + 0x10), count = ld<uint64_t>(L + 0x18);
    uint64_t nt = (tail + 1) % LIFO_N;
    uint8_t* e = L + 0x20 + nt * LIFO_ENTRY;
    uint64_t seq = ld<uint64_t>(e);
    seq = (seq | 1) + 1;                  // pair suivant
    st<uint64_t>(e, seq - 1);             // impair : écriture en cours
    uint8_t* s = e + 8;
    memcpy(s + 0x00, &sample, 8);
    memcpy(s + 0x08, &p.buttons, 8);
    memcpy(s + 0x10, &p.lx, 4);
    memcpy(s + 0x14, &p.ly, 4);
    memcpy(s + 0x18, &p.rx, 4);
    memcpy(s + 0x1c, &p.ry, 4);
    const uint32_t rsv = 0;
    memcpy(s + 0x20, &attr, 4);
    memcpy(s + 0x24, &rsv, 4);
    st<uint64_t>(e, seq);
    st<uint64_t>(L + 0x00, sample);
    st<uint64_t>(L + 0x10, nt);
    st<uint64_t>(L + 0x18, std::min<uint64_t>(count + 1, LIFO_N - 1));
}

// état d'un joueur dans le LIFO FullKey, et dans le LIFO JoyDual pour une paire de Joy-Con ; style présenté tenu à
// jour (il suit les styles acceptés par le jeu : style_npad pour le joueur 1 en mode souris, style_autres pour les
// joueurs 2 à 4)
void push_npad(uint8_t* m, uint64_t sample, const HostPad& p, int joueur = 0) {
    uint8_t* n = npad(m, joueur);
    if (joueur || joycon2()) {
        const uint32_t s = joueur ? style_autres() : style_npad();
        if (ld<uint32_t>(n) != s) {
            st<uint32_t>(n, s);
            st<uint32_t>(n + 0x4188, s == STYLE_FULLKEY ? DEVICE_FULLKEY : DEVICE_JOYDUAL);
            HLOG("hid", "player %d now shown as %s (styles accepted by the game: 0x%x)", joueur + 1,
                 s == STYLE_JOYDUAL2 ? "a Joy-Con 2 pair with mouse (joycon-dual-ms)"
                 : s == STYLE_JOYDUAL ? "a Joy-Con pair (joycon-dual)" : "a Pro controller",
                 g_styles_acceptes.load());
            kernel_signal(evenement_styles().obj.get(), true);
        }
        if (s != STYLE_FULLKEY) lifo_push(n + LIFO_JOYDUAL, sample, p, ATTR_JOYDUAL);
    }
    lifo_push(n + LIFO_FULLKEY, sample, p, ATTR_CONNECTE);
}

// Joueur 2 à 4 dont la manette est partie : aucun style, aucun périphérique, et un dernier état « déconnecté »
void disconnect_npad(uint8_t* m, uint64_t sample, int joueur) {
    uint8_t* n = npad(m, joueur);
    st<uint32_t>(n + 0x00, 0);
    st<uint32_t>(n + 0x4188, 0);
    lifo_push(n + LIFO_FULLKEY, sample, HostPad{}, 0);
    lifo_push(n + LIFO_JOYDUAL, sample, HostPad{}, 0);
}

void input_thread() {
    uint64_t sample = 0, last_buttons = ~0ull;
    int last_xinput = -1;
    // joueurs 2 à 4 : connectés ou non, et leurs numéros d'échantillon (consécutifs pour chaque Npad, comme l'exige le
    // SDK, y compris à travers une déconnexion)
    bool connectes[HOST_MAX_PLAYERS] = {};
    uint64_t samples[HOST_MAX_PLAYERS] = {};
    // RECOMP_INPUT_LOG=1 : chaque changement de boutons et chaque (dé)connexion de la manette XInput
    static const bool input_log = getenv("RECOMP_INPUT_LOG") != nullptr;
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        next += std::chrono::microseconds(16667);
        std::this_thread::sleep_until(next);
        uint8_t* m = kernel_shmem_ptr(hid_shmem().get());
        if (!m) continue;
        HostPad p = host_poll_input();
        st<uint32_t>(m + NPAD_COND + 0x8, g_hold_type.load());
        push_npad(m, ++sample, p);
        bool change = false;
        for (int j = 1; j < HOST_MAX_PLAYERS; j++) {
            HostPad pj;
            const bool on = host_player_input(j, &pj);
            if (on != connectes[j]) {
                change = true;
                connectes[j] = on;
                if (on) write_static(m, j);
                else disconnect_npad(m, ++samples[j], j);
                HLOG("hid", "player %d %s", j + 1,
                     !on ? "disconnected"
                     : style_autres() == STYLE_JOYDUAL ? "connected as a Joy-Con pair" : "connected as a Pro controller");
            }
            if (on) push_npad(m, ++samples[j], pj, j);
        }
        if (change) kernel_signal(evenement_styles().obj.get(), true);
        if (p.buttons != last_buttons && (g_verbose >= 2 || input_log))
            HLOG("hid", "buttons 0x%llx, sticks (%d,%d) (%d,%d)", (unsigned long long)p.buttons, p.lx, p.ly,
                 p.rx, p.ry);
        if (input_log && (int)p.xinput != last_xinput)
            HLOG("hid", "host XInput controller %s", p.xinput ? "present" : "absent");
        last_buttons = p.buttons;
        last_xinput = p.xinput;
    }
}

void start_input() {
    static std::once_flag once;
    std::call_once(once, [] {
        uint8_t* m = kernel_shmem_ptr(hid_shmem().get());
        write_static(m);
        push_npad(m, 0, HostPad{});   // un premier état « connecté »
        std::thread(input_thread).detach();
        HLOG("hid", "emulated %s connected (player 1)",
             joycon2() ? "Joy-Con 2 pair (mouse mode)" : "Pro controller");
    });
}

std::shared_ptr<Service> make_applet_resource() {
    return svc("hid:IAppletResource", [](Request& r) {
        if (r.cmd == 0) {   // GetSharedMemoryHandle
            start_input();
            r.out_copy.push_back(kernel_new_handle(hid_shmem()));
            return true;
        }
        return false;
    });
}

// commandes connues qui renvoient un handle d'événement (copie) ; 106 (AcquireNpadStyleSetUpdateEventHandle) a le sien
const std::set<uint32_t> k_event_cmds = {40, 211, 309, 525, 1001};

std::shared_ptr<Service> make_hid(const char* n) {
    return svc(n, [](Request& r) {
        if (r.cmd == 0) {   // CreateAppletResource(aruid)
            r.out_objects.push_back(make_applet_resource());
            return true;
        }
        if (r.cmd == 106) {   // AcquireNpadStyleSetUpdateEventHandle(aruid, Npad, …) : connexions des joueurs
            r.out_copy.push_back(evenement_styles().copy());
            return true;
        }
        if (r.cmd == 107 && r.in_size >= 4) {   // DisconnectNpad(Npad, aruid) : la manette de ce joueur le quitte
            const uint32_t id = r.arg<uint32_t>(0);
            if (id >= 1 && id < (uint32_t)HOST_MAX_PLAYERS) host_player_leave((int)id);
            else HLOG("hid", "DisconnectNpad(0x%x): kept", id);
            r.out.assign(0x40, 0);
            return true;
        }
        if (r.cmd == 125 && r.in_size >= 8) {   // SwapNpadAssignment(Npad, Npad, aruid) : le jeu échange deux joueurs
            const uint32_t a = r.arg<uint32_t>(0), b = r.arg<uint32_t>(4);
            if (a < (uint32_t)HOST_MAX_PLAYERS && b < (uint32_t)HOST_MAX_PLAYERS) host_player_swap((int)a, (int)b);
            else HLOG("hid", "SwapNpadAssignment(0x%x, 0x%x): kept", a, b);
            kernel_signal(evenement_styles().obj.get(), true);
            r.out.assign(0x40, 0);
            return true;
        }
        if (k_event_cmds.count(r.cmd)) {
            static Event e(false, "svc_hid.cpp:40");
            r.out_copy.push_back(e.copy());
            return true;
        }
        if (r.cmd == 200 && r.in_size >= 4) {   // GetVibrationDeviceInfo(handle) → { type, position }
            // poignée { style, joueur, côté (0 gauche, 1 droite), - } : moteur linéaire (vibration HD) de ce côté
            const uint32_t h = r.arg<uint32_t>(0);
            const uint32_t info[2] = {1, ((h >> 16) & 0xff) == 1 ? 2u : 1u};
            r.out.assign((const uint8_t*)info, (const uint8_t*)info + 8);
            static bool vu = false;
            if (!vu) HLOG("hid", "GetVibrationDeviceInfo(0x%08x): linear motor", h), vu = true;
            return true;
        }
        if (r.cmd == 205) {   // IsVibrationPermitted → oui (le réglage du launcher règle l'intensité)
            r.out.assign(8, 0);
            r.out[0] = 1;
            return true;
        }
        if (r.cmd == 203) {   // CreateActiveVibrationDeviceList → IActiveVibrationDeviceList
            r.out_objects.push_back(svc("hid:IActiveVibrationDeviceList", [](Request&) { return true; }));
            return true;
        }
        if (r.cmd == 100 && r.in_size >= 4) {   // SetSupportedNpadStyleSet(styles, aruid) : suivi pour la paire de Joy-Con 2
            const uint32_t s = r.arg<uint32_t>(0);
            static std::atomic<int> nlog{0};
            if (g_styles_acceptes.exchange(s) != s && joycon2() && nlog++ < 40)
                HLOG("hid", "SetSupportedNpadStyleSet: styles 0x%x accepted by the game", s);
        }
        if (r.cmd == 101 && joycon2()) {   // GetSupportedNpadStyleSet(aruid) → styles acceptés
            // Le jeu en déduit, à la création de sa fenêtre, pour quels styles demander les capteurs de mouvement
            // (main+0xba68b5c : GetSixAxisSensorHandles avec les styles acceptés) ; 0 : aucun capteur, et sans
            // capteur le mode souris ne s'allume jamais (player_input.vscript, Joy-Con droit couché sur la tranche).
            const uint32_t s = g_styles_acceptes.load();
            r.out.assign(8, 0);
            memcpy(r.out.data(), &s, 4);
            return true;
        }
        if (r.cmd == 120 && r.in_size >= 16) {   // SetNpadJoyHoldType(aruid, type)
            g_hold_type = (uint32_t)r.arg<uint64_t>(8);
            HLOG("hid", "SetNpadJoyHoldType: arguments 0x%llx 0x%llx → type %u",
                 (unsigned long long)r.arg<uint64_t>(0), (unsigned long long)r.arg<uint64_t>(8), g_hold_type.load());
        }
        // activations, réglages (style de manette, vibrations…) : acceptés, sortie nulle.
        // Journalisées une fois pour savoir lesquelles il faudra vraiment implémenter.
        r.out.assign(0x40, 0);
        static std::mutex m;
        static std::set<uint32_t> seen;
        std::lock_guard<std::mutex> lk(m);
        if (seen.insert(r.cmd).second)
            HLOG("hid", "command %u accepted (input %zu bytes, A%zu B%zu X%zu C%zu)", r.cmd, r.in_size,
                 r.a.size(), r.b.size(), r.x.size(), r.c.size());
        return true;
    });
}

// nn::hid::SendVibrationValue(const VibrationDeviceHandle&, const VibrationValue&) : appelée par le jeu (vibrations
// HD, dont celles tirées du son par nn::hid::VibrationConverter). La poignée vient de GetVibrationDeviceHandles
// (code du SDK) : { style, joueur, côté, - } ; la valeur : { amplitude basse, fréquence basse, amplitude haute,
// fréquence haute } en flottants. Remplacée par une fonction native : la vibration va à la manette de l'hôte du joueur
// visé (Npad No1 à No4 ; 0x20, portable : joueur 1).
void send_vibration_value(CPUState* ctx) {
    const uint8_t* h = (const uint8_t*)ctx->x[0];
    const float* v = (const float*)ctx->x[1];
    if (!h || !v) return;
    const int joueur = h[1] == 0x20 ? 0 : h[1];
    if (joueur < HOST_MAX_PLAYERS) host_set_vibration(joueur, h[2] == 1 ? 1 : 0, v[0], v[1], v[2], v[3]);
}

// nn::hid::ShowControllerSupport(ControllerSupportResultInfo*, const ControllerSupportArg&) : l'applet « manettes » de
// la console (choix du nombre de joueurs, une manette chacun), lancée par le SDK au travers des services d'applets de
// bibliothèque, qui n'existent pas ici. Sa réponse à la place : les joueurs connectés (host_players_connected : le
// joueur 1, puis chaque manette jointe), au plus player_count_max, et le Npad No1 choisi. ControllerSupportArg :
// { s8 player_count_min, s8 player_count_max, … } ; ControllerSupportResultInfo : { s8 player_count, -, u32 Npad choisi
// (+4) }. Comme kart-recomp (host/overrides.cpp) : moins de joueurs que demandé n'est pas une erreur, le jeu le dit
// lui-même (une manette rejoint à son premier appui ; l'applet peut être rouverte).
void show_controller_support(CPUState* ctx) {
    uint8_t* info = (uint8_t*)ctx->x[0];
    const int8_t* arg = (const int8_t*)ctx->x[1];
    const int min = arg ? arg[0] : 0, max = arg ? arg[1] : 0;
    int n = host_players_connected();
    if (max > 0) n = std::min(n, max);
    HLOG("hid", "controller applet (nn::hid::ShowControllerSupport), %d to %d players: %d%s", min, max, n,
         n < min ? " (fewer than asked: a controller joins on its first press)" : "");
    if (info) {
        info[0] = (uint8_t)(int8_t)n;
        const uint32_t no1 = 0;
        memcpy(info + 4, &no1, 4);
    }
    ctx->x[0] = 0;   // nn::Result : succès
}

struct Registrar {
    Registrar() {
        for (const char* n : {"hid", "hid:sys", "hid:dbg"})
            register_service(n, [n] { return make_hid(n); });
    }
} g_reg;

}  // namespace

void hle_hid_init() {
    if (override_export("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE",
                        send_vibration_value))
        HLOG("hle", "rumble: nn::hid::SendVibrationValue → host controller");
    if (override_export("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE",
                        show_controller_support))
        HLOG("hle", "controller applet: nn::hid::ShowControllerSupport → players joined on the host (local co-op)");
}

}  // namespace hos
