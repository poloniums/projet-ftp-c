#include "network.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_HOST "127.0.0.1"
#define TEST_PORT 2121
#define TEST_PASS "secret"

/**
 * @brief Envoie une requête d'authentification et lit le code de statut du serveur.
 *
 * @param sockfd Descripteur de socket connecté.
 * @param password Mot de passe à envoyer (non NULL).
 * @param status_out Pointeur recevant l'octet de statut (non NULL).
 * @return 0 si l'échange réseau a abouti, -1 en cas d'erreur de transport.
 */
static int send_auth_request(int sockfd, const char *password, uint8_t *status_out) {
    uint8_t cmd = (uint8_t)cmd_auth;
    uint16_t pass_len = (uint16_t)strlen(password);
    uint16_t net_pass_len = htons(pass_len);

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd) ||
        net_send_all(sockfd, &net_pass_len, sizeof(net_pass_len)) != (ssize_t)sizeof(net_pass_len) ||
        net_send_all(sockfd, password, pass_len) != (ssize_t)pass_len) {
        return -1;
    }

    if (net_recv_all(sockfd, status_out, sizeof(*status_out)) != (ssize_t)sizeof(*status_out)) {
        return -1;
    }

    return 0;
}

/**
 * @brief Envoie une commande cmd_list pour un chemin relatif et affiche les résultats si OK.
 *
 * @param sockfd Descripteur de socket authentifié.
 * @param rel_path Chemin relatif à lister (non NULL).
 * @param status_out Pointeur recevant le statut retourné par le serveur (non NULL).
 * @return 0 si l'échange protocolaire s'est déroulé sans erreur réseau, -1 sinon.
 */
static int send_list_request(int sockfd, const char *rel_path, uint8_t *status_out) {
    uint8_t cmd = (uint8_t)cmd_list;
    uint16_t path_len = (uint16_t)strlen(rel_path);
    uint16_t net_path_len = htons(path_len);

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd) ||
        net_send_all(sockfd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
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

    if (*status_out != (uint8_t)status_ok) {
        return 0;
    }

    uint32_t net_count = 0;
    if (net_recv_all(sockfd, &net_count, sizeof(net_count)) != (ssize_t)sizeof(net_count)) {
        return -1;
    }

    uint32_t count = ntohl(net_count);
    printf("  -> %u entree(s) dans '%s' :\n", count, rel_path);

    for (uint32_t i=0; i<count; ++i) {
        uint8_t entry_type = 0;
        uint64_t net_size = 0;
        uint16_t net_name_len = 0;

        if (net_recv_all(sockfd, &entry_type, sizeof(entry_type)) != (ssize_t)sizeof(entry_type) ||
            net_recv_all(sockfd, &net_size, sizeof(net_size)) != (ssize_t)sizeof(net_size) ||
            net_recv_all(sockfd, &net_name_len, sizeof(net_name_len)) != (ssize_t)sizeof(net_name_len)) {
            return -1;
        }

        uint64_t entry_size = net_ntohll(net_size);
        uint16_t name_len = ntohs(net_name_len);
        if (name_len == 0 || name_len > PROTO_MAX_NAME_LEN) {
            fprintf(stderr, "Erreur : name_len invalide (%u)\n", (unsigned int)name_len);
            return -1;
        }

        char name[PROTO_MAX_NAME_LEN + 1];
        if (net_recv_all(sockfd, name, name_len) != (ssize_t)name_len) {
            return -1;
        }
        name[name_len] = '\0';

        const char *tag = (entry_type == (uint8_t)entry_dir) ? "[DIR ]" : "[FILE]";
        printf("     %s %-24s (%" PRIu64 " octets)\n", tag, name, entry_size);
    }

    return 0;
}

/**
 * @brief Envoie cmd_quit et vérifie l'acquittement status_ok du serveur.
 *
 * @param sockfd Descripteur de socket authentifié.
 * @return 0 en cas de succès, -1 sinon.
 */
static int send_quit_request(int sockfd) {
    uint8_t cmd = (uint8_t)cmd_quit;
    uint8_t status = 0xFF;

    if (net_send_all(sockfd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd)) {
        return -1;
    }
    if (net_recv_all(sockfd, &status, sizeof(status)) != (ssize_t)sizeof(status)) {
        return -1;
    }

    assert(status == (uint8_t)status_ok);
    return 0;
}

/**
 * @brief Exécute le scénario de test bout-en-bout contre le serveur FTP.
 *
 * @return EXIT_SUCCESS si toutes les assertions passent, EXIT_FAILURE sinon.
 */
int main(void) {
    uint8_t status = 0xFF;

    /* 1. Tentative de connexion avec un mauvais mot de passe */
    printf("[Test 1] Authentification avec mauvais mot de passe...\n");
    int sock_bad = net_client_connect(TEST_HOST, TEST_PORT);
    if (sock_bad < 0) {
        perror("net_client_connect (mauvais mdp)");
        return EXIT_FAILURE;
    }
    assert(send_auth_request(sock_bad, "mauvais_mdp", &status) == 0);
    assert(status == (uint8_t)status_err_auth);
    net_close_socket(&sock_bad);
    printf("  -> OK : refus status_err_auth (0x%02x) recu.\n", (unsigned int)status);

    /* 2. Reconnexion avec le bon mot de passe */
    printf("[Test 2] Authentification avec bon mot de passe...\n");
    int sock = net_client_connect(TEST_HOST, TEST_PORT);
    if (sock < 0) {
        perror("net_client_connect (bon mdp)");
        return EXIT_FAILURE;
    }
    assert(send_auth_request(sock, TEST_PASS, &status) == 0);
    assert(status == (uint8_t)status_ok);
    printf("  -> OK : authentification acceptee (status_ok).\n");

    /* 3. LIST sur "." */
    printf("[Test 3] Commande LIST sur '.'...\n");
    assert(send_list_request(sock, ".", &status) == 0);
    assert(status == (uint8_t)status_ok);

    /* 4. Tentative d'évasion de racine ("../..") */
    printf("[Test 4] Tentative d'evasion avec '../..'...\n");
    assert(send_list_request(sock, "../..", &status) == 0);
    assert(status == (uint8_t)status_err_perm);
    printf("  -> OK : acces refuse avec status_err_perm (0x%02x).\n", (unsigned int)status);

    /* 5. Requête sur un répertoire inexistant */
    printf("[Test 5] Commande LIST sur un chemin inexistant...\n");
    assert(send_list_request(sock, "dossier_qui_nexiste_pas_42", &status) == 0);
    assert(status == (uint8_t)status_err_noent);
    printf("  -> OK : erreur attendue status_err_noent (0x%02x).\n", (unsigned int)status);

    /* 6. Fermeture propre de session (cmd_quit) */
    printf("[Test 6] Envoi de cmd_quit...\n");
    assert(send_quit_request(sock) == 0);
    net_close_socket(&sock);
    printf("  -> OK : session fermee proprement.\n");

    printf("\nTous les tests bout-en-bout ont reussi !\n");
    return EXIT_SUCCESS;
}