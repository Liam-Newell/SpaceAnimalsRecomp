// Essai du co-op local (runtime/os/input.cpp et svc_hid.cpp), sans le jeu : input.cpp et svc_hid.cpp sont inclus tels
// quels, SDL est remplacé par de fausses manettes (fonctions de sdl:: remplacées), le noyau et le journal par des
// bouchons. Compilé et lancé par essai_coop.py ; imprime « tout passe » si tout est bon.
//
// Scénarios : une manette rejoint comme joueur 1 à son premier appui (qui passe tout de suite) ; une deuxième comme
// joueur 2 (son appui ne passe qu'une fois relâché) ; la même manette vue deux fois (Steam Input) ne rejoint pas ;
// vibrations envoyées à la manette du joueur visé ; DisconnectNpad (host_player_leave) puis retour au prochain appui ;
// manette débranchée ; local_players = 1 (toutes les manettes au joueur 1) ; Npad No2 dans la mémoire partagée de hid
// (style, LIFO FullKey, numéros d'échantillon consécutifs, déconnexion) ; applet « manettes » (ShowControllerSupport) ;
// manettes des joueurs écrites dans recomp.ini (partagé avec le launcher), gardées débranchées puis reprises sans
// appui ; boutons propres à chaque joueur (p2_pad_…) ; campagne en co-op : Joy-Con 2 seuls quand le jeu n'accepte qu'eux,
// visée de l'artilleur au stick droit par le capteur souris de son Joy-Con, couché sur la tranche.
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#include <fstream>
#include <sstream>

#include "os/input.cpp"
#include "os/settings_ecrire.cpp"
#include "os/svc_hid.cpp"
// capteurs souris et de mouvement des Joy-Con 2 (visée de l'artilleur) ; ses boutons de souris : le bouchon plus bas
#define kbm_mouse_buttons kbm_mouse_buttons_hle
#include "os/hle_kbm.cpp"
#undef kbm_mouse_buttons

// ---------------------------------------------------------------- bouchons de l'hôte
#ifndef _WIN32
// Linux : clavier tenu par SDL (lu seulement avec le focus, jamais ici)
extern "C" const bool* SDL_GetKeyboardState(int* n) {
    if (n) *n = 0;
    return nullptr;
}
#endif
namespace hos {
int g_verbose = 0;
void logf(const char* tag, const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    printf("  [%s] ", tag);
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
Settings g_reglages;
const Settings& settings() { return g_reglages; }
// fenêtre sans le focus (manettes lues avec RECOMP_BACKGROUND_INPUT), sauf pour l'essai du clavier et de la souris
bool g_focus = false;
uint32_t g_souris = 0;
bool gfx_window_focused() { return g_focus; }
uint32_t kbm_mouse_buttons() { return g_souris; }
namespace menu {
void manette(uint32_t, int32_t, int32_t) {}
void manettes_joueurs(const uint32_t*) {}
bool masquer(bool) { return false; }
bool ouvert() { return false; }
struct Vue {
    Annonce quoi;
    int joueur;
    std::string manette;
};
std::vector<Vue> g_annonces;   // annonces à l'écran demandées par input.cpp
void annonce(Annonce quoi, int joueur, const std::string& manette) { g_annonces.push_back({quoi, joueur, manette}); }
bool annonce_vue(Annonce quoi, int joueur, const char* manette) {
    for (const Vue& v : g_annonces)
        if (v.quoi == quoi && v.joueur == joueur && v.manette == manette) return true;
    return false;
}
}  // namespace menu
// noyau : une mémoire partagée en mémoire ordinaire, des événements comptés
struct Faux : KObject {
    std::vector<uint8_t> octets;
    int signaux = 0;
    const char* kind() const override { return "faux"; }
};
Faux* faux(KObject* o) { return static_cast<Faux*>(o); }
uint32_t kernel_create_shared_memory(uint64_t size, std::shared_ptr<KObject>* out) {
    auto f = std::make_shared<Faux>();
    f->octets.assign(size, 0);
    *out = f;
    return 1;
}
uint8_t* kernel_shmem_ptr(KObject* o) { return o ? faux(o)->octets.data() : nullptr; }
uint32_t kernel_create_event(std::shared_ptr<KObject>* out, bool, const char*) {
    *out = std::make_shared<Faux>();
    return 2;
}
void kernel_signal(KObject* ev, bool on) {
    if (on) faux(ev)->signaux++;
}
uint32_t kernel_new_handle(std::shared_ptr<KObject>) { return 3; }
void register_service(const std::string&, ServiceFactory) {}
void Service::stub(Request&) {}
bool override_export(const char*, RecompFn) { return false; }
}  // namespace hos

// ---------------------------------------------------------------- fausses manettes SDL
namespace {
using namespace hos;

struct Fausse {
    sdl::JoystickID id;
    bool branchee = true, boutons[32] = {};
    int16_t axes[6] = {};
    uint16_t vib_bas = 0, vib_haut = 0;
    int voyant = -1;
};
Fausse g_fausses[3] = {{11}, {22}, {33}};
Fausse* fausse(sdl::Gamepad* g) { return reinterpret_cast<Fausse*>(g); }

void installer_sdl() {
    sdl::PumpEvents = [] {};
    sdl::UpdateGamepads = [] {};
    sdl::GetError = [] { return ""; };
    sdl::GetGamepads = [](int* n) {
        auto* ids = (sdl::JoystickID*)malloc(sizeof(sdl::JoystickID) * 3);
        *n = 0;
        for (auto& f : g_fausses)
            if (f.branchee) ids[(*n)++] = f.id;
        return ids;
    };
    sdl::Free = free;
    sdl::OpenGamepad = [](sdl::JoystickID id) -> sdl::Gamepad* {
        for (auto& f : g_fausses)
            if (f.id == id) return reinterpret_cast<sdl::Gamepad*>(&f);
        return nullptr;
    };
    sdl::CloseGamepad = [](sdl::Gamepad*) {};
    sdl::GamepadConnected = [](sdl::Gamepad* g) { return fausse(g)->branchee; };
    sdl::GetGamepadButton = [](sdl::Gamepad* g, int b) { return b >= 0 && b < 32 && fausse(g)->boutons[b]; };
    sdl::GetGamepadAxis = [](sdl::Gamepad* g, int a) -> int16_t { return a >= 0 && a < 6 ? fausse(g)->axes[a] : 0; };
    sdl::RumbleGamepad = [](sdl::Gamepad* g, uint16_t b, uint16_t h, uint32_t) {
        fausse(g)->vib_bas = b, fausse(g)->vib_haut = h;
        return true;
    };
    sdl::GetGamepadName = [](sdl::Gamepad* g) {
        static char noms[3][16];
        const int i = (int)(fausse(g) - g_fausses);
        snprintf(noms[i], sizeof noms[i], "manette %c", 'A' + i);
        return (const char*)noms[i];
    };
    sdl::GetGamepadType = [](sdl::Gamepad*) { return 3; };
    sdl::SetGamepadPlayerIndex = [](sdl::Gamepad* g, int j) {
        fausse(g)->voyant = j;
        return true;
    };
    g_sdl = true;
    std::call_once(g_once, [] {});   // pas d'init() : ni SDL3.dll ni XInput
    suivre_pads();
}

int g_echecs = 0;
void verifier(bool ok, const char* quoi) {
    printf("%s %s\n", ok ? "ok    " : "ÉCHEC ", quoi);
    if (!ok) g_echecs++;
}

// une lecture des entrées, après l'attente de la détection des doubles (MIROIR_MS)
HostPad lire() {
    std::this_thread::sleep_for(std::chrono::milliseconds(MIROIR_MS + 20));
    host_poll_input();
    std::this_thread::sleep_for(std::chrono::milliseconds(MIROIR_MS + 20));
    return host_poll_input();
}
HostPad joueur(int j) {
    HostPad p;
    if (!host_player_input(j, &p)) p.xinput = false;
    return p;
}
bool present(int j) {
    HostPad p;
    return host_player_input(j, &p);
}
// SDL : SOUTH 0, EAST 1, WEST 2, NORTH 3 ; disposition par défaut : EAST = A, SOUTH = B, NORTH = X, WEST = Y
constexpr int SUD = 0, EST = 1, OUEST = 2, NORD = 3;

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    _putenv("RECOMP_BACKGROUND_INPUT=1");
#else
    setenv("RECOMP_BACKGROUND_INPUT", "1", 1);
#endif
    g_reglages.local_players = 4;
    {   // recomp.ini d'essai, où input.cpp écrit les manettes des joueurs
        const char* tmp = getenv("TEMP");
        g_reglages.file = std::string(tmp ? tmp : "/tmp") + "/essai_coop_recomp.ini";
        FILE* f = fopen(g_reglages.file.c_str(), "wb");
        if (f) fputs("[display]\nrefresh_rate = 60\n", f), fclose(f);
    }
    installer_sdl();
    Fausse &A = g_fausses[0], &B = g_fausses[1], &C = g_fausses[2];

    HostPad p1 = lire();
    verifier(p1.buttons == 0 && !present(1) && host_players_connected() == 1, "sans appui : personne n'a rejoint");

    A.boutons[EST] = true;
    p1 = host_poll_input();   // sans attendre la détection des doubles
    verifier((p1.buttons & BTN_A) != 0, "joueur 1 sans manette : le premier appui de A passe tout de suite");
    p1 = lire();
    verifier((p1.buttons & BTN_A) && !present(1) && A.voyant == 0, "A rejoint comme joueur 1, son appui passe");
    A.boutons[EST] = false;

    B.boutons[SUD] = true;
    p1 = lire();
    verifier(present(1) && joueur(1).buttons == 0 && !(p1.buttons & BTN_B) && B.voyant == 1,
             "B rejoint comme joueur 2, son appui retenu, rien au joueur 1");
    verifier(host_players_connected() == 2, "applet « manettes » : 2 joueurs");
    B.boutons[SUD] = false;
    lire();
    B.boutons[NORD] = true;
    p1 = lire();
    verifier((joueur(1).buttons & BTN_X) && !(p1.buttons & BTN_X), "B relâché puis X : X au joueur 2 seulement");
    B.boutons[NORD] = false;

    // C appuie en même temps que A, la même chose : la même manette vue deux fois
    A.boutons[OUEST] = C.boutons[OUEST] = true;
    p1 = lire();
    verifier(!present(2) && (p1.buttons & BTN_Y) && C.voyant == -1, "C, copie de A (Steam Input), ne rejoint pas");
    A.boutons[OUEST] = C.boutons[OUEST] = false;
    lire();
    C.boutons[SUD] = true;
    lire();
    verifier(present(2), "C appuie seul : rejoint comme joueur 3");
    C.boutons[SUD] = false;
    lire();

    host_set_vibration(1, 0, 0.8f, 160.0f, 0.0f, 320.0f);
    lire();
    verifier(B.vib_bas > 0 && A.vib_bas == 0 && C.vib_bas == 0, "vibration du joueur 2 : manette B seulement");
    host_set_vibration(1, 0, 0.0f, 160.0f, 0.0f, 320.0f);
    lire();

    B.boutons[NORD] = true;
    lire();
    host_player_leave(1);
    lire();
    verifier(!present(1) && host_players_connected() == 1, "DisconnectNpad : B quitte le joueur 2");
    B.boutons[NORD] = false;
    lire();
    verifier(!present(1), "B relâché : ne rejoint pas sans nouvel appui");
    B.boutons[SUD] = true;
    lire();
    verifier(present(1), "nouvel appui de B : rejoint comme joueur 2 (le plus petit libre)");
    B.boutons[SUD] = false;
    lire();

    A.branchee = false;
    suivre_pads();
    p1 = lire();
    // (le joueur 1 compte toujours pour l'applet : le clavier le pilote sans manette)
    verifier(present(1) && present(2) && host_players_connected() == 3 && p1.buttons == 0,
             "A débranchée : joueur 1 libre, 2 et 3 gardés");
    B.boutons[NORD] = true;   // joueur 1 sans manette : B (joueur 2) ne le pilote pas
    p1 = lire();
    verifier(!(p1.buttons & BTN_X) && (joueur(1).buttons & BTN_X), "joueur 1 libre : le joueur 2 garde sa manette");
    B.boutons[NORD] = false;
    lire();
    A.branchee = true;
    suivre_pads();
    A.boutons[EST] = true;
    p1 = host_poll_input();
    verifier((p1.buttons & BTN_A) != 0, "A rebranchée : son premier appui pilote le joueur 1 tout de suite");
    p1 = lire();
    verifier((p1.buttons & BTN_A) && host_players_connected() == 3, "A rebranchée : rejoint comme joueur 1");
    A.boutons[EST] = false;
    lire();

    // joueur 1 : clavier, souris (mode souris) et sa manette en même temps, comme avant ; rien au joueur 2
    g_focus = true;
    g_souris = 1u << Settings::M_GAUCHE;   // clic gauche : R par défaut
    A.boutons[EST] = true;
    p1 = lire();
    verifier((p1.buttons & BTN_A) && (p1.buttons & BTN_R) && !(joueur(1).buttons & BTN_R),
             "joueur 1 : souris et manette ensemble (host_poll_input), rien au joueur 2");
    g_focus = false, g_souris = 0;
    A.boutons[EST] = false;
    lire();

    // le jeu échange les joueurs 1 et 2 (SwapNpadAssignment) : chacun prend la manette de l'autre
    host_player_swap(0, 1);
    A.boutons[OUEST] = true;
    p1 = lire();
    verifier((joueur(1).buttons & BTN_Y) && !(p1.buttons & BTN_Y), "échange 1-2 : A pilote maintenant le joueur 2");
    A.boutons[OUEST] = false;
    B.boutons[NORD] = true;
    p1 = lire();
    verifier((p1.buttons & BTN_X) && !(joueur(1).buttons & BTN_X), "échange 1-2 : B pilote maintenant le joueur 1");
    B.boutons[NORD] = false;
    host_player_swap(0, 1);
    lire();

    // ---- svc_hid.cpp : Npad No2 dans la mémoire partagée
    uint8_t* m = kernel_shmem_ptr(hid_shmem().get());
    uint8_t* n2 = npad(m, 1);
    g_styles_acceptes = STYLE_FULLKEY | STYLE_JOYDUAL;
    write_static(m, 1);
    HostPad etat;
    etat.buttons = BTN_X;
    push_npad(m, 1, etat, 1);
    push_npad(m, 2, etat, 1);
    const uint8_t* L = n2 + LIFO_FULLKEY;
    const uint64_t queue = ld<uint64_t>(L + 0x10);
    const uint8_t* e = L + 0x20 + queue * LIFO_ENTRY + 8;
    uint64_t echantillon, boutons;
    uint32_t attr;
    memcpy(&echantillon, e, 8), memcpy(&boutons, e + 8, 8), memcpy(&attr, e + 0x20, 4);
    verifier(ld<uint32_t>(n2) == STYLE_FULLKEY && ld<uint32_t>(n2 + 0x4188) == DEVICE_FULLKEY,
             "Npad No2 : manette Pro (le jeu accepte FullKey)");
    verifier(echantillon == 2 && boutons == BTN_X && attr == ATTR_CONNECTE && ld<uint64_t>(L + 0x18) == 2,
             "Npad No2 : LIFO FullKey, échantillons consécutifs, connecté");
    const int avant = faux(evenement_styles().obj.get())->signaux;
    g_styles_acceptes = STYLE_JOYDUAL;   // un mode du jeu qui ne prend que des paires de Joy-Con
    push_npad(m, 3, etat, 1);
    verifier(ld<uint32_t>(n2) == STYLE_JOYDUAL && ld<uint32_t>(n2 + 0x4188) == DEVICE_JOYDUAL &&
                 ld<uint64_t>(n2 + LIFO_JOYDUAL + 0x18) == 1 && faux(evenement_styles().obj.get())->signaux == avant + 1,
             "Npad No2 : paire de Joy-Con quand le jeu ne prend que ce style, événement signalé");
    disconnect_npad(m, 4, 1);
    const uint64_t q2 = ld<uint64_t>(L + 0x10);
    memcpy(&attr, L + 0x20 + q2 * LIFO_ENTRY + 8 + 0x20, 4);
    verifier(ld<uint32_t>(n2) == 0 && attr == 0, "Npad No2 déconnecté : aucun style, dernier état sans attribut");

    // applet « manettes » : 3 joueurs connectés, au plus 2 demandés
    uint8_t info[8] = {};
    const int8_t arg[2] = {1, 2};
    CPUState ctx{};
    ctx.x[0] = (uint64_t)(uintptr_t)info, ctx.x[1] = (uint64_t)(uintptr_t)arg;
    show_controller_support(&ctx);
    uint32_t choisi;
    memcpy(&choisi, info + 4, 4);
    verifier(info[0] == 2 && choisi == 0 && ctx.x[0] == 0, "ShowControllerSupport : 2 joueurs (au plus 2), No1, succès");

    // ---- menu en jeu (page Joueurs), annonces, voyants
    verifier(menu::annonce_vue(menu::AN_REJOINT, 1, "manette B") && menu::annonce_vue(menu::AN_PARTI, 1, "manette B"),
             "annonces : B rejoint comme joueur 2, puis le quitte (DisconnectNpad)");
    std::vector<std::string> j = menu::hote::joueurs();
    verifier(j.size() == 4 && j[0] == "manette A" && j[1] == "manette B" && j[2] == "manette C" && j[3].empty(),
             "page Joueurs : la manette de chaque joueur");
    menu::hote::joueurs_echanger(0, 1);
    lire();
    verifier(A.voyant == 1 && B.voyant == 0, "page Joueurs : échange 1-2, les voyants suivent");
    menu::hote::joueurs_echanger(0, 1);
    lire();
    g_reglages.local_players = 2;   // baissé depuis le menu : le joueur 3 rend sa manette
    lire();
    verifier(!present(2) && C.voyant == -1 && menu::annonce_vue(menu::AN_PARTI, 2, "manette C"),
             "local_players baissé à 2 : C quitte le joueur 3, voyant éteint");
    g_reglages.local_players = 4;
    lire();

    // ---- joueurs choisis dans le launcher (RECOMP_PLAYERS) : pris sans appui ; les autres rejoignent après eux
    for (int k = 0; k < HOST_MAX_PLAYERS; k++) menu::hote::joueur_liberer(k);
    lire();
    j = menu::hote::joueurs();
    verifier(j[0].empty() && j[1].empty() && !present(1), "Tout rendre : plus aucun joueur n'a de manette");
#ifdef _WIN32
    _putenv("RECOMP_PLAYERS=manette C#0|manette A#0");
#else
    setenv("RECOMP_PLAYERS", "manette C#0|manette A#0", 1);
#endif
    g_garde_fin = 0;   // (relu comme au démarrage du jeu)
    lire();
    j = menu::hote::joueurs();
    verifier(j[0] == "manette C" && j[1] == "manette A" && j[2].empty() && C.voyant == 0 && A.voyant == 1,
             "launcher : C joueur 1, A joueur 2, sans appui");
    B.boutons[SUD] = true;
    lire();
    verifier(menu::hote::joueurs()[2] == "manette B", "B appuie : rejoint comme joueur 3, après ceux du launcher");
    B.boutons[SUD] = false;
    lire();
    {   // le fichier de réglages partagé avec le launcher : la manette de chaque joueur
        std::ifstream f(g_reglages.file);
        std::stringstream t;
        t << f.rdbuf();
        const std::string c = t.str();
        verifier(c.find("[players]") != std::string::npos && c.find("player1_controller = manette C#0") != std::string::npos &&
                     c.find("player2_controller = manette A#0") != std::string::npos &&
                     c.find("player3_controller = manette B#0") != std::string::npos &&
                     c.find("refresh_rate = 60") != std::string::npos,
                 "recomp.ini : player1_controller … player3_controller écrits, le reste du fichier gardé");
    }

    // ---- manette gardée : débranchée, son joueur l'attend ; rebranchée, elle le reprend sans appui
    B.branchee = false;
    suivre_pads();
    lire();
    verifier(!present(2) && menu::hote::joueurs_gardes()[2] && !menu::hote::joueurs_gardes()[1],
             "B débranchée : le joueur 3 est libre mais garde sa manette");
    B.branchee = true;
    suivre_pads();
    lire();
    verifier(present(2) && menu::hote::joueurs()[2] == "manette B" && B.voyant == 2,
             "B rebranchée : reprend le joueur 3 sans appui");

    // ---- boutons propres à chaque joueur : le joueur 2 (A) a A et B échangés (p2_pad_a = south, p2_pad_b = east)
    g_reglages.pad_joueurs[0][Settings::K_A] = Settings::P_SUD;
    g_reglages.pad_joueurs[0][Settings::K_B] = Settings::P_EST;
    A.boutons[SUD] = C.boutons[SUD] = true;
    p1 = lire();
    verifier((joueur(1).buttons & BTN_A) && !(joueur(1).buttons & BTN_B) && (p1.buttons & BTN_B) && !(p1.buttons & BTN_A),
             "boutons par joueur : le bas fait A au joueur 2, B au joueur 1");
    A.boutons[SUD] = C.boutons[SUD] = false;
    lire();
    g_reglages.pad_joueurs[0][Settings::K_A] = Settings::P_EST;
    g_reglages.pad_joueurs[0][Settings::K_B] = Settings::P_SUD;

    // ---- campagne en co-op : le jeu n'accepte qu'un Joy-Con 2 seul par joueur (SetSupportedNpadStyleSet 0x6000)
    {
        uint8_t* mm = kernel_shmem_ptr(hid_shmem().get());
        g_styles_acceptes = STYLE_JOYLEFT2 | STYLE_JOYRIGHT2;
        HostPad vide;
        push_npad(mm, 10, vide, 0);
        push_npad(mm, 10, vide, 1);
        verifier(ld<uint32_t>(npad(mm, 0)) == STYLE_JOYLEFT2 && ld<uint32_t>(npad(mm, 1)) == STYLE_JOYRIGHT2 &&
                     ld<uint32_t>(npad(mm, 0) + 0x4188) == DEVICE_JOYLEFT &&
                     ld<uint32_t>(npad(mm, 1) + 0x4188) == DEVICE_JOYRIGHT &&
                     ld<uint64_t>(npad(mm, 1) + LIFO_JOYRIGHT + 0x18) >= 1,
                 "campagne en co-op (0x6000) : joueur 1 en Joy-Con 2 gauche, joueur 2 en Joy-Con 2 droit, LIFO JoyRight");
        {   // pilote : A et stick gauche à droite sur sa manette → flèche bas et stick du Joy-Con gauche vers le bas
            // (le SDK du jeu le tourne d'un quart de tour : A et droite), stick droit ignoré
            HostPad pil;
            pil.buttons = BTN_A;
            pil.lx = 32767, pil.rx = 32767;
            push_npad(mm, 12, pil, 0);
            const uint8_t* L = npad(mm, 0) + LIFO_JOYLEFT;
            const uint8_t* ent = L + 0x20 + ld<uint64_t>(L + 0x10) * LIFO_ENTRY + 8;
            uint64_t bt;
            int32_t sx, sy, rx2;
            memcpy(&bt, ent + 8, 8), memcpy(&sx, ent + 0x10, 4), memcpy(&sy, ent + 0x14, 4), memcpy(&rx2, ent + 0x18, 4);
            verifier((bt & (1ull << 15)) && !(bt & 1) && sx == 0 && sy == -32767 && rx2 == 0,
                     "pilote (Joy-Con 2 gauche à l'horizontale) : A → flèche bas, stick à droite → stick du Joy-Con vers "
                     "le bas, pas de stick droit");
        }
        uint8_t info2[8] = {};
        const int8_t arg2[4] = {2, 2, 0, 1};
        CPUState c2{};
        c2.x[0] = (uint64_t)(uintptr_t)info2, c2.x[1] = (uint64_t)(uintptr_t)arg2;
        show_controller_support(&c2);
        verifier(info2[0] == 2, "campagne en co-op : l'applet « manettes » compte 2 joueurs (plus de boucle)");
        // l'artilleur (joueur 2, manette A) pousse son stick droit à droite et vers le haut
        A.axes[sdl::RIGHTX] = 32767, A.axes[sdl::RIGHTY] = -32767;
        lire();
        auto jcms = [](int j, int cote, JcmsState* out) {
            uint32_t h = (uint32_t)j | (uint32_t)cote << 8;
            CPUState c{};
            c.x[0] = (uint64_t)(uintptr_t)out, c.x[1] = 16, c.x[2] = (uint64_t)(uintptr_t)&h;
            hid_jcms_states(&c);
            return (int)c.x[0];
        };
        JcmsState e[16];
        jcms(1, 1, e);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const int n2 = jcms(1, 1, e);
        verifier(n2 >= 2 && e[0].dx > 0 && e[0].dy < 0 && (e[0].attributes & 3) == 3,
                 "artilleur : le stick droit du joueur 2 déplace le capteur souris de son Joy-Con 2 droit, posé");
        verifier(jcms(1, 0, e) == 0, "artilleur : pas de capteur sur le Joy-Con que le jeu ne voit pas (gauche)");
        jcms(0, 0, e);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const int n1 = jcms(0, 0, e);
        verifier(n1 >= 1 && e[0].dx == 0 && e[0].dy == 0 && !(e[0].attributes & 2),
                 "pilote : le Joy-Con 2 gauche du joueur 1 a un capteur, levé et immobile (stick droit au repos)");
        SixAxisState sa{};
        const uint8_t poignee[4] = {0, 1, 1, 0};
        CPUState c3{};
        c3.x[0] = (uint64_t)(uintptr_t)&sa, c3.x[1] = (uint64_t)(uintptr_t)poignee;
        hid_six_axis_state(&c3);
        verifier((sa.attributes & 1) && sa.acc[0] < -0.5f,
                 "artilleur : le capteur de mouvement dit son Joy-Con droit couché sur la tranche (mode souris du jeu)");
        A.axes[sdl::RIGHTX] = A.axes[sdl::RIGHTY] = 0;
        lire();
        {   // artilleur : B tire (R du Joy-Con droit), comme RB et RT
            HostPad art;
            art.buttons = BTN_B;
            push_npad(mm, 13, art, 1);
            const uint8_t* L = npad(mm, 1) + LIFO_JOYRIGHT;
            const uint8_t* ent = L + 0x20 + ld<uint64_t>(L + 0x10) * LIFO_ENTRY + 8;
            uint64_t bt;
            memcpy(&bt, ent + 8, 8);
            verifier((bt & (1ull << 7)) && !(bt & 0xF), "artilleur : B tire (R de son Joy-Con droit), pas de bombe");
        }
        {   // échange des rôles : le pilote (joueur 1, manette C) tient son stick droit penché 0,4 s
            C.axes[sdl::RIGHTX] = 32767;
            lire();
            coop_roles();
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            lire();
            coop_roles();
            verifier(coop_artilleur(0) && !coop_artilleur(1),
                     "échange des rôles : le joueur 1 tient son stick droit, il devient artilleur, le joueur 2 pilote");
            C.axes[sdl::RIGHTX] = 0;
            A.axes[sdl::RIGHTX] = 32767;   // et le joueur 2 reprend la souris
            lire();
            coop_roles();
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            lire();
            coop_roles();
            A.axes[sdl::RIGHTX] = 0;
            lire();
            verifier(coop_artilleur(1), "échange des rôles : le joueur 2 reprend la souris de la même façon");
        }
        // sortie de la campagne en co-op : le jeu accepte de nouveau la manette Pro (0x41d) et relit aussitôt les
        // manettes (applet) ; les styles doivent avoir changé sans attendre le tour suivant des entrées
        g_styles_acceptes = 0x41d;
        appliquer_styles();
        verifier(ld<uint32_t>(npad(mm, 0)) == STYLE_FULLKEY && ld<uint32_t>(npad(mm, 1)) == STYLE_FULLKEY &&
                     ld<uint32_t>(npad(mm, 1) + 0x4188) == DEVICE_FULLKEY,
                 "hors de la campagne en co-op : les joueurs 1 et 2 redeviennent des manettes Pro, tout de suite");
    }

    {   // applet « manettes » : joueurs numérotés à la suite (un trou au joueur 2 : le jeu n'en comptait qu'un)
        host_player_swap(1, 3);   // A passe au joueur 4 : le joueur 2 est libre
        lire();
        uint8_t info3[8] = {};
        const int8_t arg3[4] = {3, 3, 0, 1};
        CPUState c4{};
        c4.x[0] = (uint64_t)(uintptr_t)info3, c4.x[1] = (uint64_t)(uintptr_t)arg3;
        show_controller_support(&c4);
        lire();
        const std::vector<std::string> jj = menu::hote::joueurs();
        verifier(info3[0] == 3 && jj[1] == "manette B" && jj[2] == "manette A" && jj[3].empty(),
                 "applet « manettes » : les joueurs 1, 3 et 4 deviennent 1, 2 et 3, et sont comptés tous les trois");
    }

    // local_players = 1 : toutes les manettes au joueur 1, comme avant
    g_reglages.local_players = 1;
    B.boutons[NORD] = true;
    p1 = lire();
    verifier((p1.buttons & BTN_X) && !present(1) && host_players_connected() == 1,
             "local_players = 1 : B pilote le joueur 1, personne d'autre");
    B.boutons[NORD] = false;

    printf(g_echecs ? "%d échec(s)\n" : "tout passe\n", g_echecs);
    return g_echecs ? 1 : 0;
}
