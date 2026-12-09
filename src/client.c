#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include "client.h"

void cli_print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s -s serveur [options]\n"
            "  -h, --help         aide\n"
            "  -s, --server HOTE  adresse du serveur\n"
            "  -P, --port PORT    port (defaut %d)\n"
            "  -p, --password MDP mot de passe\n"
            "  -f, --source CHEMIN fichier ou dossier concerne\n"
            "  -u, --upload       envoyer\n"
            "  -d, --download     telecharger\n"
            "  -r, --remove       supprimer sur le serveur\n"
            "  -z, --compress     compresser\n"
            "  -i, --interactive  interface ncurses (defaut)\n",
            prog, DEFAULT_PORT);
}

/**
 * @brief Convertit une chaine en port valide (1-65535).
 * @param str Chaine a convertir.
 * @param port Resultat.
 * @return 0 si OK, -1 si invalide.
 */
static int parse_port(const char *str, uint16_t *port) {
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0'
        || value < 1 || value > 65535) {
        fprintf(stderr, "Port invalide : %s\n", str);
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

/**
 * @brief Enregistre l'action en refusant les actions incompatibles.
 * @param opts Options en cours de remplissage.
 * @param action Action demandee.
 * @return 0 si OK, -1 si deux actions differentes.
 */
static int set_action(cli_options_t *opts, cli_action_t action) {
    if (opts->action != action_none && opts->action != action) {
        fprintf(stderr, "Une seule action a la fois (-u, -d, -r, -i)\n");
        return -1;
    }
    opts->action = action;
    return 0;
}

int cli_parse_args(int argc, char **argv, cli_options_t *opts) {
    static const struct option long_opts[] = {
        {"help", no_argument, NULL, 'h'},
        {"server", required_argument, NULL, 's'},
        {"port", required_argument, NULL, 'P'},
        {"password", required_argument, NULL, 'p'},
        {"source", required_argument, NULL, 'f'},
        {"upload", no_argument, NULL, 'u'},
        {"download", no_argument, NULL, 'd'},
        {"remove", no_argument, NULL, 'r'},
        {"compress", no_argument, NULL, 'z'},
        {"interactive", no_argument, NULL, 'i'},
        {NULL, 0, NULL, 0}
    };
    int opt;

    if (opts == NULL) {
        return -1;
    }
    opts->port = DEFAULT_PORT;
    while ((opt = getopt_long(argc, argv, "hs:P:p:f:udrzi",
                              long_opts, NULL)) != -1) {
        switch (opt) {
        case 'h':
            return 1;
        case 's':
            opts->server = optarg;
            break;
        case 'P':
            if (parse_port(optarg, &opts->port) != 0) {
                return -1;
            }
            break;
        case 'p':
            opts->password = optarg;
            break;
        case 'f':
            opts->source = optarg;
            break;
        case 'u':
            if (set_action(opts, action_upload) != 0) {
                return -1;
            }
            break;
        case 'd':
            if (set_action(opts, action_download) != 0) {
                return -1;
            }
            break;
        case 'r':
            if (set_action(opts, action_remove) != 0) {
                return -1;
            }
            break;
        case 'i':
            if (set_action(opts, action_interactive) != 0) {
                return -1;
            }
            break;
        case 'z':
            opts->compress = true;
            break;
        default:
            return -1;
        }
    }
    opts->items = argv + optind;
    opts->item_count = argc - optind;
    if (opts->action == action_none) {
        opts->action = opts->compress ? action_upload : action_interactive;
    }
    if (opts->server == NULL) {
        fprintf(stderr, "Option -s/--server obligatoire\n");
        return -1;
    }
    if (opts->action == action_download && opts->item_count == 0) {
        fprintf(stderr, "Rien a telecharger : indiquez les elements\n");
        return -1;
    }
    if (opts->action != action_interactive && opts->action != action_download
        && opts->source == NULL && opts->item_count == 0) {
        fprintf(stderr, "Indiquez un element (-f ou argument)\n");
        return -1;
    }
    return 0;
}
