#include "network.h"

#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define TEST_PORT 2121
#define PAYLOAD_SIZE 65536

/**
 * @brief Exécute le mini-serveur d'écho pour valider net_server_init et net_recv_all.
 *
 * @param server_fd Socket d'écoute déjà initialisée.
 * @return 0 en cas de succès, 1 en cas d'échec.
 */
static int run_echo_server(int server_fd) {
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &addr_len);
    if (client_fd < 0) {
        perror("accept");
        net_close_socket(&server_fd);
        return 1;
    }

    char *buffer = malloc(PAYLOAD_SIZE);
    if (buffer == NULL) {
        perror("malloc");
        net_close_socket(&client_fd);
        net_close_socket(&server_fd);
        return 1;
    }

    ssize_t n = net_recv_all(client_fd, buffer, PAYLOAD_SIZE);
    if (n != PAYLOAD_SIZE) {
        fprintf(stderr, "[Serveur] Erreur net_recv_all : attendu %d, recu %zd\n",
                PAYLOAD_SIZE, n);
        free(buffer);
        net_close_socket(&client_fd);
        net_close_socket(&server_fd);
        return 1;
    }

    if (net_send_all(client_fd, buffer, PAYLOAD_SIZE) != PAYLOAD_SIZE) {
        fprintf(stderr, "[Serveur] Erreur net_send_all\n");
        free(buffer);
        net_close_socket(&client_fd);
        net_close_socket(&server_fd);
        return 1;
    }

    /* Vérifie la détection d'un EOF propre une fois le client déconnecté */
    char extra = 0;
    ssize_t eof_check = net_recv_all(client_fd, &extra, 1);
    if (eof_check != 0) {
        fprintf(stderr, "[Serveur] EOF propre attendu (0), recu %zd\n", eof_check);
        free(buffer);
        net_close_socket(&client_fd);
        net_close_socket(&server_fd);
        return 1;
    }

    free(buffer);
    net_close_socket(&client_fd);
    net_close_socket(&server_fd);
    return 0;
}

/**
 * @brief Exécute le mini-client pour valider net_client_connect et net_send_all.
 *
 * @return 0 en cas de succès, 1 en cas d'échec.
 */
static int run_echo_client(void) {
    int sockfd = net_client_connect("127.0.0.1", TEST_PORT);
    if (sockfd < 0) {
        perror("[Client] net_client_connect");
        return 1;
    }

    char *tx_buf = malloc(PAYLOAD_SIZE);
    char *rx_buf = malloc(PAYLOAD_SIZE);
    if (tx_buf == NULL || rx_buf == NULL) {
        perror("malloc");
        free(tx_buf);
        free(rx_buf);
        net_close_socket(&sockfd);
        return 1;
    }

    for (size_t i=0; i<PAYLOAD_SIZE; ++i) {
        tx_buf[i] = (char)(i % 251);
    }

    if (net_send_all(sockfd, tx_buf, PAYLOAD_SIZE) != PAYLOAD_SIZE) {
        fprintf(stderr, "[Client] Erreur net_send_all\n");
        free(tx_buf);
        free(rx_buf);
        net_close_socket(&sockfd);
        return 1;
    }

    if (net_recv_all(sockfd, rx_buf, PAYLOAD_SIZE) != PAYLOAD_SIZE) {
        fprintf(stderr, "[Client] Erreur net_recv_all\n");
        free(tx_buf);
        free(rx_buf);
        net_close_socket(&sockfd);
        return 1;
    }

    if (memcmp(tx_buf, rx_buf, PAYLOAD_SIZE) != 0) {
        fprintf(stderr, "[Client] Les donnees recues different des donnees envoyees\n");
        free(tx_buf);
        free(rx_buf);
        net_close_socket(&sockfd);
        return 1;
    }

    free(tx_buf);
    free(rx_buf);
    net_close_socket(&sockfd);
    return 0;
}

/**
 * @brief Point d'entrée du test réseau (serveur et client via fork).
 *
 * @return 0 si tous les tests réussissent, 1 sinon.
 */
int main(void) {
    /* La socket est créée avant fork() pour garantir qu'elle écoute déjà */
    int server_fd = net_server_init(TEST_PORT);
    if (server_fd < 0) {
        perror("net_server_init");
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        net_close_socket(&server_fd);
        return 1;
    }

    if (pid == 0) {
        /* Processus enfant : client */
        net_close_socket(&server_fd);
        int client_status = run_echo_client();
        return client_status;
    }

    /* Processus parent : serveur */
    int server_status = run_echo_server(server_fd);

    int wstatus = 0;
    if (waitpid(pid, &wstatus, 0) < 0) {
        perror("waitpid");
        return 1;
    }

    if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0 || server_status != 0) {
        fprintf(stderr, "Echec des tests reseau.\n");
        return 1;
    }

    printf("Tous les tests reseau (64 Ko en echo + EOF) ont reussi.\n");
    return 0;
}