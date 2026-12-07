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
#include <string>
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

// Un Joy-Con 2 seul, tenu à l'horizontale (bits 13 et 14, gauche et droit : même ordre que les bits 3 et 4 de la Switch
// 1) : la campagne en co-op local n'accepte que ceux-là (SetSupportedNpadStyleSet 0x6000, le 2026-12-07), un joueur pilote,
// l'autre est artilleur et vise avec le capteur souris de son Joy-Con (hle_kbm.cpp). LIFO JoyLeft et JoyRight (après
// JoyDual, même taille), Joy-Con gauche ou droit (types de périphérique de la Switch 1), attribut « Joy-Con gauche (ou
// droit) connecté ».
constexpr uint32_t STYLE_JOYLEFT2 = 1u << 13, STYLE_JOYRIGHT2 = 1u << 14, STYLES_SEUL = STYLE_JOYLEFT2 | STYLE_JOYRIGHT2;
constexpr uint64_t LIFO_JOYLEFT = 0xa18, LIFO_JOYRIGHT = 0xd68;
constexpr uint32_t DEVICE_JOYLEFT = 1u << 4, DEVICE_JOYRIGHT = 1u << 5;
constexpr uint32_t ATTR_JOYLEFT = ATTR_CONNECTE | (1u << 2), ATTR_JOYRIGHT = ATTR_CONNECTE | (1u << 4);

// Paire de Joy-Con 2 présentée comme le fait la console : selon les styles que le jeu accepte à cet instant
// (SetSupportedNpadStyleSet, commande 100), « joycon-dual-ms » (bit 12) s'il est accepté, sinon une paire de Joy-Con
// ordinaire (bit 2), sinon une manette Pro. Le jeu n'accepte le bit 12 que pour son mode souris (input.set_joycon_mode,
// main+0xba66538 : type 2 du jeu → 0x1000) ; ailleurs, la campagne solo par exemple, il demande une paire ordinaire et
// refuse sans rien dire une manette d'un autre style (le 2026-11-19 : « Einzelspieler » sans effet). Les deux LIFO
// (FullKey et JoyDual) reçoivent chaque état.
std::atomic<uint32_t> g_styles_acceptes{STYLE_JOYDUAL};
bool joycon2() { return settings().mouse_keyboard; }

// Joy-Con 2 seul du joueur j quand le jeu n'accepte qu'un Joy-Con seul (aucune manette Pro, aucune paire) : gauche pour
// les joueurs 1 et 3, droit pour 2 et 4 (comme une paire partagée entre deux joueurs), l'autre si le jeu n'accepte que
// lui ; 0 sinon. La manette du joueur reste celle qu'il tient : seul ce que voit le jeu change.
uint32_t style_seul(int j) {
    const uint32_t a = g_styles_acceptes.load();
    if (!(a & STYLES_SEUL) || (a & (STYLE_FULLKEY | STYLE_JOYDUAL | STYLE_JOYDUAL2))) return 0;
    const uint32_t voulu = j % 2 ? STYLE_JOYRIGHT2 : STYLE_JOYLEFT2;
    return (a & voulu) ? voulu : (a & STYLES_SEUL);
}
uint32_t device_de(uint32_t style) {
    return style == STYLE_FULLKEY ? DEVICE_FULLKEY : style == STYLE_JOYLEFT2 ? DEVICE_JOYLEFT
                                                   : style == STYLE_JOYRIGHT2 ? DEVICE_JOYRIGHT : DEVICE_JOYDUAL;
}
const char* nom_style(uint32_t s) {
    return s == STYLE_JOYDUAL2 ? "a Joy-Con 2 pair with mouse (joycon-dual-ms)" : s == STYLE_JOYDUAL ? "a Joy-Con pair (joycon-dual)"
           : s == STYLE_JOYLEFT2 ? "a left Joy-Con 2 held sideways" : s == STYLE_JOYRIGHT2 ? "a right Joy-Con 2 held sideways"
                                                                                         : "a Pro controller";
}

uint32_t style_npad() {
    if (const uint32_t s = style_seul(0)) return s;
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
uint32_t style_autres(int j = 1) {
    if (const uint32_t s = style_seul(j)) return s;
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
    const uint32_t style = joueur ? style_autres(joueur) : style_npad();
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
    st<uint64_t>(n + LIFO_JOYLEFT + 8, LIFO_N);
    st<uint64_t>(n + LIFO_JOYRIGHT + 8, LIFO_N);
    st<uint32_t>(n + 0x4188, (style & STYLES_SEUL) ? device_de(style) : dual ? DEVICE_JOYDUAL : DEVICE_FULLKEY);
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

// Joy-Con seul de la campagne en co-op : les boutons de la manette du joueur font ce qu'ils font sur une manette Pro
// (page Contrôles du jeu), selon son rôle (page « Co-op : contrôles ») :
//   pilote : stick gauche voler, L et ZL incliner à gauche / tonneau (SL), R et ZR à droite (SR), X accélérer (▲), B
//            freiner (▼), Y et croix haut looping (◀), A et croix bas demi-tour (▶ ; A valide aussi dans les menus), −
//            et clic du stick changer de vue, + pause ;
//   artilleur : A, B, R et ZR tirer (R du Joy-Con droit, L du gauche), Y, L et ZL bombe (un bouton de face), croix et
//            clics des sticks répondre à un message (clic du stick), + pause ; il vise au stick droit (hle_kbm.cpp).
// Joy-Con seul tenu à l'horizontale : le service hid de la console écrit l'état du Joy-Con dans son sens à lui (debout),
// et c'est le SDK du jeu qui le tourne d'un quart de tour (maintien horizontal, SetNpadJoyHoldType) : la flèche bas du
// Joy-Con gauche devient A… L'état voulu par le joueur (sa manette : A, B, X, Y, stick gauche…) est donc écrit tel que
// le Joy-Con le donnerait, pour qu'après ce quart de tour le jeu voie les bons boutons (le 2026-12-07 : sans cela, la
// croix bas faisait A, le haut Y, et les deux sticks pilotaient, de travers). Le Joy-Con n'a qu'un stick, le gauche de
// la manette (le droit sert à viser : hle_kbm.cpp) ; L et R de la manette font aussi SL et SR, les gâchettes du Joy-Con
// tenu à l'horizontale. Pas de croix à part sur un Joy-Con seul : celle de la manette ne fait rien.
// Boutons nn::hid::NpadButton : A 0, B 1, X 2, Y 3, stick gauche 4, droit 5, L 6, R 7, ZL 8, ZR 9, + 10, − 11, croix 12
// à 15 (gauche, haut, droite, bas), directions des sticks 16 à 23, SL et SR gauches 24 et 25, droits 26 et 27.
constexpr uint64_t J_A = 1ull << 0, J_B = 1ull << 1, J_X = 1ull << 2, J_Y = 1ull << 3, J_LS = 1ull << 4,
                   J_RS = 1ull << 5, J_L = 1ull << 6, J_R = 1ull << 7,
                   J_GAUCHE = 1ull << 12, J_HAUT = 1ull << 13, J_DROITE = 1ull << 14, J_BAS = 1ull << 15,
                   J_SL_G = 1ull << 24, J_SR_G = 1ull << 25, J_SL_D = 1ull << 26, J_SR_D = 1ull << 27;
uint64_t directions(int32_t x, int32_t y, int premier) {   // bits de direction d'un stick (seuil à mi-course)
    constexpr int32_t T = 0x7FFF / 2;
    uint64_t b = 0;
    if (x < -T) b |= 1ull << premier;
    if (y > T) b |= 1ull << (premier + 1);
    if (x > T) b |= 1ull << (premier + 2);
    if (y < -T) b |= 1ull << (premier + 3);
    return b;
}
constexpr uint64_t J_ZL = 1ull << 8, J_ZR = 1ull << 9, J_PLUS = 1ull << 10, J_MOINS = 1ull << 11;
HostPad joycon_debout(const HostPad& p, uint32_t style, bool artilleur) {
    const bool droit = style == STYLE_JOYRIGHT2;
    const uint64_t b = p.buttons;
    const uint64_t croix = J_GAUCHE | J_HAUT | J_DROITE | J_BAS;
    HostPad q;
    q.xinput = p.xinput;
    // boutons du Joy-Con (debout) : ▶ ▼ ▲ ◀ une fois le quart de tour du jeu fait (gauche : bas, gauche, droite, haut ;
    // droit : X, A, Y, B), clic de son stick, SL, SR, tir (R ou L), pause (+ ou −)
    const uint64_t droite_ = droit ? J_X : J_BAS, bas_ = droit ? J_A : J_GAUCHE, haut_ = droit ? J_Y : J_DROITE,
                   gauche_ = droit ? J_B : J_HAUT, clic = droit ? J_RS : J_LS, sl = droit ? J_SL_D : J_SL_G,
                   sr = droit ? J_SR_D : J_SR_G, tir = droit ? J_R : J_L, pause = droit ? J_PLUS : J_MOINS;
    if (artilleur) {
        if (b & (J_A | J_B | J_R | J_ZR)) q.buttons |= tir;
        if (b & (J_Y | J_L | J_ZL)) q.buttons |= gauche_;          // bombe : un bouton de face
        if (b & (croix | J_LS | J_RS)) q.buttons |= clic;          // répondre à un message
    } else {
        if (b & (J_A | J_BAS)) q.buttons |= droite_;                // demi-tour (A : valider dans les menus)
        if (b & J_B) q.buttons |= bas_;                             // freiner (retour dans les menus)
        if (b & J_X) q.buttons |= haut_;                            // accélérer
        if (b & (J_Y | J_HAUT)) q.buttons |= gauche_;               // looping
        if (b & (J_L | J_ZL)) q.buttons |= sl;                      // incliner à gauche, tonneau
        if (b & (J_R | J_ZR)) q.buttons |= sr;                      // incliner à droite, tonneau
        if (b & (J_MOINS | J_LS)) q.buttons |= clic;                // changer de vue
    }
    if (b & J_PLUS) q.buttons |= pause;
    // stick du Joy-Con : le gauche de la manette, tourné à l'envers du quart de tour du jeu (gauche : jeu (x, y) =
    // (−y, x) ; droit : (y, −x))
    if (!droit) {
        q.lx = p.ly, q.ly = -p.lx;
        q.buttons |= directions(q.lx, q.ly, 16);
    } else {
        q.rx = -p.ly, q.ry = p.lx;
        q.buttons |= directions(q.rx, q.ry, 20);
    }
    return q;
}

// état d'un joueur dans le LIFO FullKey, et dans le LIFO JoyDual pour une paire de Joy-Con ; style présenté tenu à
// jour (il suit les styles acceptés par le jeu : style_npad pour le joueur 1 en mode souris, style_autres pour les
// joueurs 2 à 4)
// Style présenté pour ce joueur, d'après les styles que le jeu accepte à cet instant : écrit (avec son type de
// périphérique) s'il a changé, et l'événement des styles signalé. Rend le style.
uint32_t restyler(uint8_t* m, int joueur) {
    uint8_t* n = npad(m, joueur);
    const uint32_t s = joueur ? style_autres(joueur) : (joycon2() || style_seul(0)) ? style_npad() : STYLE_FULLKEY;
    if (ld<uint32_t>(n) != s) {
        st<uint32_t>(n, s);
        st<uint32_t>(n + 0x4188, device_de(s));
        HLOG("hid", "player %d now shown as %s (styles accepted by the game: 0x%x)", joueur + 1, nom_style(s),
             g_styles_acceptes.load());
        kernel_signal(evenement_styles().obj.get(), true);
    }
    return s;
}

// Styles de tous les joueurs connectés mis à jour tout de suite : quand le jeu change les styles qu'il accepte, et avant
// de répondre à l'applet « manettes ». Le jeu relit les manettes dans le même instant (le 2026-12-07, en quittant la
// campagne en co-op : 0x41d, l'applet aussitôt, et les joueurs encore en Joy-Con seuls, 9 ms avant le tour suivant de
// input_thread : le jeu les gardait en Joy-Con, invites des boutons comprises).
void appliquer_styles() {
    uint8_t* m = kernel_shmem_ptr(hid_shmem().get());
    if (!m) return;
    restyler(m, 0);
    for (int j = 1; j < HOST_MAX_PLAYERS; j++) {
        HostPad pj;
        if (host_player_input(j, &pj)) restyler(m, j);
    }
}

void push_npad(uint8_t* m, uint64_t sample, const HostPad& p, int joueur = 0) {
    uint8_t* n = npad(m, joueur);
    const uint32_t s = restyler(m, joueur);
    if (s != STYLE_FULLKEY) {
        if (s == STYLE_JOYDUAL || s == STYLE_JOYDUAL2) lifo_push(n + LIFO_JOYDUAL, sample, p, ATTR_JOYDUAL);
        // Joy-Con seul : l'état tel que le Joy-Con le donne (joycon_debout), dans son LIFO (les deux, au cas où le jeu
        // lirait l'autre ; chacun avec ses attributs) et dans le LIFO FullKey ci-dessous
        if (s & STYLES_SEUL) {
            const HostPad q = joycon_debout(p, s, coop_artilleur(joueur));
            lifo_push(n + LIFO_JOYLEFT, sample, q, ATTR_JOYLEFT);
            lifo_push(n + LIFO_JOYRIGHT, sample, q, ATTR_JOYRIGHT);
            lifo_push(n + LIFO_FULLKEY, sample, q, ATTR_CONNECTE);
            return;
        }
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
        if (style_seul(0)) coop_roles();   // campagne en co-op : qui tient la souris (hle_kbm.cpp)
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
                HLOG("hid", "player %d %s%s", j + 1, on ? "connected as " : "disconnected", on ? nom_style(style_autres(j)) : "");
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
            if (g_styles_acceptes.exchange(s) != s) {   // (co-op : le style des joueurs en dépend)
                if (nlog++ < 40) HLOG("hid", "SetSupportedNpadStyleSet: styles 0x%x accepted by the game", s);
                appliquer_styles();   // tout de suite : le jeu relit souvent les manettes dans la foulée
            }
        }
        if (r.cmd == 101 && (joycon2() || (g_styles_acceptes.load() & STYLES_SEUL))) {   // GetSupportedNpadStyleSet(aruid)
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
    // joueurs numérotés à la suite, comme le fait l'applet de la console (joueurs 1 et 4 → 1 et 2 : sans cela, le jeu
    // qui demande 2 joueurs n'en comptait qu'un et rouvrait l'applet sans fin) ; le fil des entrées connecte les Npad
    // déplacés au tour suivant : on l'attend
    if (host_players_compact()) std::this_thread::sleep_for(std::chrono::milliseconds(40));
    appliquer_styles();   // (styles changés juste avant : le jeu relit les manettes à la sortie de l'applet)
    int n = host_players_connected();
    if (max > 0) n = std::min(n, max);
    HLOG("hid", "controller applet (nn::hid::ShowControllerSupport), %d to %d players: %d%s", min, max, n,
         n < min ? " (fewer than asked: a controller joins on its first press)" : "");
    if (arg) {   // le reste de la demande (styles autorisés, mode un joueur…), une fois par demande différente
        static std::mutex lk;
        static std::set<std::string> vues;
        char b[3 * 24 + 1] = {};
        for (int i = 0; i < 24; i++) snprintf(b + 3 * i, 4, "%02x ", (uint8_t)arg[i]);
        std::lock_guard<std::mutex> g(lk);
        if (vues.insert(b).second)
            HLOG("hid", "controller applet request: %s(styles accepted now 0x%x, player 2 shown as 0x%x)", b,
                 g_styles_acceptes.load(), style_autres());
    }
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

uint32_t hid_npad_style(int player) {   // (gfx.h) style écrit dans la mémoire partagée de hid pour ce joueur
    if (player < 0 || player >= HOST_MAX_PLAYERS) return 0;
    uint8_t* m = kernel_shmem_ptr(hid_shmem().get());
    return m ? ld<uint32_t>(npad(m, player)) : 0;
}

void hle_hid_init() {
    if (override_export("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE",
                        send_vibration_value))
        HLOG("hle", "rumble: nn::hid::SendVibrationValue → host controller");
    if (override_export("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE",
                        show_controller_support))
        HLOG("hle", "controller applet: nn::hid::ShowControllerSupport → players joined on the host (local co-op)");
}

}  // namespace hos
