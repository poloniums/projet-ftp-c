/**
 * @file test_download.c
 * @brief Tests unitaires et d'intégration pour la commande de téléchargement (DOWNLOAD).
 */

#define _POSIX_C_SOURCE 200809L

#include "network.h"
#include "protocol.h"
#include "transfer.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/** @brief Taille maximale interne pour construire les chemins de fichiers de test. */
#define TEST_PATH_MAX 4096

/** @brief Structure regroupant les paramètres d'exécution et le compteur d'échecs. */
typedef struct {
    const char *host;
    uint16_t port;
    const char *password;
    const char *srv_root;
    const char *cli_dir;
    int failures;
} test_ctx_t;

/**
 * @brief Enregistre et affiche le résultat d'un cas de test.
 *
 * @param ctx Contexte global des tests (non NULL).
 * @param passed true si le test a réussi, false sinon.
 * @param label Libellé explicite du cas testé (non NULL).
 * @param detail Détail complémentaire en cas d'échec (peut être NULL).
 */
static void record_result(test_ctx_t *ctx, bool passed, const char *label, const char *detail) {
    if (ctx == NULL || label == NULL) {
        return;
    }

    if (passed) {
        printf("[OK] %s\n", label);
    } else {
        ctx->failures++;
        if (detail != NULL) {
            printf("[ECHEC] %s (%s)\n", label, detail);
        } else {
            printf("[ECHEC] %s\n", label);
        }
    }
}

/**
 * @brief Convertit une chaîne de port TCP en entier non signé 16 bits.
 *
 * @param str Chaîne décimale représentant le port (non NULL).
 * @param out Pointeur recevant le port validé (non NULL).
 * @return 0 en cas de succès, -1 si la chaîne est invalide ou hors bornes [1..65535].
 */
static int parse_port(const char *str, uint16_t *out) {
    if (str == NULL || out == NULL || str[0] == '\0') {
        return -1;
    }

    char *end = NULL;
    errno = 0;
    unsigned long val = strtoul(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || val == 0 || val > 65535ul) {
        return -1;
    }

    *out = (uint16_t)val;
    return 0;
}

/**
 * @brief Envoie une requête cmd_auth et lit l'octet de statut renvoyé par le serveur.
 *
 * @param sockfd Descripteur de socket connectée.
 * @param password Chaîne du mot de passe à transmettre (non NULL).
 * @param status_out Pointeur recevant l'octet de statut (non NULL).
 * @return 0 en cas d'échange complet, -1 en cas d'erreur réseau ou de paramètre.
 */
static int send_auth_request(int sockfd, const char *password, uint8_t *status_out) {
    if (sockfd < 0 || password == NULL || status_out == NULL) {
        return -1;
    }

    size_t pass_len = strlen(password);
    if (pass_len > UINT16_MAX) {
        return -1;
    }

    uint8_t cmd = (uint8_t)cmd_auth;
    uint16_t net_len = htons((uint16_t)pass_len);

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd)) {
        return -1;
    }
    if (net_send_all(sockfd, &net_len, sizeof(net_len)) != (ssize_t)sizeof(net_len)) {
        return -1;
    }
    if (pass_len > 0) {
        if (net_send_all(sockfd, password, pass_len) != (ssize_t)pass_len) {
            return -1;
        }
    }

    if (net_recv_all(sockfd, status_out, sizeof(*status_out)) != (ssize_t)sizeof(*status_out)) {
        return -1;
    }

    return 0;
}

/**
 * @brief Ouvre une nouvelle connexion TCP vers le serveur et s'authentifie.
 *
 * @param ctx Contexte contenant l'hôte, le port et le mot de passe (non NULL).
 * @return Descripteur de socket authentifié, ou -1 en cas d'échec.
 */
static int connect_and_auth(const test_ctx_t *ctx) {
    if (ctx == NULL) {
        return -1;
    }

    int fd = net_client_connect(ctx->host, ctx->port);
    if (fd < 0) {
        return -1;
    }

    uint8_t status = 0xFFu;
    if (send_auth_request(fd, ctx->password, &status) < 0 || status != (uint8_t)status_ok) {
        net_close_socket(&fd);
        return -1;
    }

    return fd;
}

/**
 * @brief Envoie l'en-tête d'une requête cmd_download et lit l'octet de statut initial.
 *
 * @param sockfd Socket authentifiée.
 * @param flags Octet de drapeaux (0 pour fichier régulier non compressé).
 * @param rel_path Chemin relatif demandé sur le serveur (non NULL).
 * @param status_out Pointeur recevant le code de statut du serveur (non NULL).
 * @return 0 si la requête est partie et le statut reçu, -1 en cas d'erreur réseau.
 */
static int send_download_header(int sockfd, uint8_t flags, const char *rel_path, uint8_t *status_out) {
    if (sockfd < 0 || rel_path == NULL || status_out == NULL) {
        return -1;
    }

    size_t path_len = strlen(rel_path);
    if (path_len > UINT16_MAX) {
        return -1;
    }

    uint8_t cmd = (uint8_t)cmd_download;
    uint16_t net_path_len = htons((uint16_t)path_len);

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd)) {
        return -1;
    }
    if (net_send_all(sockfd, &flags, sizeof(flags)) != (ssize_t)sizeof(flags)) {
        return -1;
    }
    if (net_send_all(sockfd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }
    if (path_len > 0) {
        if (net_send_all(sockfd, rel_path, path_len) != (ssize_t)path_len) {
            return -1;
        }
    }

    if (net_recv_all(sockfd, status_out, sizeof(*status_out)) != (ssize_t)sizeof(*status_out)) {
        return -1;
    }

    return 0;
}

/**
 * @brief Exécute une commande cmd_list sur une session ouverte pour vérifier sa synchronisation.
 *
 * Consomme intégralement la réponse de cmd_list afin de laisser le flux TCP propre.
 *
 * @param sockfd Socket authentifiée active.
 * @return true si cmd_list répond status_ok et un flux valide, false sinon.
 */
static bool verify_session_sync_with_list(int sockfd) {
    if (sockfd < 0) {
        return false;
    }

    uint8_t cmd = (uint8_t)cmd_list;
    uint16_t net_path_len = htons(1u);
    const char *path = ".";

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd)) {
        return false;
    }
    if (net_send_all(sockfd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return false;
    }
    if (net_send_all(sockfd, path, 1u) != 1) {
        return false;
    }

    uint8_t status = 0xFFu;
    if (net_recv_all(sockfd, &status, sizeof(status)) != (ssize_t)sizeof(status)) {
        return false;
    }
    if (status != (uint8_t)status_ok) {
        return false;
    }

    uint32_t net_count = 0;
    if (net_recv_all(sockfd, &net_count, sizeof(net_count)) != (ssize_t)sizeof(net_count)) {
        return false;
    }

    uint32_t count = ntohl(net_count);
    for (uint32_t i=0; i<count; ++i) {
        uint8_t entry_type = 0;
        uint64_t net_size = 0;
        uint16_t net_name_len = 0;

        if (net_recv_all(sockfd, &entry_type, sizeof(entry_type)) != (ssize_t)sizeof(entry_type) ||
            net_recv_all(sockfd, &net_size, sizeof(net_size)) != (ssize_t)sizeof(net_size) ||
            net_recv_all(sockfd, &net_name_len, sizeof(net_name_len)) != (ssize_t)sizeof(net_name_len)) {
            return false;
        }

        uint16_t name_len = ntohs(net_name_len);
        if (name_len == 0 || name_len > PROTO_MAX_NAME_LEN) {
            return false;
        }

        char name_buf[PROTO_MAX_NAME_LEN];
        if (net_recv_all(sockfd, name_buf, name_len) != (ssize_t)name_len) {
            return false;
        }
    }

    return true;
}

/**
 * @brief Vérifie qu'aucun octet parasite n'est en attente de lecture sur la socket.
 *
 * @param sockfd Descripteur de socket à sonder.
 * @param timeout_ms Délai d'attente en millisecondes.
 * @return true si aucun octet n'est arrivé dans le délai imparti, false sinon.
 */
static bool verify_no_trailing_bytes(int sockfd, int timeout_ms) {
    struct pollfd pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.fd = sockfd;
    pfd.events = POLLIN;

    int rc = poll(&pfd, 1, timeout_ms);
    if (rc == 0) {
        return true;
    }
    if (rc > 0 && (pfd.revents & (POLLIN | POLLHUP)) != 0) {
        char probe = 0;
        ssize_t n = recv(sockfd, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Compare octet par octet deux fichiers réguliers sur le disque.
 *
 * @param path_a Chemin du premier fichier (non NULL).
 * @param path_b Chemin du second fichier (non NULL).
 * @return true si les deux fichiers ont exactement la même taille et le même contenu, false sinon.
 */
static bool compare_files_exact(const char *path_a, const char *path_b) {
    if (path_a == NULL || path_b == NULL) {
        return false;
    }

    FILE *fa = fopen(path_a, "rb");
    if (fa == NULL) {
        return false;
    }

    FILE *fb = fopen(path_b, "rb");
    if (fb == NULL) {
        fclose(fa);
        return false;
    }

    uint8_t buf_a[8192];
    uint8_t buf_b[8192];
    bool identical = true;

    for (;;) {
        size_t na = fread(buf_a, 1, sizeof(buf_a), fa);
        size_t nb = fread(buf_b, 1, sizeof(buf_b), fb);

        if (na != nb || memcmp(buf_a, buf_b, na) != 0) {
            identical = false;
            break;
        }
        if (na == 0) {
            if (ferror(fa) || ferror(fb)) {
                identical = false;
            }
            break;
        }
    }

    fclose(fb);
    fclose(fa);
    return identical;
}

/**
 * @brief Envoie cmd_quit et ferme proprement la connexion client.
 *
 * @param sockfd Pointeur vers le descripteur de socket à fermer (non NULL).
 */
static void close_session_cleanly(int *sockfd) {
    if (sockfd == NULL || *sockfd < 0) {
        return;
    }

    uint8_t cmd = (uint8_t)cmd_quit;
    uint8_t status = 0xFFu;
    if (net_send_all(*sockfd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd)) {
        (void)net_recv_all(*sockfd, &status, sizeof(status));
    }
    net_close_socket(sockfd);
}

/**
 * @brief Teste le refus d'un mauvais mot de passe puis l'acceptation du bon mot de passe.
 *
 * @param ctx Contexte global des tests (non NULL).
 */
static void test_authentication(test_ctx_t *ctx) {
    int bad_fd = net_client_connect(ctx->host, ctx->port);
    if (bad_fd < 0) {
        record_result(ctx, false, "Authentification : mauvais mot de passe refuse", "connexion impossible");
        return;
    }

    uint8_t status = 0xFFu;
    int rc = send_auth_request(bad_fd, "mauvais_mot_de_passe_xyz", &status);
    bool no_extra = (rc == 0) ? verify_no_trailing_bytes(bad_fd, 50) : false;
    net_close_socket(&bad_fd);

    bool bad_ok = (rc == 0 && status == (uint8_t)status_err_auth && no_extra);
    record_result(ctx, bad_ok,
                  "Authentification : mauvais mot de passe refuse (status_err_auth)",
                  "statut inattendu ou octets parasites");

    int good_fd = net_client_connect(ctx->host, ctx->port);
    if (good_fd < 0) {
        record_result(ctx, false, "Authentification : bon mot de passe accepte", "connexion impossible");
        return;
    }

    status = 0xFFu;
    rc = send_auth_request(good_fd, ctx->password, &status);
    bool good_ok = (rc == 0 && status == (uint8_t)status_ok);
    record_result(ctx, good_ok,
                  "Authentification : bon mot de passe accepte (status_ok)",
                  "echec authentification valide");

    close_session_cleanly(&good_fd);
}

/**
 * @brief Télécharge un fichier nominal, vérifie total_size, l'intégrité et la synchronisation.
 *
 * @param ctx Contexte global des tests (non NULL).
 * @param sockfd Socket authentifiée active.
 * @param filename Nom du fichier dans srv_root (non NULL).
 */
static void test_nominal_single_file(test_ctx_t *ctx, int sockfd, const char *filename) {
    char src_path[TEST_PATH_MAX];
    char dst_path[TEST_PATH_MAX];
    char label[256];

    snprintf(label, sizeof(label), "Download nominal '%s' + synchro session", filename);

    int w_src = snprintf(src_path, sizeof(src_path), "%s/%s", ctx->srv_root, filename);
    int w_dst = snprintf(dst_path, sizeof(dst_path), "%s/dl_%s", ctx->cli_dir, filename);
    if (w_src < 0 || (size_t)w_src >= sizeof(src_path) ||
        w_dst < 0 || (size_t)w_dst >= sizeof(dst_path)) {
        record_result(ctx, false, label, "chemin trop long");
        return;
    }

    struct stat st;
    if (stat(src_path, &st) < 0 || st.st_size < 0) {
        record_result(ctx, false, label, "stat fichier source impossible");
        return;
    }
    uint64_t expected_size = (uint64_t)st.st_size;

    uint8_t status = 0xFFu;
    if (send_download_header(sockfd, 0u, filename, &status) < 0) {
        record_result(ctx, false, label, "erreur reseau envoi requete");
        return;
    }
    if (status != (uint8_t)status_ok) {
        record_result(ctx, false, label, "statut different de status_ok");
        return;
    }

    uint64_t net_total_size = 0;
    if (net_recv_all(sockfd, &net_total_size, sizeof(net_total_size)) != (ssize_t)sizeof(net_total_size)) {
        record_result(ctx, false, label, "lecture total_size echouee");
        return;
    }
    uint64_t total_size = net_ntohll(net_total_size);
    if (total_size != expected_size) {
        record_result(ctx, false, label, "total_size different de la taille reelle");
        return;
    }

    int trf_rc = trf_recv_file(sockfd, dst_path, NULL, NULL);
    if (trf_rc < 0) {
        record_result(ctx, false, label, "trf_recv_file a echoue");
        return;
    }

    if (!compare_files_exact(src_path, dst_path)) {
        record_result(ctx, false, label, "contenu telecharge different de l'original");
        return;
    }

    if (!verify_session_sync_with_list(sockfd)) {
        record_result(ctx, false, label, "session desynchronisee apres download");
        return;
    }

    record_result(ctx, true, label, NULL);
}

/**
 * @brief Exécute un cas d'erreur cmd_download et vérifie statut, absence de flux et synchronisation.
 *
 * @param ctx Contexte global des tests (non NULL).
 * @param sockfd Socket authentifiée active.
 * @param flags Drapeaux envoyés dans cmd_download.
 * @param rel_path Chemin relatif envoyé dans cmd_download (non NULL).
 * @param expected_status Statut protocolaire attendu.
 * @param label Libellé explicite du test (non NULL).
 */
static void test_download_error_case(test_ctx_t *ctx,
                                     int sockfd,
                                     uint8_t flags,
                                     const char *rel_path,
                                     enum proto_status expected_status,
                                     const char *label) {
    uint8_t status = 0xFFu;
    if (send_download_header(sockfd, flags, rel_path, &status) < 0) {
        record_result(ctx, false, label, "erreur reseau envoi requete");
        return;
    }

    if (status != (uint8_t)expected_status) {
        char detail[64];
        snprintf(detail, sizeof(detail), "recu 0x%02x au lieu de 0x%02x",
                 (unsigned int)status, (unsigned int)expected_status);
        record_result(ctx, false, label, detail);
        return;
    }

    if (!verify_no_trailing_bytes(sockfd, 50)) {
        record_result(ctx, false, label, "octets de flux parasites envoyes apres l'erreur");
        return;
    }

    if (!verify_session_sync_with_list(sockfd)) {
        record_result(ctx, false, label, "session desynchronisee apres erreur");
        return;
    }

    record_result(ctx, true, label, NULL);
}

/**
 * @brief Simule une coupure brutale du client en plein téléchargement et vérifie la survie du serveur.
 *
 * @param ctx Contexte global des tests (non NULL).
 */
static void test_abrupt_client_disconnect(test_ctx_t *ctx) {
    const char *label = "Survie serveur apres deconnexion brutale en plein download";

    int fd1 = connect_and_auth(ctx);
    if (fd1 < 0) {
        record_result(ctx, false, label, "connexion initiale impossible");
        return;
    }

    uint8_t status = 0xFFu;
    if (send_download_header(fd1, 0u, "file_3mb.bin", &status) < 0 ||
        status != (uint8_t)status_ok) {
        net_close_socket(&fd1);
        record_result(ctx, false, label, "demarrage download 3 Mo echoue");
        return;
    }

    uint64_t net_total_size = 0;
    if (net_recv_all(fd1, &net_total_size, sizeof(net_total_size)) != (ssize_t)sizeof(net_total_size)) {
        net_close_socket(&fd1);
        record_result(ctx, false, label, "lecture total_size interrompue");
        return;
    }

    /* Lire uniquement l'en-tête du premier chunk puis couper brutalement la socket */
    uint8_t partial_hdr[PROTO_CHUNK_HEADER_LEN];
    if (net_recv_all(fd1, partial_hdr, sizeof(partial_hdr)) != (ssize_t)sizeof(partial_hdr)) {
        net_close_socket(&fd1);
        record_result(ctx, false, label, "lecture en-tete premier chunk echouee");
        return;
    }

    net_close_socket(&fd1);

    /* Vérifier que le serveur a survécu à SIGPIPE/EPIPE et accepte une nouvelle session */
    int fd2 = connect_and_auth(ctx);
    if (fd2 < 0) {
        record_result(ctx, false, label, "serveur inaccessible apres deconnexion brutale");
        return;
    }

    bool alive = verify_session_sync_with_list(fd2);
    close_session_cleanly(&fd2);

    record_result(ctx, alive, label, "serveur ne repond plus aux commandes suivantes");
}

/**
 * @brief Point d'entrée de la suite de tests d'intégration de cmd_download.
 *
 * @param argc Nombre d'arguments en ligne de commande (attendu : 6).
 * @param argv Tableau d'arguments : <hote> <port> <mot_de_passe> <racine_serveur> <dossier_client>.
 * @return 0 si tous les tests passent, 1 sinon.
 */
int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "Usage : %s <hote> <port> <mot_de_passe> <racine_serveur> <dossier_client>\n",
                (argc > 0 && argv[0] != NULL) ? argv[0] : "test_download");
        return 1;
    }

    uint16_t port = 0;
    if (parse_port(argv[2], &port) < 0) {
        fprintf(stderr, "[ERREUR] Port invalide : %s\n", argv[2]);
        return 1;
    }

    test_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.host = argv[1];
    ctx.port = port;
    ctx.password = argv[3];
    ctx.srv_root = argv[4];
    ctx.cli_dir = argv[5];
    ctx.failures = 0;

    /* 1. Tests d'authentification */
    test_authentication(&ctx);

    /* 2. Session unique pour les 5 downloads nominaux et tous les cas d'erreur */
    int session_fd = connect_and_auth(&ctx);
    if (session_fd < 0) {
        record_result(&ctx, false, "Ouverture session principale authentifiee", "echec connexion/auth");
        return 1;
    }

    const char *files[] = {
        "file_0.bin",
        "file_1.bin",
        "file_16384.bin",
        "file_40000.bin",
        "file_3mb.bin"
    };
    size_t num_files = sizeof(files) / sizeof(files[0]);

    for (size_t i=0; i<num_files; ++i) {
        test_nominal_single_file(&ctx, session_fd, files[i]);
    }

    /* 3. Cas d'erreur sur la même session avec vérification de synchronisation */
    test_download_error_case(&ctx, session_fd, 0u, "fichier_inexistant_404.bin",
                             status_err_noent,
                             "Erreur chemin inexistant -> status_err_noent + synchro");

    test_download_error_case(&ctx, session_fd, 0u, "../fichier_hors_racine",
                             status_err_perm,
                             "Erreur traversee '../fichier_hors_racine' -> status_err_perm + synchro");

    test_download_error_case(&ctx, session_fd, 0u, "/etc/passwd",
                             status_err_perm,
                             "Erreur chemin absolu '/etc/passwd' -> status_err_perm + synchro");

    test_download_error_case(&ctx, session_fd, 0u, "sous_dossier",
                             status_err_io,
                             "Erreur cible dossier 'sous_dossier' -> status_err_io + synchro");

    test_download_error_case(&ctx, session_fd, 1u, "file_1.bin",
                             status_err_io,
                             "Erreur drapeau non supporte flags=1 -> status_err_io + synchro");

    close_session_cleanly(&session_fd);

    /* 4. Test de résilience face à une coupure brutale pendant le transfert */
    test_abrupt_client_disconnect(&ctx);

    if (ctx.failures > 0) {
        fprintf(stderr, "[RESUME] %d test(s) en echec.\n", ctx.failures);
        return 1;
    }

    printf("[RESUME] Tous les tests cmd_download ont reussi.\n");
    return 0;
}