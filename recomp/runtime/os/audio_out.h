// Sortie audio de l'hôte (audio_out.cpp) : périphérique Windows par défaut, 48 kHz, flottant, stéréo ou 5.1 (canaux).
#pragma once
#include <cstdint>

namespace hos {
namespace audio_out {

// Rappel de mixage : écrit `frames` trames flottantes de canaux() canaux (48 kHz, entrelacées) dans dst.
// Appelé par le fil de rendu audio, au rythme de l'horloge de la carte son.
using MixFn = void (*)(float* dst, uint32_t frames);

// Canaux de la sortie, 2 ou 6 (5.1 : avant gauche, avant droit, centre, caisson de basses, arrière gauche, arrière
// droit, l'ordre de la Switch et de Windows), décidés une fois au premier appel : réglage audio_channels (auto, 2, 6 ;
// RECOMP_AUDIO_CHANNELS pour les essais) ; auto : 6 quand le périphérique de sortie par défaut en a 6 ou plus. C'est
// aussi ce que le jeu apprend (hle_audio.cpp, GetActiveAudioDeviceChannelCountForOutput) : il mixe alors en 5.1.
int canaux();

// Ouvre le périphérique dans un fil dédié (nouvel essai s'il manque ou disparaît).
// RECOMP_NO_AUDIO=1 : aucune sortie (les flux restent consommés par l'horloge virtuelle du HLE).
void start(MixFn mix);
// Vrai quand le périphérique est ouvert : c'est alors lui qui consomme les flux du jeu.
bool active();
// Gain de sortie en % (0 à 100) : RECOMP_VOLUME au démarrage (le réglage du launcher), puis le menu en jeu (menu.cpp),
// qui le change pendant la partie.
int volume();
void set_volume(int pourcent);

}  // namespace audio_out
}  // namespace hos
