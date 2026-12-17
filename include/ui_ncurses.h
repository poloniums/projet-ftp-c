#ifndef UI_NCURSES_H
#define UI_NCURSES_H

#include "client.h"

/**
 * @brief Initialise ncurses (couleurs, clavier, gestion de SIGINT).
 * @return 0 si OK, -1 si erreur.
 */
int ui_init(void);

/**
 * @brief Restaure le terminal. Sans effet si ncurses n'est pas actif.
 */
void ui_cleanup(void);

/**
 * @brief Affiche l'ecran a deux panneaux (local a gauche, serveur a droite).
 * @param sock Socket connectee et authentifiee.
 * @param opts Options du client (non NULL).
 * @return 0 si OK, -1 si erreur.
 */
int ui_run_arcade_menu(int sock, const cli_options_t *opts);

#endif
