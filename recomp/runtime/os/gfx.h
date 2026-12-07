// HLE graphique : interface entre la couche NVN (hle_gfx.cpp) et la présentation hôte (present.cpp).
#pragma once
#include "hos.h"

#include <cstring>

namespace hos {

void gfx_open_window(int width, int height);           // crée la fenêtre hôte (une fois)
void gfx_present(const float rgba[4], uint64_t frame);  // présente une image (cadencée à 60 Hz)
bool gfx_window_focused();                              // la fenêtre hôte a le focus clavier
void* gfx_window_handle();                             // HWND (moteur Vulkan) ; Linux : SDL_Window*
#ifndef _WIN32
// Linux (present.cpp, SDL3) : boucle d'événements du fil principal tant que fini(arg) est faux (run_main_thread) ;
// extensions d'instance Vulkan et surface de la fenêtre ; taille de la fenêtre en pixels
void gfx_boucle_principale(bool (*fini)(void*), void* arg);
bool gfx_vk_extensions(std::vector<const char*>& ext);
bool gfx_vk_surface(void* instance, void* gipa, uint64_t* surface);
void gfx_window_pixels(int* w, int* h);
#endif
void gfx_status(const char* text);                     // état affiché dans le titre de la fenêtre (avant la 1re image)
void gfx_count_frame(uint64_t frame);
// écran virtuel (hle_gfx.cpp) : période de vblank en ticks du compteur invité (31,25 MHz), image affichée à un vblank
uint64_t vi_vblank_period();
void gfx_screen_size(int* w, int* h);   // résolution de l'écran principal de l'hôte
void gfx_screen_pixels(int* w, int* h); // la même en pixels réels, sans la mise à l'échelle de Windows (son format exact)
// Écran virtuel annoncé au jeu (hle_gfx.cpp) : hauteur du mode (réglage resolution), largeur selon le format (réglage
// aspect_ratio). Rend vrai s'il est plus large que 16:9.
bool gfx_virtual_display(int* w, int* h);
void vi_frame_displayed(uint64_t frame, uint64_t queued_tick, uint64_t shown_tick);                  // compteur img/s quand Vulkan présente

// Entrées hôte (input.cpp) : clavier (si la fenêtre a le focus) + première manette XInput,
// dans la convention Switch (bits nn::hid::NpadButton, sticks ±32767, haut = +y).
struct HostPad {
    uint64_t buttons = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    bool xinput = false;   // une manette XInput est branchée
};
HostPad host_poll_input();   // joueur 1 : clavier et première manette jointe (toutes si local_players = 1)
// Co-op local (input.cpp, réglage local_players) : jusqu'à 4 joueurs, une manette chacun ; une manette rejoint, à son
// premier appui, comme le plus petit joueur libre. Joueurs 2 à 4 (player 1 à 3) : état lu par le dernier
// host_poll_input ; faux tant qu'aucune manette ne tient ce joueur.
constexpr int HOST_MAX_PLAYERS = 4;
bool host_player_input(int player, HostPad* out);
// Stick droit d'un joueur (0 à 3) au dernier host_poll_input, ±32767, haut = +y ; faux sans manette (joueurs 2 à 4).
// Campagne en co-op : l'artilleur vise avec, à la place du capteur souris de son Joy-Con 2 (hle_kbm.cpp).
bool host_player_aim(int player, int32_t* rx, int32_t* ry);
// Style de Npad présenté au jeu pour un joueur (0 à 3 ; svc_hid.cpp) : bits nn::hid::NpadStyleSet (0 : déconnecté)
uint32_t hid_npad_style(int player);
// Campagne en co-op (hle_kbm.cpp) : le joueur dont le Joy-Con est posé comme une souris est l'artilleur, les autres
// pilotent ; coop_roles, à chaque lecture des manettes, passe la souris au joueur qui tient son stick droit penché
bool coop_artilleur(int player);
void coop_roles();
// Joueurs connectés pour l'applet « manettes » (nn::hid::ShowControllerSupport) : le joueur 1 (le clavier le pilote
// sans manette), puis les joueurs 2 à 4 tenus à la suite.
int host_players_connected();
// La manette du joueur `player` (1 à 3) le quitte (nn::hid DisconnectNpad) ; elle rejoint à son prochain appui.
void host_player_leave(int player);
// Le jeu échange les manettes de deux joueurs (0 à 3 ; nn::hid SwapNpadAssignment) : chacun prend la manette de l'autre.
void host_player_swap(int a, int b);
// Applet « manettes » (svc_hid.cpp) : comme celle de la console, elle numérote les joueurs à la suite (joueurs 1 et 4 →
// 1 et 2) ; vrai si un joueur a changé de numéro.
bool host_players_compact();
// Vibration envoyée par le jeu (svc_hid.cpp, nn::hid::SendVibrationValue) pour un côté de la manette d'un joueur
// (0 à 3 ; côté 0 gauche, 1 droite) : amplitudes 0..1 et fréquences (Hz) des bandes basse et haute ; appliquée par
// input.cpp à 60 Hz.
void host_set_vibration(int player, int side, float amp_low, float freq_low, float amp_high, float freq_high);
// Souris du jeu (hle_kbm.cpp, réglage mouse_keyboard) : Raw Input enregistré à la création de la fenêtre ; messages de la
// fenêtre qui la concernent (vrai : traité, *res est la réponse) ; boutons de la souris appuyés pendant la capture
// (bits Settings::M_GAUCHE…, 0 hors capture), que input.cpp change en boutons de la manette.
void kbm_window_created(void* hwnd);
bool kbm_wndproc(void* hwnd, unsigned msg, uintptr_t wp, intptr_t lp, intptr_t* res);
uint32_t kbm_mouse_buttons();
void kbm_release();   // (aussi dans hos.h) curseur de Windows rendu s'il est retenu, avant de terminer le processus
// Ctrl, Maj, Alt tenus (Settings::MODIF_*, input.cpp) ; AltGr ne compte ni comme Ctrl ni comme Alt
unsigned host_modifiers_held();

}  // namespace hos
