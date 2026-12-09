#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "client.h"
#include "network.h"
#include "protocol.h"

void cli_print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s -s serveur [options] [elements...]\n"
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

static int read_password(char *buf, size_t size) {
    struct termios old_term;
    struct termios new_term;
    int is_tty = isatty(STDIN_FILENO);
    char *line;

    if (is_tty) {
        if (tcgetattr(STDIN_FILENO, &old_term) != 0) {
            return -1;
        }
        new_term = old_term;
        new_term.c_lflag &= ~(tcflag_t)ECHO;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &new_term) != 0) {
            return -1;
        }
    }
    fputs("Mot de passe : ", stderr);
    line = fgets(buf, (int)size, stdin);
    if (is_tty) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &old_term);
        fputc('\n', stderr);
    }
    if (line == NULL) {
        return -1;
    }
    buf[strcspn(buf, "\n")] = '\0';
    return 0;
}

static int send_request(int sock, uint8_t cmd, const char *text,
                        size_t max_len) {
    size_t text_len;
    uint16_t net_len;
    uint8_t status;

    if (text == NULL) {
        return -1;
    }
    text_len = strlen(text);
    if (text_len == 0 || text_len > max_len) {
        fprintf(stderr, "Longueur invalide (1 a %zu octets)\n", max_len);
        return -1;
    }
    net_len = htons((uint16_t)text_len);
    if (net_send_all(sock, &cmd, 1) != 1
        || net_send_all(sock, &net_len, sizeof(net_len))
               != (ssize_t)sizeof(net_len)
        || net_send_all(sock, text, text_len) != (ssize_t)text_len
        || net_recv_all(sock, &status, 1) != 1) {
        fprintf(stderr, "Echange avec le serveur interrompu\n");
        return -1;
    }
    return status;
}

static void send_quit(int sock) {
    uint8_t cmd = cmd_quit;
    uint8_t status;

    if (net_send_all(sock, &cmd, 1) == 1) {
        (void)net_recv_all(sock, &status, 1);
    }
}

int cli_connect(const cli_options_t *opts) {
    char password[PROTO_MAX_PASS_LEN + 2];
    const char *pass;
    int sock;
    int status;

    if (opts == NULL || opts->server == NULL) {
        return -1;
    }
    pass = opts->password;
    if (pass == NULL) {
        if (read_password(password, sizeof(password)) != 0) {
            fprintf(stderr, "Lecture du mot de passe impossible\n");
            return -1;
        }
        pass = password;
    }
    sock = net_client_connect(opts->server, opts->port);
    if (sock < 0) {
        perror("Connexion au serveur");
        return -1;
    }
    status = send_request(sock, cmd_auth, pass, PROTO_MAX_PASS_LEN);
    if (status != status_ok) {
        if (status == status_err_auth) {
            fprintf(stderr, "Mot de passe refuse\n");
        } else {
            fprintf(stderr, "Authentification impossible\n");
        }
        net_close_socket(&sock);
        return -1;
    }
    return sock;
}

int cli_run_batch(const cli_options_t *opts) {
    const char *path;
    int sock;
    int status;
    int ret = 0;

    if (opts == NULL) {
        return 1;
    }
    sock = cli_connect(opts);
    if (sock < 0) {
        return 2;
    }
    switch (opts->action) {
    case action_remove:
        path = opts->source != NULL ? opts->source : opts->items[0];
        status = send_request(sock, cmd_remove, path, PROTO_MAX_PATH_LEN);
        if (status != status_ok) {
            fprintf(stderr, "Suppression refusee (statut %d)\n", status);
            ret = 3;
        }
        break;
    case action_upload:
    case action_download:
        fprintf(stderr, "Transfert pas encore branche\n");
        ret = 4;
        break;
    default:
        ret = 1;
        break;
    }
    send_quit(sock);
    net_close_socket(&sock);
    return ret;
}
