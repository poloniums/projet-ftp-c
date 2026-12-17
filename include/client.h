#ifndef CLIENT_H
#define CLIENT_H

/**
 * @file client.h
 * @brief Interface du client FTP : options, connexion, mode batch, listing.
 */

#include <stdbool.h>
#include <stdint.h>

/** Port TCP par défaut du serveur. */
#define DEFAULT_PORT 2121

/** @brief Action demandée en ligne de commande. */
typedef enum {
    action_none,        /**< Aucune action choisie. */
    action_upload,      /**< Envoi vers le serveur (-u). */
    action_download,    /**< Téléchargement depuis le serveur (-d). */
    action_remove,      /**< Suppression sur le serveur (-r). */
    action_interactive  /**< Interface ncurses (-i, par défaut). */
} cli_action_t;

/** @brief Options du client, issues de la ligne de commande. */
typedef struct {
    char *server;        /**< Adresse du serveur (-s). */
    uint16_t port;       /**< Port du serveur (-P). */
    char *password;      /**< Mot de passe (-p), NULL pour le demander. */
    char *source;        /**< Fichier ou dossier concerné (-f). */
    char **items;        /**< Éléments positionnels (pointent dans argv). */
    int item_count;      /**< Nombre d'éléments positionnels. */
    cli_action_t action; /**< Action à exécuter. */
    bool compress;       /**< Compression demandée (-z). */
} cli_options_t;

/** @brief Entrée d'un listing distant. */
typedef struct {
    uint8_t type;  /**< Type de l'entrée (fichier ou dossier). */
    uint64_t size; /**< Taille en octets. */
    char *name;    /**< Nom alloué dynamiquement, libéré par cli_free_entries. */
} cli_entry_t;

/**
 * @brief Analyse la ligne de commande et remplit les options.
 *
 * @param argc Nombre d'arguments.
 * @param argv Tableau des arguments.
 * @param opts Options à remplir, initialisées à zéro par l'appelant.
 * @return 0 en cas de succès, 1 si l'aide est demandée, -1 en cas d'erreur.
 */
int cli_parse_args(int argc, char **argv, cli_options_t *opts);

/**
 * @brief Affiche l'aide d'utilisation sur la sortie d'erreur.
 *
 * @param prog Nom du programme (argv[0]).
 */
void cli_print_usage(const char *prog);

/**
 * @brief Se connecte au serveur et s'authentifie.
 *
 * @param opts Options du client.
 * @return La socket authentifiée (>= 0), ou -1 en cas d'erreur.
 */
int cli_connect(const cli_options_t *opts);

/**
 * @brief Exécute l'action demandée en mode batch (-u, -d ou -r).
 *
 * @param opts Options du client.
 * @return 0 en cas de succès, 1 usage, 2 connexion, 3 élément refusé,
 *         4 non supporté, 5 transfert interrompu.
 */
int cli_run_batch(const cli_options_t *opts);

/**
 * @brief Récupère le listing d'un dossier du serveur.
 *
 * @param sock Socket connectée et authentifiée.
 * @param path Dossier à lister ("" pour la racine).
 * @param entries Reçoit le tableau d'entrées, à libérer avec
 *        cli_free_entries.
 * @param count Reçoit le nombre d'entrées.
 * @return 0 en cas de succès, un statut d'erreur du serveur (> 0), ou -1.
 */
int cli_list(int sock, const char *path, cli_entry_t **entries,
             uint32_t *count);

/**
 * @brief Libère un tableau d'entrées et leurs noms.
 *
 * @param entries Tableau à libérer (peut être NULL).
 * @param count Nombre d'entrées.
 */
void cli_free_entries(cli_entry_t *entries, uint32_t count);

/**
 * @brief Termine la session proprement et ferme la socket.
 *
 * @param sock Adresse de la socket, remise à -1 après fermeture.
 */
void cli_disconnect(int *sock);

#endif /* CLIENT_H */