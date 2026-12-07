// Launcher du portage natif : état partagé entre la fenêtre (lanceur.cpp), le dessin (dessin.cpp), la vidéo
// de fond (video.cpp) et les textes (textes.cpp).
#pragma once
#ifdef _WIN32
#ifndef UNICODE
#define UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// API de Windows 10 (DPI par écran…) : MSYS2 les expose par défaut, WinLibs (outils/ du paquet) vise Windows 7
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define JEU_EXE L"\\recomp_main.exe"          // exécutable du jeu, dans recomp\build\full
#define MOTIF_EXTRAITS L"\\extrait_*.mp4"     // extraits du fond (video.cpp)
#else
// Linux : même launcher, l'API Win32 dont il se sert est réalisée sur POSIX et SDL3 (win32_linux.cpp), Direct2D sur
// cairo (d2d_cairo.h). Les extraits du fond sont en MPEG-1 (lus par pl_mpeg, convertis à la construction du paquet).
#include "win32_linux.h"
#define JEU_EXE L"/recomp_main"
#define MOTIF_EXTRAITS L"/extrait_*.mpg"
#endif

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace lz {

// Chemins : le code commun les écrit avec « / » (ch(L"/build/full")) ; ch() rend le séparateur de la plateforme,
// « \ » sous Windows. Aucun chemin Windows sous Linux, aucun chemin Linux sous Windows (journaux, commandes, textes).
#ifdef _WIN32
#define SEP L"\\"
#define SEP_C L'\\'
#define SEPARATEURS L"\\/"
#else
#define SEP L"/"
#define SEP_C L'/'
#define SEPARATEURS L"/"
#endif
inline std::wstring ch(std::wstring s) {
#ifdef _WIN32
    for (wchar_t& c : s)
        if (c == L'/') c = L'\\';
#endif
    return s;
}

constexpr float LARGEUR = 1000.f, HAUTEUR = 600.f;   // taille logique de la fenêtre (DIP)
// Agrandissement de la fenêtre (demande de l'utilisateur, 2026-11-11) : 1200 × 720 sur un écran à 100 %. Le dessin et
// les clics restent dans le repère logique de 1000 × 600 : c'est l'échelle d'affichage (g.dpi) qui est multipliée
// (lanceur.cpp, dpi_fenetre). Réduit de lui-même sur un écran trop petit.
constexpr float ECHELLE = 1.2f;
constexpr const wchar_t* VERSION = L"1.2.0";            // si recomp/VERSION est absent
constexpr const wchar_t* NOM = L"StarFox Remake [recompiled]";
constexpr const wchar_t* DEPOT = L"SerenityG4K/SpaceAnimalsRecomp";   // releases GitHub (mises à jour)

enum class Page { Aucune, Reglages, Controles, Construction, Graphismes };
enum class Langue { Fr, En };

// zones cliquables, déclarées par le dessin à chaque image
// Touches du clavier : une par action de la manette (page Contrôles). Même ordre que Settings::keys du jeu
// (runtime/os/settings.h) et que TOUCHES_CLES (lanceur.cpp).
// Puis SL et SR de chaque Joy-Con. Une touche peut demander Ctrl, Maj, Alt (MODIF_*, bits 16 à 18 ; « shift+0x11 » dans
// recomp.ini) : W et Maj+W font alors deux actions.
constexpr int NB_TOUCHES = 28;
enum Touche { K_A, K_B, K_X, K_Y, K_L, K_R, K_ZL, K_ZR, K_PLUS, K_MINUS, K_LSTICK, K_RSTICK, K_UP, K_DOWN, K_LEFT, K_RIGHT,
              K_LS_UP, K_LS_DOWN, K_LS_LEFT, K_LS_RIGHT, K_RS_UP, K_RS_DOWN, K_RS_LEFT, K_RS_RIGHT, K_LSL, K_LSR, K_RSL,
              K_RSR };
constexpr unsigned MODIF_CTRL = 1u << 16, MODIF_SHIFT = 1u << 17, MODIF_ALT = 1u << 18, MODIF_MASK = MODIF_CTRL | MODIF_SHIFT | MODIF_ALT;
// Manette (page Contrôles, onglet Manette) : les 16 boutons de la Switch (ordre K_A … K_RIGHT), chacun donné à une entrée
// de la manette, repérée par sa position comme SDL le fait (P_SUD : bouton du bas, A d'une manette Xbox, ✕ d'une
// PlayStation, B d'une Nintendo). Mêmes valeurs que Settings::P_* du jeu (runtime/os/settings.h) ; noms dans recomp.ini :
// ENTREES_PAD (lanceur.cpp), mêmes que PAD_ENTREES (runtime/os/settings.cpp).
constexpr int NB_PAD = 16;
enum EntreePad { P_AUCUNE, P_SUD, P_EST, P_OUEST, P_NORD, P_BACK, P_GUIDE, P_START, P_STICK_G, P_STICK_D, P_EPAULE_G,
                 P_EPAULE_D, P_HAUT, P_BAS, P_GAUCHE, P_DROITE, P_MISC1, P_PALETTE_D1, P_PALETTE_G1, P_PALETTE_D2,
                 P_PALETTE_G2, P_PAVE, P_GACHETTE_G, P_GACHETTE_D, P_NB };
// Souris (page Contrôles, onglet Souris) : boutons de la souris (gauche, droit, milieu, arrière, avant) et molette (vers
// le haut, vers le bas), chacun donné à une action de la manette (ordre K_A … K_RSR : boutons, directions des sticks,
// SL, SR ; -1 : aucune). Clés mouse_left … de recomp.ini (SOURIS_CLES, lanceur.cpp), mêmes que Settings::mouse_buttons
// du jeu (runtime/os/settings.h).
constexpr int NB_BOUTONS_SOURIS = 7;

enum Zone : int {
    Z_AUCUNE = 0, Z_PRINCIPAL, Z_MENU_REGLAGES, Z_MENU_CONTROLES, Z_MENU_CONSTRUCTION, Z_MENU_QUITTER, Z_COPIE,
    Z_FR, Z_EN, Z_REDUIRE, Z_FERMER, Z_PARCOURIR, Z_FERMER_PAGE,
    Z_RES_G, Z_RES_D, Z_HZ_G, Z_HZ_D, Z_NATIF_G, Z_NATIF_D, Z_AFF_G, Z_AFF_D, Z_VOL_G, Z_VOL_D, Z_FOND_G, Z_FOND_D,
    Z_FILS_G, Z_FILS_D, Z_RECONSTRUIRE, Z_ANNULER, Z_JOURNAL, Z_LANGUE_G, Z_LANGUE_D,
    Z_AFF_PLEIN, Z_AFF_FEN, Z_MAJ, Z_MAJ_AUTO_G, Z_MAJ_AUTO_D, Z_VIB_G, Z_VIB_D, Z_MENU_RAPPORT, Z_DESINSTALLER, Z_MAJ_JEU,
    Z_PRESET_G, Z_PRESET_D,                                   // page Contrôles : préréglage du clavier
    Z_MENU_GRAPHISMES,                                        // page Graphismes (2026-11-12)
    Z_DLSS_G, Z_DLSS_D, Z_DLSSM_G, Z_DLSSM_D,                 // page Graphismes : mode et modèle du DLSS
    Z_FSR_G, Z_FSR_D, Z_FSRV_G, Z_FSRV_D,                     // page Graphismes : mode et version du FSR d'AMD
    Z_GPU_G, Z_GPU_D,                                         // page Graphismes : carte graphique
    Z_BROUIL_G, Z_BROUIL_D,                                   // page Graphismes (Linux) : brouillard volumétrique
    Z_FSR4_LIB, Z_FSR4_EFFACER,                               // page Graphismes (Linux) : bibliothèque FSR 4 du joueur
    Z_DEPLACER, Z_RACCOURCI,                                  // page Réglages : emplacement du jeu, raccourci
    Z_Q_OUI, Z_Q_NON,                                         // question à l'écran : OUI (ou OK), NON
    Z_ONGLET_CLAVIER, Z_ONGLET_MANETTE, Z_PAD_DEFAUT,         // page Contrôles : onglets, manette par défaut
    Z_PAD0, Z_PAD_FIN = Z_PAD0 + NB_PAD - 1,                  // bouton de la Switch (liste) : attend l'entrée voulue
    Z_PADG0, Z_PADG_FIN = Z_PADG0 + NB_PAD - 1,               // ‹ : entrée précédente
    Z_PADD0, Z_PADD_FIN = Z_PADD0 + NB_PAD - 1,               // › : entrée suivante
    Z_ENTREE0, Z_ENTREE_FIN = Z_ENTREE0 + P_NB - 1,           // entrée de la manette sur le dessin (clic)
    Z_TOUCHE0, Z_TOUCHE_FIN = Z_TOUCHE0 + NB_TOUCHES - 1,     // page Contrôles : une case par touche
    Z_ONGLET_SOURIS, Z_SOURIS_G, Z_SOURIS_D, Z_SOURIS_VIT_G, Z_SOURIS_VIT_D,   // onglet Souris : mode souris, vitesse
    Z_SOURIS_B0, Z_SOURIS_B_FIN = Z_SOURIS_B0 + 2 * NB_BOUTONS_SOURIS - 1,  // ‹ › du bouton de chaque bouton de la souris
    // onglet Joueurs (co-op local) : joueurs en local, « tout rendre », carte des joueurs de l'accueil ; par joueur : sa
    // ligne (rendre sa manette), ‹ › (échanger avec le joueur d'avant, d'après)
    Z_ONGLET_JOUEURS, Z_JOUEURS_G, Z_JOUEURS_D, Z_JOUEURS_RENDRE, Z_ACCUEIL_JOUEURS, Z_VISEE_G, Z_VISEE_D,
    Z_JOUEUR0, Z_JOUEUR_FIN = Z_JOUEUR0 + 3, Z_JOUEURG0, Z_JOUEURG_FIN = Z_JOUEURG0 + 3, Z_JOUEURD0,
    Z_JOUEURD_FIN = Z_JOUEURD0 + 3,
    // onglet Manette : ‹ › le joueur dont les boutons sont montrés (chacun les siens), le bandeau (ouvre la liste des
    // joueurs), un joueur de cette liste
    Z_PADJ_G, Z_PADJ_D, Z_PADJ_LISTE, Z_PADJ_L0, Z_PADJ_L_FIN = Z_PADJ_L0 + 3,
    Z_SON_G, Z_SON_D,   // page Réglages : sortie audio (auto, stéréo, 5.1)
    Z_ONGLET_IMAGE, Z_ONGLET_HDR, Z_HDR_G, Z_HDR_D, Z_HDR_PIC_G, Z_HDR_PIC_D, Z_HDR_BLANC_G, Z_HDR_BLANC_D,   // page
    Z_FORMAT_G, Z_FORMAT_D,                                               // Graphismes : onglets, format, HDR
};
constexpr int NB_JOUEURS = 4;   // co-op local : joueurs au plus (local_players, comme le jeu : runtime/os/gfx.h)

// tâche en cours, lancée par le launcher (même protocole de lignes « @… »)
enum class Tache { Construction, Shaders, MiseAJour, Deplacement };

// modes du DLSS dans recomp.ini (clé dlss), dans l'ordre de ReglagesJeu::dlss
inline const char* const DLSS_MODES[6] = {"off", "dlaa", "quality", "balanced", "performance", "ultra_performance"};
// échelle du rendu 3D de chaque mode, en % (0 : celle de render_scale)
inline const int DLSS_ECHELLES[6] = {0, 100, 67, 58, 50, 33};
// modes du FSR d'AMD dans recomp.ini (clé fsr), dans l'ordre de ReglagesJeu::fsr, et échelle du rendu 3D de chacun
inline const char* const FSR_MODES[6] = {"off", "native", "quality", "balanced", "performance", "ultra_performance"};
inline const int FSR_ECHELLES[6] = {0, 100, 67, 59, 50, 33};

struct ReglagesJeu {   // recomp.ini du jeu
    int hz = 60;                // 60, 90, 120
    int resolution = 0;         // 0 auto, 720, 1080, 1440, 2160
    int echelle = 100;          // échelle du rendu 3D en % : 100 (natif), 85, 75, 67 (render_scale)
    // DLSS de NVIDIA (dlss) : 0 non, 1 DLAA, 2 qualité, 3 équilibré, 4 performances, 5 ultra performances (valeurs de
    // recomp.ini : DLSS_MODES)
    int dlss = 0;
    int dlss_modele = 1;        // 1 : DLSS 4 (modèle K), 2 : DLSS 4.5 (modèle M) (dlss_model)
    // FSR d'AMD (fsr), sur toute carte : 0 non, 1 natif, 2 qualité, 3 équilibré, 4 performances, 5 ultra performances
    // (FSR_MODES) ; sans effet quand le DLSS sert (carte NVIDIA RTX et DLSS activé). fsr_version : 0 auto (FSR 4 si la
    // carte le propose, sinon FSR 3.1), 3 ou 4 imposé.
    int fsr = 0;
    int fsr_version = 0;
    // carte graphique (gpu) : « auto », ou le nom d'une carte (Carte::nom ; à la main, un morceau du nom suffit). Le mode
    // DLSS est gardé quand la carte n'est pas une NVIDIA RTX : grisé ici, sans effet dans le jeu (dlss.cpp, carte_dlss).
    std::string gpu = "auto";
    bool sans_bordure = true;   // plein écran sans bordure, sinon fenêtré
    std::string langue = "auto";   // langue du jeu (code de la console), auto = celle de Windows
    int vibration = 100;        // vibrations de la manette, en % (0 : aucune)
    int canaux_audio = 0;       // sortie audio (audio_channels) : 0 auto, 2 stéréo, 6 5.1
    // brouillard volumétrique du moteur (volumetric_fog, page Graphismes sous Linux) : coupé, la cinématique du prologue
    // passe de 13-22 à 55-60 img/s sur le Steam Deck
    bool brouillard = true;
    // Linux : bibliothèque FSR 4 fournie par le joueur (fsr4_library ; vide : aucune), choisie par PARCOURIR sur la page
    // Graphismes. AMD ne publie pas le FSR pour Linux ; le launcher ne dit pas où la trouver (comme Longshot).
    std::wstring fsr4_lib;
    // touches du clavier par action (scancodes, 0xE0xx : touche étendue ; 0 : aucune) ; par défaut les positions du jeu
    unsigned touches[NB_TOUCHES] = {0x2E, 0x2D, 0x2F, 0x2C, 0x10, 0x12, 0x13, 0x14, 0x32, 0x31, 0x21, 0x23,
                                    0xE048, 0xE050, 0xE04B, 0xE04D, 0x11, 0x1F, 0x1E, 0x20, 0x17, 0x25, 0x24, 0x26,
                                    0, 0, 0, 0};
    bool touches_ecrites = false;   // recomp.ini contient des clés key_… (ou le joueur vient de changer une touche)
    // entrée de la manette de chaque bouton de la Switch, pour chaque joueur (pad_… joueur 1, p2_pad_… joueurs 2 à 4,
    // comme Settings::pad et pad_joueurs du jeu) ; par défaut, la disposition par position du jeu
    uint8_t manette[NB_JOUEURS][NB_PAD] = {
        {P_EST, P_SUD, P_NORD, P_OUEST, P_EPAULE_G, P_EPAULE_D, P_GACHETTE_G, P_GACHETTE_D, P_START, P_BACK, P_STICK_G,
         P_STICK_D, P_HAUT, P_BAS, P_GAUCHE, P_DROITE},
        {P_EST, P_SUD, P_NORD, P_OUEST, P_EPAULE_G, P_EPAULE_D, P_GACHETTE_G, P_GACHETTE_D, P_START, P_BACK, P_STICK_G,
         P_STICK_D, P_HAUT, P_BAS, P_GAUCHE, P_DROITE},
        {P_EST, P_SUD, P_NORD, P_OUEST, P_EPAULE_G, P_EPAULE_D, P_GACHETTE_G, P_GACHETTE_D, P_START, P_BACK, P_STICK_G,
         P_STICK_D, P_HAUT, P_BAS, P_GAUCHE, P_DROITE},
        {P_EST, P_SUD, P_NORD, P_OUEST, P_EPAULE_G, P_EPAULE_D, P_GACHETTE_G, P_GACHETTE_D, P_START, P_BACK, P_STICK_G,
         P_STICK_D, P_HAUT, P_BAS, P_GAUCHE, P_DROITE}};
    // recomp.ini contient les clés des boutons de ce joueur (ou il vient d'en changer un)
    bool manette_ecrite[NB_JOUEURS] = {};
    // mode souris du jeu (mouse_keyboard) : la souris du PC devient le Joy-Con 2 droit posé comme une souris ; vitesse de
    // la souris en % (mouse_speed) ; bouton de la Switch de chaque bouton de la souris (mouse_left …)
    bool souris = false;
    int souris_vitesse = 100;
    int souris_boutons[NB_BOUTONS_SOURIS] = {K_R, K_ZR, K_RSTICK, -1, -1, -1, -1};
    int joueurs = 4;   // co-op local : joueurs en local, 1 à 4 (local_players ; 1 : toutes les manettes au joueur 1)
    // HDR (hdr) : le jeu sort en HDR10 quand l'écran est en HDR dans Windows ; luminosité maximale de l'écran (hdr_peak)
    // et blanc papier (hdr_paper_white), en nits
    bool hdr = false;
    int hdr_pic = 1000;
    int hdr_blanc = 203;
    // format de l'image (aspect_ratio) : 16:9 (celui de la console), 21:9, 32:9 ou auto (celui de l'écran) ; plus large
    // que 16:9, le jeu rend nativement à ce format
    std::string format = "16:9";
    int visee = 100;   // campagne en co-op : vitesse de la visée de l'artilleur au stick droit, en % (stick_aim_speed)
};

// Manettes vues par le launcher (manette.cpp, SDL3 : onglet Manette de la page Contrôles)
struct EtatManettes {
    bool sdl = false;        // SDL3.dll chargée et prête
    int nb = 0;              // manettes branchées
    // manette montrée par l'onglet Manette : celle du joueur choisi (g.pad_joueur), sinon la première
    std::wstring nom;        // son nom
    int famille = 0;         // 0 inconnue, 1 Xbox, 2 PlayStation, 3 Nintendo
    int type = -1;           // SDL_GamepadType (5 PS4, 6 PS5, 7 Pro, 8 et 9 Joy-Con seul, 10 paire…)
    uint32_t montree = 0;    // ses entrées appuyées (un bit par EntreePad) : dessin, attente d'un appui
    float axes[4] = {};      // ses sticks, de −1 à 1 : gauche x, y (vers le bas), droit x, y
    uint32_t appuyees = 0;   // entrées appuyées sur toutes les manettes (navigation dans le launcher)
    // co-op local : manette de chaque joueur (vide : libre), joueurs dont la manette est gardée mais débranchée,
    // manettes branchées sans joueur
    std::wstring joueurs[NB_JOUEURS];
    bool gardes[NB_JOUEURS] = {};
    int sans_joueur = 0;
};

// Carte graphique vue par Vulkan (lanceur.cpp, cartes_lister), comme le jeu la voit
struct Carte {
    std::string nom;          // nom Vulkan : celui que le jeu cherche dans recomp.ini (gpu)
    uint32_t fabricant = 0;   // 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
    bool dediee = false;      // carte dédiée (pas intégrée au processeur)
    uint64_t memoire = 0;     // mémoire vidéo (plus grand tas local)
};

// Question posée dans la fenêtre du launcher (lanceur.cpp, demander ; dessin.cpp, boite_question) : oui / non ou un
// simple message, qui se mène à la souris, au clavier et à la manette
struct Question {
    bool active = false;
    std::wstring texte;
    bool oui_non = true;      // sinon un message et OK
    bool attention = false;   // mise en garde : cadre ambre
    int defaut = Z_Q_OUI;     // bouton choisi par Entrée, ou par A quand rien n'est sélectionné
    int reponse = -1;         // 1 oui (OK), 0 non ; -1 : pas encore répondu
};

struct Construction {
    std::mutex lk;
    Tache tache = Tache::Construction;
    bool active = false, finie = false, echec = false, annulee = false;
    std::vector<std::string> etapes;   // identifiants (preparer.py)
    std::vector<int> statut;           // 0 à faire, 1 en cours, 2 faite, 3 déjà faite
    int courante = -1;
    double progres = 0;                // de l'étape courante
    std::wstring info, erreur;
    std::vector<std::wstring> journal;
    ULONGLONG debut = 0, fin = 0;
    HANDLE job = nullptr, processus = nullptr;
};

struct App {
    HWND hwnd = nullptr;
    HINSTANCE inst = nullptr;
    float dpi = 96.f;
    Langue langue = Langue::Fr;
    Page page = Page::Aucune;
    int capture = -1;   // page Contrôles : action dont on attend la nouvelle touche ; -1 : aucune
    unsigned capture_mod = 0;   // touche modificatrice appuyée pendant l'attente (donnée seule si relâchée seule)
    int onglet_controles = 0;      // page Contrôles : onglet 0 Clavier, 1 Manette, 2 Souris, 3 Joueurs
    int pad_joueur = 0;            // onglet Manette : le joueur dont les boutons sont montrés (0 à 3)
    bool liste_joueurs = false;    // onglet Manette : liste des joueurs ouverte sous le bandeau
    int onglet_graphismes = 0;     // page Graphismes : onglet 0 Image, 1 Écran (format, HDR)
    int capture_pad = -1;          // onglet Manette : bouton de la Switch qui attend un appui sur la manette ; -1 : aucun
    uint32_t pad_tenues = 0;       // entrées déjà appuyées quand l'attente a commencé (ne comptent qu'une fois relâchées)
    bool pad_nav = false;          // sélection menée par la manette (zone_survol) : cadre dessiné, souris ignorée
    // chemins
    std::wstring dossier_exe, recomp, jeu, extraits, ini, copie;
    bool copie_ok = false;
    std::wstring copie_message;
    bool jeu_pret = false, jeu_lance = false;
    bool jeu_obsolete = false;   // des étapes sont à refaire après une mise à jour : reconstruction proposée, jamais imposée
    std::wstring version;        // version installée (recomp/VERSION)
    // mises à jour (releases GitHub) : seulement pour un paquet installé (lanceur.exe à côté de recomp/)
    bool paquet = false, maj_auto = true;
    bool sources = false;        // dossier de développement (sources du launcher à côté) : jamais déplacé
    // déplacement de l'installation (page Réglages, deplacer.py) : dossier d'arrivée, sur un autre volume ou non
    std::wstring dep_vers;
    bool dep_autre_volume = false;
    std::mutex maj_lk;
    std::wstring maj;            // version disponible, plus récente (vide : à jour ou pas encore vérifié)
    bool quitter_sans_question = false;   // fermeture pour installer une mise à jour
    bool sans_jeu = false;                // vérification (LANCEUR_ACTION=shaders) : shaders compilés, jeu non lancé
    ReglagesJeu reglages;
    // cartes graphiques : remplies une fois par un fil au démarrage (cartes_lister), lisibles quand cartes_pretes est vrai
    std::vector<Carte> cartes;
    std::atomic<bool> cartes_pretes{false};
    int volume = 100;            // RECOMP_VOLUME
    bool fond_video = true;
    int fils = 0;                // 0 = automatique
    int fils_max = 8;
    // interaction
    float sx = -1, sy = -1;      // souris (DIP)
    bool bouton_bas = false;
    int zone_survol = Z_AUCUNE, zone_appui = Z_AUCUNE;
    std::wstring statut_jeu;     // message après une partie (code de sortie…)
    bool rapport_en_cours = false;   // RAPPORT DE BUG : rapport.py tourne
    Construction cons;
    Question question;
    ULONGLONG t0 = 0;
};

extern App g;

// textes (textes.cpp) : clé → texte dans la langue courante
const wchar_t* T(const char* cle);
// langues du jeu proposées (codes de la console) et leur nom dans leur propre langue
extern const char* const LANGUES_JEU[];
extern const int NB_LANGUES_JEU;
std::wstring nom_langue_jeu(const std::string& code);

// vidéo de fond (video.cpp)
void video_demarrer(const std::wstring& dossier);
void video_arreter();
int video_nombre();
// dernière image décodée (BGRA, lignes de haut en bas) ; rend false si rien de nouveau depuis `numero`
bool video_image(uint64_t& numero, std::vector<uint8_t>& px, uint32_t& w, uint32_t& h, double& t, double& duree);

// dessin (dessin.cpp)
bool dessin_init(HWND hwnd);
void dessin_redim();
void dessin_image();          // une image complète ; met à jour g.zone_survol
void dessin_liberer();
int zone_sous(float x, float y);   // zone cliquable sous le point (DIP), d'après la dernière image
bool zone_presente(int id);         // la zone était-elle dans la dernière image ?
int zone_premiere();                // première zone de la dernière image (Z_AUCUNE : aucune)
// zone la plus proche de `depuis` dans la direction (dx, dy) (une seule composante non nulle), d'après la dernière
// image ; Z_AUCUNE s'il n'y en a pas
int zone_voisine(int depuis, int dx, int dy);
// sélecteur ‹ › de la dernière image qui contient la zone z : ses zones ‹ et ›, et *ligne si z est sa ligne entière
// (onglet Manette) ; faux si z n'est pas dans un sélecteur
bool selecteur_de(int z, int* zg, int* zd, bool* ligne);
// onglet voisin de l'onglet ouvert dans la dernière image (sens −1 ou 1, en boucle) ; Z_AUCUNE : pas d'onglets
int onglet_voisin(int sens);

// lanceur.cpp
std::string utf8(const std::wstring& w);
std::wstring wide(const std::string& s);
int fils_effectifs();
int touches_prereglage_courant();   // 0 : WASD (QWERTY), 1 : ZQSD (AZERTY), -1 : touches personnalisées
// Carte que le jeu prendra avec le réglage gpu (même règle que vk_render.cpp, choisir_carte) : indice dans g.cartes, -1
// si la liste n'est pas prête ou vide ; *nommee : désignée par le réglage (sinon choix automatique)
int carte_du_jeu(bool* nommee = nullptr);
// Le DLSS est-il possible sur cette carte ? Une NVIDIA RTX (même règle que dlss.cpp, carte_dlss) ; oui tant qu'on ne
// sait pas (liste pas prête, aucune carte Vulkan : le jeu tranchera)
bool dlss_possible();
std::wstring nom_carte(const std::string& nom);   // nom affiché : sans (TM) ni (R), « GeForce RTX 5070 Ti »
// Raccourci du launcher sur le bureau (page Réglages) : 0 aucun, 1 présent, vers ce launcher, 2 vers un autre dossier
int raccourci_etat();
// Question dans la fenêtre du launcher (type : MB_YESNO ou MB_OK, MB_ICONWARNING, MB_DEFBUTTON2 comme MessageBoxW) ;
// rend vrai pour oui (ou OK). Attend la réponse en faisant tourner la fenêtre (images, messages, manettes).
bool demander(const std::wstring& texte, UINT type);

// manette.cpp
void manettes_lire();                 // une fois par image hors partie : SDL3 seulement quand une manette est branchée
void manettes_fermer();               // rend les manettes et SDL (onglet quitté, jeu lancé)
const EtatManettes& manettes();       // dernier état lu
std::wstring nom_entree(int entree, int famille);   // « B / ○ » (famille 0), « ○ » (PlayStation)…
// Co-op local, avant la partie : une manette rejoint à son premier appui comme le plus petit joueur libre, comme dans le
// jeu. La manette de chaque joueur est gardée dans recomp.ini (player1_controller…, section [players]), que le jeu lit
// et écrit aussi : les deux montrent les mêmes joueurs. Rendre la manette d'un joueur (-1 : tous ; le joueur l'oublie),
// échanger les manettes de deux joueurs ; lues et écrites par reglages_lire et reglages_ecrire (lanceur.cpp).
void joueurs_liberer(int joueur);
void joueurs_echanger(int a, int b);
void joueur_garder(int joueur, const std::string& ident);   // reglages_lire : manette gardée (vide : libre)
std::string joueur_ident(int joueur);                       // reglages_ecrire
void recomp_ini_ecrire();                                   // lanceur.cpp (reglages_ecrire) : recomp.ini
void jlog(const wchar_t* fmt, ...);   // une ligne horodatée dans lanceur.log (en anglais)

}  // namespace lz
