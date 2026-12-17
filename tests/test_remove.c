/**
 * @file test_remove.c
 * @brief Tests unitaires et d'intégration pour la commande de suppression (REMOVE).
 */

#define _POSIX_C_SOURCE 200809L

#include "network.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/** @brief Macro d'assertion de test affichant la ligne et la raison en cas d'échec. */
#define TEST_ASSERT(cond, msg)                                                      \
    do {                                                                            \
        if (!(cond)) {                                                              \
            fprintf(stderr, "[ECHEC] %s:%d : %s\n", __FILE__, __LINE__, (msg));     \
            return -1;                                                              \
        }                                                                           \
    } while (0)

/**
 * @brief Vérifie si une entrée existe sur le disque sans suivre les liens symboliques.
 *
 * @param path Chemin complet sur le système de fichiers (non NULL).
 * @return true si lstat() réussit, false sinon.
 */
static bool path_exists_lstat(const char *path) {
    if (path == NULL) {
       return -1;
    }
    struct stat st;
    return lstat(path, &st) == 0;
}

/**
 * @brief Envoie la requête d'authentification et vérifie la réponse status_ok.
 *
 * @param sockfd Descripteur de socket connecté au serveur.
 * @param password Mot de passe en clair (non NULL).
 * @return 0 en cas de succès, -1 sinon.
 */
static int client_auth(int sockfd, const char *password) {
    if (password == NULL) {
       return -1;
    }
    uint8_t cmd = (uint8_t)cmd_auth;
    uint16_t pass_len = (uint16_t)strlen(password);
    uint16_t net_len = htons(pass_len);

    TEST_ASSERT(net_send_all(sockfd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd),
                "envoi cmd_auth");
    TEST_ASSERT(net_send_all(sockfd, &net_len, sizeof(net_len)) == (ssize_t)sizeof(net_len),
                "envoi longueur mot de passe");
    TEST_ASSERT(net_send_all(sockfd, password, pass_len) == (ssize_t)pass_len,
                "envoi mot de passe");

    uint8_t status = 0xFF;
    TEST_ASSERT(net_recv_all(sockfd, &status, sizeof(status)) == (ssize_t)sizeof(status),
                "reception statut auth");
    TEST_ASSERT(status == (uint8_t)status_ok, "authentification refusee");
    return 0;
}

/**
 * @brief Envoie une requête cmd_remove et lit l'octet de statut renvoyé par le serveur.
 *
 * @param sockfd Descripteur de socket connecté et authentifié.
 * @param rel_path Chemin relatif à supprimer (non NULL).
 * @param status_out Pointeur recevant le code de statut (non NULL).
 * @return 0 si l'échange réseau s'est déroulé normalement, -1 en cas d'erreur socket.
 */
static int client_send_remove(int sockfd, const char *rel_path, uint8_t *status_out) {
    if (rel_path == NULL || status_out == NULL) {
       return -1;
    }
    uint8_t cmd = (uint8_t)cmd_remove;
    size_t len = strlen(rel_path);
    TEST_ASSERT(len <= UINT16_MAX, "chemin trop long pour uint16_t");

    uint16_t net_len = htons((uint16_t)len);

    TEST_ASSERT(net_send_all(sockfd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd),
                "envoi cmd_remove");
    TEST_ASSERT(net_send_all(sockfd, &net_len, sizeof(net_len)) == (ssize_t)sizeof(net_len),
                "envoi path_len");
    if (len > 0) {
        TEST_ASSERT(net_send_all(sockfd, rel_path, len) == (ssize_t)len,
                    "envoi rel_path");
    }

    TEST_ASSERT(net_recv_all(sockfd, status_out, sizeof(*status_out)) == (ssize_t)sizeof(*status_out),
                "reception statut remove");
    return 0;
}

/**
 * @brief Envoie cmd_list sur la racine pour vérifier que le flux TCP reste synchronisé.
 *
 * @param sockfd Descripteur de socket connecté et authentifié.
 * @return 0 si la réponse status_ok et le compteur sont lus sans erreur, -1 sinon.
 */
static int client_verify_sync_with_list(int sockfd) {
    uint8_t cmd = (uint8_t)cmd_list;
    uint16_t net_len = htons(0);

    TEST_ASSERT(net_send_all(sockfd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd),
                "envoi cmd_list apres remove");
    TEST_ASSERT(net_send_all(sockfd, &net_len, sizeof(net_len)) == (ssize_t)sizeof(net_len),
                "envoi path_len=0 pour list");

    uint8_t status = 0xFF;
    TEST_ASSERT(net_recv_all(sockfd, &status, sizeof(status)) == (ssize_t)sizeof(status),
                "reception statut list");
    TEST_ASSERT(status == (uint8_t)status_ok, "cmd_list doit repondre status_ok");

    uint32_t net_count = 0;
    TEST_ASSERT(net_recv_all(sockfd, &net_count, sizeof(net_count)) == (ssize_t)sizeof(net_count),
                "reception count list");

    uint32_t count = ntohl(net_count);
    for (uint32_t i=0; i<count; ++i) {
        uint8_t type = 0;
        uint64_t net_size = 0;
        uint16_t net_name_len = 0;
        char name_buf[PROTO_MAX_NAME_LEN + 1];

        TEST_ASSERT(net_recv_all(sockfd, &type, sizeof(type)) == (ssize_t)sizeof(type),
                    "lecture type entree");
        TEST_ASSERT(net_recv_all(sockfd, &net_size, sizeof(net_size)) == (ssize_t)sizeof(net_size),
                    "lecture taille entree");
        TEST_ASSERT(net_recv_all(sockfd, &net_name_len, sizeof(net_name_len)) == (ssize_t)sizeof(net_name_len),
                    "lecture longueur nom entree");

        uint16_t name_len = ntohs(net_name_len);
        TEST_ASSERT(name_len > 0 && name_len <= PROTO_MAX_NAME_LEN, "longueur nom invalide");
        TEST_ASSERT(net_recv_all(sockfd, name_buf, name_len) == (ssize_t)name_len,
                    "lecture nom entree");
    }

    return 0;
}

/**
 * @brief Envoie cmd_quit et vérifie l'acquittement status_ok du serveur.
 *
 * @param sockfd Descripteur de socket connecté.
 * @return 0 en cas de succès, -1 sinon.
 */
static int client_quit(int sockfd) {
    uint8_t cmd = (uint8_t)cmd_quit;
    uint8_t status = 0xFF;

    TEST_ASSERT(net_send_all(sockfd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd),
                "envoi cmd_quit");
    TEST_ASSERT(net_recv_all(sockfd, &status, sizeof(status)) == (ssize_t)sizeof(status),
                "reception statut quit");
    TEST_ASSERT(status == (uint8_t)status_ok, "quit doit repondre status_ok");
    return 0;
}

/**
 * @brief Exécute la batterie complète des tests fonctionnels et de sécurité sur cmd_remove.
 *
 * Usage : ./test_remove <port> <password> <root_dir> <outside_dir>
 *
 * @param argc Nombre d'arguments.
 * @param argv Tableau des arguments.
 * @return EXIT_SUCCESS si tous les tests passent, EXIT_FAILURE sinon.
 */
int main(int argc, char *argv[]) {
    char *endptr = NULL;
    errno = 0;
    unsigned long port_val = strtoul(argv[1], &endptr, 10);
    if (errno != 0 || endptr == argv[1] || *endptr != '\0' || port_val == 0 || port_val > 65535) {
        return EXIT_FAILURE;
    }
    if (argc != 5) {
        fprintf(stderr, "Usage : %s <port> <password> <root_dir> <outside_dir>\n", argv[0]);
        return EXIT_FAILURE;
    }

    uint16_t port = (uint16_t)strtoul(argv[1], NULL, 10);
    const char *password = argv[2];
    const char *root_dir = argv[3];
    const char *outside_dir = argv[4];

    int sockfd = net_client_connect("127.0.0.1", port);
    if (sockfd < 0) {
        perror("net_client_connect");
        return EXIT_FAILURE;
    }

    int rc = -1;
    uint8_t st = 0xFF;
    char check_path[4096];

    if (client_auth(sockfd, password) < 0) {
        goto cleanup;
    }

    /* 1. Suppression d'un fichier simple */
    if (client_send_remove(sockfd, "fichier.txt", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_ok, "1. suppression fichier simple -> status_ok");
    snprintf(check_path, sizeof(check_path), "%s/fichier.txt", root_dir);
    TEST_ASSERT(!path_exists_lstat(check_path), "1. fichier.txt doit avoir disparu");
    printf("[OK] Test 1 : suppression d'un fichier simple.\n");

    /* 2. Suppression d'un dossier non vide */
    if (client_send_remove(sockfd, "dossier_plat", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_ok, "2. suppression dossier non vide -> status_ok");
    snprintf(check_path, sizeof(check_path), "%s/dossier_plat", root_dir);
    TEST_ASSERT(!path_exists_lstat(check_path), "2. dossier_plat doit avoir disparu");
    printf("[OK] Test 2 : suppression d'un dossier non vide.\n");

    /* 3. Suppression d'un dossier imbriqué sur plusieurs niveaux */
    if (client_send_remove(sockfd, "arbre", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_ok, "3. suppression dossier imbrique -> status_ok");
    snprintf(check_path, sizeof(check_path), "%s/arbre", root_dir);
    TEST_ASSERT(!path_exists_lstat(check_path), "3. arbre doit avoir disparu");
    printf("[OK] Test 3 : suppression d'une arborescence imbriquee.\n");

    /* 4. Chemin inexistant -> status_err_noent */
    if (client_send_remove(sockfd, "introuvable.bin", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_err_noent, "4. chemin inexistant -> status_err_noent");
    printf("[OK] Test 4 : chemin inexistant renvoie status_err_noent.\n");

    /* 5. Tentatives d'évasion / racine : ".", "../x", "/etc/passwd" -> status_err_perm */
    if (client_send_remove(sockfd, ".", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_err_perm, "5a. '.' doit renvoyer status_err_perm");
    TEST_ASSERT(path_exists_lstat(root_dir), "5a. la racine ne doit pas etre supprimee");

    if (client_send_remove(sockfd, "../externe_piege.txt", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_err_perm, "5b. '../x' doit renvoyer status_err_perm");
    snprintf(check_path, sizeof(check_path), "%s/externe_piege.txt", outside_dir);
    TEST_ASSERT(path_exists_lstat(check_path), "5b. le fichier externe via ../ ne doit pas etre supprime");

    if (client_send_remove(sockfd, "/etc/passwd", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_err_perm, "5c. '/etc/passwd' doit renvoyer status_err_perm");
    TEST_ASSERT(path_exists_lstat("/etc/passwd"), "5c. /etc/passwd doit toujours exister");
    printf("[OK] Test 5 : blocage de '.', '../x' et '/etc/passwd' (status_err_perm).\n");

    /* 6. Lien symbolique dans la racine pointant vers l'extérieur */
    if (client_send_remove(sockfd, "lien_vers_exterieur", &st) < 0) {
        goto cleanup;
    }
    TEST_ASSERT(st == (uint8_t)status_ok, "6. suppression du lien symbolique -> status_ok");
    snprintf(check_path, sizeof(check_path), "%s/lien_vers_exterieur", root_dir);
    TEST_ASSERT(!path_exists_lstat(check_path), "6. le lien symbolique doit etre supprime");

    snprintf(check_path, sizeof(check_path), "%s/cible_protegee.txt", outside_dir);
    TEST_ASSERT(path_exists_lstat(check_path), "6. la cible externe du lien doit rester intacte");
    snprintf(check_path, sizeof(check_path), "%s/dossier_externe/secret.txt", outside_dir);
    TEST_ASSERT(path_exists_lstat(check_path), "6. un dossier externe pointe par lien doit rester intact");
    printf("[OK] Test 6 : lien symbolique supprime sans toucher a sa cible externe.\n");

    /* 7. Vérification de synchronisation du flux TCP après cmd_remove */
    if (client_verify_sync_with_list(sockfd) < 0) {
        goto cleanup;
    }
    printf("[OK] Test 7 : cmd_list execute juste apres cmd_remove (flux synchronise).\n");

    if (client_quit(sockfd) < 0) {
        goto cleanup;
    }

    rc = 0;

cleanup:
    net_close_socket(&sockfd);
    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
