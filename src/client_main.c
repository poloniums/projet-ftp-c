/**
 * @file client_main.c
 * @brief Point d'entrée du client : choix entre mode batch et interactif.
 */

#include <stdio.h>
#include <unistd.h>
#include "client.h"
#include "protocol.h"
#include "ui_ncurses.h"

/**
 * @brief Affiche la racine du serveur en texte (sans interface ncurses).
 *
 * Utilisé quand l'entrée ou la sortie n'est pas un terminal. Chaque ligne
 * indique le type (F fichier, D dossier), la taille et le nom.
 *
 * @param opts Options du client (serveur, port, mot de passe).
 * @return 0 en cas de succès, 2 si la connexion échoue, 3 si le serveur
 *         refuse le listing, 5 en cas d'erreur de communication.
 */
static int show_listing(const cli_options_t *opts) {
    cli_entry_t *entries = NULL;
    uint32_t count = 0;
    int sock = cli_connect(opts);
    int rc;

    if (sock < 0) {
        return 2;
    }
    rc = cli_list(sock, "", &entries, &count);
    if (rc != 0) {
        fprintf(stderr, "Listing impossible (code %d)\n", rc);
        cli_disconnect(&sock);
        return rc > 0 ? 3 : 5;
    }
    for (uint32_t i=0; i<count; ++i) {
        printf("%c %12llu  %s\n", entries[i].type == entry_dir ? 'D' : 'F',
               (unsigned long long)entries[i].size, entries[i].name);
    }
    cli_free_entries(entries, count);
    cli_disconnect(&sock);
    return 0;
}

/**
 * @brief Lance le mode interactif.
 *
 * Ouvre l'interface ncurses si l'entrée et la sortie sont des terminaux,
 * sinon affiche simplement le listing en texte.
 *
 * @param opts Options du client.
 * @return 0 en cas de succès, 2 si la connexion échoue, 1 si l'interface
 *         se termine sur une erreur.
 */
static int run_interactive(const cli_options_t *opts) {
    int sock;
    int rc;

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return show_listing(opts);
    }
    sock = cli_connect(opts);
    if (sock < 0) {
        return 2;
    }
    rc = ui_run_arcade_menu(sock, opts);
    cli_disconnect(&sock);
    return rc == 0 ? 0 : 1;
}

/**
 * @brief Point d'entrée du client.
 *
 * @param argc Nombre d'arguments.
 * @param argv Tableau des arguments.
 * @return 0 en cas de succès, sinon un code d'erreur (voir cli_run_batch).
 */
int main(int argc, char **argv) {
    cli_options_t opts = {0};
    int ret = cli_parse_args(argc, argv, &opts);

    if (ret != 0) {
        cli_print_usage(argv[0]);
        return ret < 0 ? 1 : 0;
    }
    if (opts.action == action_interactive) {
        return run_interactive(&opts);
    }
    return cli_run_batch(&opts);
}