#ifndef ANIM_NCURSES_H
#define ANIM_NCURSES_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Style d'animation pendant un transfert.
 */
typedef enum {
    anim_style_mario = 0, /**< Transfert standard (-u / -d) */
    anim_style_sonic = 1  /**< Transfert compresse (-z) */
} anim_style_t;

/**
 * @brief Contexte d'affichage de l'animation de transfert.
 */
typedef struct {
    anim_style_t style;
    const char *label;
    uint64_t total_bytes;
    int start_row;
    int start_col;
    int width;
} anim_ctx_t;

/**
 * @brief Initialise un contexte d'animation.
 * @param ctx Contexte a remplir (non NULL).
 * @param style Style Mario ou Sonic.
 * @param label Texte affiche au-dessus de la barre.
 * @param total_bytes Taille totale du transfert en octets.
 */
void anim_init(anim_ctx_t *ctx, anim_style_t style, const char *label, uint64_t total_bytes);

/**
 * @brief Dessine une frame de l'animation dans le terminal ncurses courant.
 * @param ctx Contexte d'animation (non NULL).
 * @param transferred_bytes Nombre d'octets deja transferes.
 * @param speed_kbps Debit instantane estime en Ko/s.
 */
void anim_draw_frame(const anim_ctx_t *ctx, uint64_t transferred_bytes, double speed_kbps);

/**
 * @brief Lance une simulation de progression (utile pour tester sans serveur).
 * @param style Style Mario ou Sonic.
 * @param label Texte affiche au-dessus de la barre.
 * @param duration_ms Duree totale de la simulation en millisecondes.
 */
void anim_run_demo(anim_style_t style, const char *label, int duration_ms);

#endif
