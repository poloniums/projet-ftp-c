#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include "client.h"
#include "network.h"
#include "protocol.h"
#include "transfer.h"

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

#define EXIT_CONNECT 2
#define EXIT_ITEM 3
#define EXIT_UNSUPPORTED 4
#define EXIT_TRANSFER 5

typedef int (*item_fn_t)(int sock, const char *path);

static const char *status_text(int status) {
    switch (status) {
    case status_err_auth:
        return "authentification refusee";
    case status_err_io:
        return "erreur cote serveur";
    case status_err_noent:
        return "element introuvable";
    case status_err_perm:
        return "droits insuffisants ou chemin interdit";
    default:
        return "erreur inconnue";
    }
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');

    return slash != NULL ? slash + 1 : path;
}

static int send_path_request(int sock, uint8_t cmd, const char *path) {
    size_t path_len;
    uint8_t flags = 0;
    uint16_t net_len;
    uint8_t status;

    if (path == NULL) {
        return -1;
    }
    path_len = strlen(path);
    if (path_len == 0 || path_len > PROTO_MAX_PATH_LEN) {
        fprintf(stderr, "Chemin invalide : %s\n", path);
        return -1;
    }
    net_len = htons((uint16_t)path_len);
    if (net_send_all(sock, &cmd, 1) != 1
        || net_send_all(sock, &flags, 1) != 1
        || net_send_all(sock, &net_len, sizeof(net_len))
               != (ssize_t)sizeof(net_len)
        || net_send_all(sock, path, path_len) != (ssize_t)path_len
        || net_recv_all(sock, &status, 1) != 1) {
        fprintf(stderr, "Echange avec le serveur interrompu\n");
        return -1;
    }
    return status;
}

static int remove_one(int sock, const char *path) {
    int status = send_request(sock, cmd_remove, path, PROTO_MAX_PATH_LEN);

    if (status < 0) {
        return EXIT_TRANSFER;
    }
    if (status != status_ok) {
        fprintf(stderr, "Suppression de %s refusee : %s\n", path,
                status_text(status));
        return EXIT_ITEM;
    }
    printf("Supprime : %s\n", path);
    return 0;
}

static int upload_one(int sock, const char *local_path) {
    struct stat st;
    const char *name;
    uint8_t final_status;
    int status;
    int rc;

    if (stat(local_path, &st) != 0 || access(local_path, R_OK) != 0) {
        fprintf(stderr, "%s : %s\n", local_path, strerror(errno));
        return EXIT_ITEM;
    }
    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "%s : les dossiers ne sont pas encore supportes\n",
                local_path);
        return EXIT_UNSUPPORTED;
    }
    name = base_name(local_path);
    status = send_path_request(sock, cmd_upload, name);
    if (status < 0) {
        return EXIT_TRANSFER;
    }
    if (status != status_ok) {
        fprintf(stderr, "Envoi de %s refuse : %s\n", name, status_text(status));
        return EXIT_ITEM;
    }
    rc = trf_send_file(sock, local_path, false, NULL, NULL);
    if (rc < 0) {
        fprintf(stderr, "Envoi de %s interrompu : %s\n", name, strerror(-rc));
        return EXIT_TRANSFER;
    }
    if (net_recv_all(sock, &final_status, 1) != 1 || final_status != status_ok) {
        fprintf(stderr, "Le serveur n'a pas valide l'envoi de %s\n", name);
        return EXIT_TRANSFER;
    }
    printf("Envoye : %s (%lld octets)\n", name, (long long)st.st_size);
    return 0;
}

static int download_one(int sock, const char *item, const char *dest_dir) {
    char dest[PROTO_MAX_PATH_LEN + 256];
    const char *name = base_name(item);
    uint64_t net_total;
    uint64_t total_size;
    int status;
    int len;
    int rc;

    len = snprintf(dest, sizeof(dest), "%s/%s", dest_dir, name);
    if (*name == '\0' || len < 0 || (size_t)len >= sizeof(dest)) {
        fprintf(stderr, "Element invalide : %s\n", item);
        return EXIT_ITEM;
    }
    status = send_path_request(sock, cmd_download, item);
    if (status < 0) {
        return EXIT_TRANSFER;
    }
    if (status != status_ok) {
        fprintf(stderr, "Telechargement de %s refuse : %s\n", item,
                status_text(status));
        return EXIT_ITEM;
    }
    if (net_recv_all(sock, &net_total, sizeof(net_total))
        != (ssize_t)sizeof(net_total)) {
        fprintf(stderr, "Taille du fichier non recue\n");
        return EXIT_TRANSFER;
    }
    total_size = net_ntohll(net_total);
    rc = trf_recv_file(sock, dest, NULL, NULL);
    if (rc < 0) {
        fprintf(stderr, "Reception de %s impossible : %s\n", item,
                strerror(-rc));
        return EXIT_TRANSFER;
    }
    printf("Telecharge : %s (%llu octets)\n", dest,
           (unsigned long long)total_size);
    return 0;
}

static int run_items(int sock, const cli_options_t *opts, item_fn_t fn) {
    int ret = 0;
    int rc;

    if (opts->source != NULL) {
        rc = fn(sock, opts->source);
        if (rc != 0) {
            ret = rc;
        }
        if (rc == EXIT_TRANSFER) {
            return ret;
        }
    }
    for (int i=0; i<opts->item_count; ++i) {
        rc = fn(sock, opts->items[i]);
        if (rc != 0) {
            ret = rc;
            if (rc == EXIT_TRANSFER) {
                break;
            }
        }
    }
    return ret;
}

static int run_download(int sock, const cli_options_t *opts) {
    const char *dest_dir = opts->source != NULL ? opts->source : ".";
    int ret = 0;
    int rc;

    for (int i=0; i<opts->item_count; ++i) {
        rc = download_one(sock, opts->items[i], dest_dir);
        if (rc != 0) {
            ret = rc;
            if (rc == EXIT_TRANSFER) {
                break;
            }
        }
    }
    return ret;
}

int cli_run_batch(const cli_options_t *opts) {
    int sock;
    int ret;

    if (opts == NULL) {
        return 1;
    }
    if (opts->compress && opts->action == action_upload) {
        fprintf(stderr, "Compression -z pas encore supportee\n");
        return EXIT_UNSUPPORTED;
    }
    sock = cli_connect(opts);
    if (sock < 0) {
        return EXIT_CONNECT;
    }
    switch (opts->action) {
    case action_remove:
        ret = run_items(sock, opts, remove_one);
        break;
    case action_upload:
        ret = run_items(sock, opts, upload_one);
        break;
    case action_download:
        ret = run_download(sock, opts);
        break;
    default:
        ret = 1;
        break;
    }
    if (ret != EXIT_TRANSFER) {
        send_quit(sock);
    }
    net_close_socket(&sock);
    return ret;
}

#define CLI_MAX_ENTRIES 100000u

void cli_free_entries(cli_entry_t *entries, uint32_t count) {
    if (entries == NULL) {
        return;
    }
    for (uint32_t i=0; i<count; ++i) {
        free(entries[i].name);
    }
    free(entries);
}

void cli_disconnect(int *sock) {
    if (sock == NULL || *sock < 0) {
        return;
    }
    send_quit(*sock);
    net_close_socket(sock);
}

int cli_list(int sock, const char *path, cli_entry_t **entries,
             uint32_t *count) {
    uint8_t cmd = cmd_list;
    uint8_t status;
    uint16_t net_len;
    uint32_t net_count;
    uint32_t total;
    size_t path_len;
    cli_entry_t *list;

    if (path == NULL || entries == NULL || count == NULL) {
        return -1;
    }
    *entries = NULL;
    *count = 0;
    path_len = strlen(path);
    if (path_len > PROTO_MAX_PATH_LEN) {
        return -1;
    }
    net_len = htons((uint16_t)path_len);
    if (net_send_all(sock, &cmd, 1) != 1
        || net_send_all(sock, &net_len, sizeof(net_len))
               != (ssize_t)sizeof(net_len)
        || (path_len > 0
            && net_send_all(sock, path, path_len) != (ssize_t)path_len)
        || net_recv_all(sock, &status, 1) != 1) {
        return -1;
    }
    if (status != status_ok) {
        return status;
    }
    if (net_recv_all(sock, &net_count, sizeof(net_count))
        != (ssize_t)sizeof(net_count)) {
        return -1;
    }
    total = ntohl(net_count);
    if (total > CLI_MAX_ENTRIES) {
        return -1;
    }
    if (total == 0) {
        return 0;
    }
    list = calloc(total, sizeof(*list));
    if (list == NULL) {
        return -1;
    }
    for (uint32_t i=0; i<total; ++i) {
        uint64_t net_size;
        uint16_t net_name_len;
        uint16_t name_len;

        if (net_recv_all(sock, &list[i].type, 1) != 1
            || net_recv_all(sock, &net_size, sizeof(net_size))
                   != (ssize_t)sizeof(net_size)
            || net_recv_all(sock, &net_name_len, sizeof(net_name_len))
                   != (ssize_t)sizeof(net_name_len)) {
            cli_free_entries(list, total);
            return -1;
        }
        list[i].size = net_ntohll(net_size);
        name_len = ntohs(net_name_len);
        if (name_len == 0 || name_len > PROTO_MAX_NAME_LEN) {
            cli_free_entries(list, total);
            return -1;
        }
        list[i].name = malloc((size_t)name_len + 1);
        if (list[i].name == NULL
            || net_recv_all(sock, list[i].name, name_len)
                   != (ssize_t)name_len) {
            cli_free_entries(list, total);
            return -1;
        }
        list[i].name[name_len] = '\0';
    }
    *entries = list;
    *count = total;
    return 0;
}
