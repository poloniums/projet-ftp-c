#ifndef CLIENT_H
#define CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#define DEFAULT_PORT 2121

/** @brief Action demandee en ligne de commande. */
typedef enum {
    action_none,
    action_upload,
    action_download,
    action_remove,
    action_interactive
} cli_action_t;

/** @brief Options du client apres parsing. */
typedef struct {
    char *server;
    uint16_t port;
    char *password;
    char *source;
    char **items;
    int item_count;
    cli_action_t action;
    bool compress;
} cli_options_t;

/**
 * @brief Parse les options de la ligne de commande.
 * @param argc Nombre d'arguments.
 * @param argv Tableau d'arguments.
 * @param opts Structure a remplir.
 * @return 0 si OK, 1 si aide demandee, -1 si erreur.
 */
int cli_parse_args(int argc, char **argv, cli_options_t *opts);

/**
 * @brief Affiche l'aide sur la sortie d'erreur.
 * @param prog Nom du programme (argv[0]).
 */
void cli_print_usage(const char *prog);

#endif
