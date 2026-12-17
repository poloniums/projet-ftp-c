/**
 * @file server_main.c
 * @brief Point d'entrée du serveur FTP et analyse des arguments en ligne de commande.
 */

#define _XOPEN_SOURCE 700

#include "network.h"
#include "protocol.h"
#include "server.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/**
 * @brief Initialise une structure srv_config_t avec les valeurs par défaut.
 *
 * @param cfg Pointeur vers la structure à initialiser (non NULL).
 */
void srv_config_init(srv_config_t *cfg) {
    if (cfg == NULL) {
        return;
    }

    cfg->port = NET_DEFAULT_PORT;
    cfg->password = NULL;
    cfg->root = NULL;
    cfg->multi = false;
}

/**
 * @brief Libère les ressources allouées dans une structure srv_config_t.
 *
 * @param cfg Pointeur vers la structure à nettoyer (peut être NULL).
 */
void srv_config_free(srv_config_t *cfg) {
    if (cfg == NULL) {
        return;
    }

    if (cfg->password != NULL) {
        /* Effacement en mémoire avant libération par hygiène de sécurité */
        memset(cfg->password, 0, strlen(cfg->password));
        free(cfg->password);
        cfg->password = NULL;
    }

    free(cfg->root);
    cfg->root = NULL;
    cfg->port = 0;
    cfg->multi = false;
}

/**
 * @brief Duplique une chaîne de caractères (équivalent portable de strdup).
 *
 * @param src Chaîne source terminée par '\0' (non NULL).
 * @return Pointeur vers la copie allouée, ou NULL en cas d'échec.
 */
static char *dup_string(const char *src) {
    if (src == NULL) {
        return NULL;
    }

    size_t len = strlen(src) + 1;
    char *copy = malloc(len);
    if (copy == NULL) {
        return NULL;
    }

    memcpy(copy, src, len);
    return copy;
}

/**
 * @brief Affiche l'aide et la syntaxe d'utilisation du serveur.
 *
 * @param out Flux de sortie (stdout pour --help, stderr sur erreur).
 * @param prog_name Nom de l'exécutable (argv[0]).
 */
static void print_usage(FILE *out, const char *prog_name) {
    fprintf(out,
            "Usage : %s -p <mot_de_passe> -r <repertoire_racine> [OPTIONS]\n"
            "\n"
            "Options obligatoires :\n"
            "  -p, --password <mdp>   Mot de passe d'authentification (1 a %d octets)\n"
            "  -r, --root <chemin>    Repertoire racine expose par le serveur\n"
            "\n"
            "Options facultatives :\n"
            "  -P, --port <port>      Port d'ecoute TCP (1 a 65535, defaut : %d)\n"
            "  -m, --multi            Active le mode multi-clients\n"
            "  -h, --help             Affiche cette aide et quitte\n",
            prog_name, PROTO_MAX_PASS_LEN, NET_DEFAULT_PORT);
}

/**
 * @brief Parse et valide un numéro de port TCP à partir d'une chaîne.
 *
 * @param arg Chaîne représentant le port.
 * @param port_out Pointeur recevant le port validé (non NULL).
 * @return 0 en cas de succès, -1 si la chaîne est invalide ou hors bornes.
 */
static int parse_port(const char *arg, uint16_t *port_out) {
    if (arg == NULL || arg[0] == '\0' || port_out == NULL) {
        return -1;
    }

    /* Refuser les espaces initiaux ou signes (+/-) acceptés par strtol */
    if (arg[0] < '0' || arg[0] > '9') {
        return -1;
    }

    errno = 0;
    char *endptr = NULL;
    long val = strtol(arg, &endptr, 10);

    if (errno == ERANGE || endptr == arg || *endptr != '\0') {
        return -1;
    }

    if (val < 1 || val > 65535) {
        return -1;
    }

    *port_out = (uint16_t)val;
    return 0;
}

/**
 * @brief Valide l'existence d'un répertoire et résout son chemin canonique.
 *
 * @param path Chemin fourni par l'utilisateur.
 * @param canonical_out Pointeur recevant la chaîne allouée par realpath().
 * @return 0 en cas de succès, -1 sinon.
 */
static int validate_and_resolve_root(const char *path, char **canonical_out) {
    if (path == NULL || path[0] == '\0' || canonical_out == NULL) {
        return -1;
    }

    struct stat st;
    if (stat(path, &st) < 0) {
        fprintf(stderr, "Erreur : impossible d'acceder au repertoire '%s' (%s).\n",
                path, strerror(errno));
        return -1;
    }

    if (!S_ISDIR(st.st_mode)) {
        fprintf(stderr, "Erreur : '%s' n'est pas un repertoire.\n", path);
        return -1;
    }

    /* En POSIX.1-2008, realpath(path, NULL) alloue dynamiquement la taille exacte */
    char *resolved = realpath(path, NULL);
    if (resolved == NULL) {
        fprintf(stderr, "Erreur : resolution canonique impossible pour '%s' (%s).\n",
                path, strerror(errno));
        return -1;
    }

    *canonical_out = resolved;
    return 0;
}

/**
 * @brief Analyse les arguments de la ligne de commande et remplit cfg.
 *
 * @param argc Nombre d'arguments.
 * @param argv Tableau des arguments.
 * @param cfg Configuration à remplir (doit être initialisée).
 * @return 0 si succès, 1 si --help a été demandé, -1 en cas d'erreur.
 */
static int parse_args(int argc, char *argv[], srv_config_t *cfg) {
    if (argv == NULL || argv[0] == NULL) {
       return -1;
    }

    static const struct option long_opts[] = {
        { "help",     no_argument,       NULL, 'h' },
        { "port",     required_argument, NULL, 'P' },
        { "password", required_argument, NULL, 'p' },
        { "root",     required_argument, NULL, 'r' },
        { "multi",    no_argument,       NULL, 'm' },
        { NULL,       0,                 NULL, 0   }
    };

    const char *raw_root = NULL;
    int opt = 0;

    while ((opt = getopt_long(argc, argv, "hP:p:r:m", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'h':
                print_usage(stdout, argv[0]);
                return 1;

            case 'P':
                if (optarg == NULL) {
                    return -1;
                }
                if (parse_port(optarg, &cfg->port) < 0) {
                    fprintf(stderr, "Erreur : port invalide '%s' (attendu : 1 a 65535).\n",
                            optarg);
                    return -1;
                }
                break;

            case 'p': {
                if (optarg == NULL) {
                    return -1;
            }
                size_t pass_len = strlen(optarg);
                if (pass_len == 0 || pass_len > PROTO_MAX_PASS_LEN) {
                    fprintf(stderr,
                            "Erreur : le mot de passe doit faire entre 1 et %d octets.\n",
                            PROTO_MAX_PASS_LEN);
                    return -1;
                }
                /* Si -p est passé deux fois, on libère l'ancienne valeur */
                if (cfg->password != NULL) {
                    memset(cfg->password, 0, strlen(cfg->password));
                    free(cfg->password);
                    cfg->password = NULL;
                }
                cfg->password = dup_string(optarg);
                if (cfg->password == NULL) {
                    perror("malloc");
                    return -1;
                }
                break;
            }

            case 'r':
                raw_root = optarg;
                break;

            case 'm':
                cfg->multi = true;
                break;

            case '?':
            default:
                /* getopt_long affiche déjà le message d'erreur précis sur stderr */
                return -1;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "Erreur : argument positionnel inattendu '%s'.\n", argv[optind]);
        return -1;
    }

    if (cfg->password == NULL) {
        fprintf(stderr, "Erreur : l'option -p / --password est obligatoire.\n");
        return -1;
    }

    if (raw_root == NULL) {
        fprintf(stderr, "Erreur : l'option -r / --root est obligatoire.\n");
        return -1;
    }

    if (validate_and_resolve_root(raw_root, &cfg->root) < 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief Point d'entrée principal du serveur FTP.
 *
 * @param argc Nombre d'arguments.
 * @param argv Tableau des arguments.
 * @return EXIT_SUCCESS en cas d'arrêt propre, EXIT_FAILURE en cas d'erreur.
 */
int main(int argc, char *argv[]) {
    srv_config_t cfg;
    srv_config_init(&cfg);

    int parse_res = parse_args(argc, argv, &cfg);
    if (parse_res != 0) {
        srv_config_free(&cfg);
        if (parse_res > 0) {
            return EXIT_SUCCESS;
        }
        print_usage(stderr, argv[0]);
        return EXIT_FAILURE;
    }

    int run_res = srv_run(&cfg);
    srv_config_free(&cfg);

    return (run_res == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}