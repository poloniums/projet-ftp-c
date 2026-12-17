/**
 * @file network.c
 * @brief Implémentation des primitives réseau TCP bas niveau (sockets, écoute, connexion, fermeture).
 */

#include "network.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/**
 * @brief Initialise une socket serveur TCP en écoute sur le port spécifié.
 *
 * @param port Port d'écoute en ordre hôte (doit être différent de 0).
 * @return Le descripteur de la socket d'écoute, ou -1 en cas d'erreur.
 */
int net_server_init(uint16_t port) {
    if (port == 0) {
        errno = EINVAL;
        return -1;
    }

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        return -1;
    }

    int optval = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) < 0) {
        net_close_socket(&server_fd);
        return -1;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    server_addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        net_close_socket(&server_fd);
        return -1;
    }

    if (listen(server_fd, NET_LISTEN_BACKLOG) < 0) {
        net_close_socket(&server_fd);
        return -1;
    }

    return server_fd;
}

/**
 * @brief Établit une connexion TCP vers un hôte distant.
 *
 * @param host Adresse IP ou nom DNS de l'hôte cible (non NULL).
 * @param port Port cible en ordre hôte (doit être différent de 0).
 * @return Le descripteur de la socket connectée, ou -1 en cas d'erreur.
 */
int net_client_connect(const char *host, uint16_t port) {
    if (host == NULL || host[0] == '\0' || port == 0) {
        errno = EINVAL;
        return -1;
    }

    char port_str[6];
    int written = snprintf(port_str, sizeof(port_str), "%u", (unsigned int)port);
    if (written < 0 || (size_t)written >= sizeof(port_str)) {
        errno = EINVAL;
        return -1;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo *res = NULL;
    int status = getaddrinfo(host, port_str, &hints, &res);
    if (status != 0) {
        return -1;
    }

    int sockfd = -1;
    for (struct addrinfo *rp=res; rp!=NULL; rp=rp->ai_next) {
        sockfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sockfd < 0) {
            continue;
        }

        /* Pas de relance sur EINTR : connect() continue en arrière-plan et un second
        appel renverrait EALREADY. On passe à l'adresse suivante. */
        int conn_res = connect(sockfd, rp->ai_addr, rp->ai_addrlen);
        if (conn_res == 0) {
            break;
        }

        net_close_socket(&sockfd);
    }

    freeaddrinfo(res);
    return sockfd;
}

/**
 * @brief Envoie exactement len octets sur une socket TCP.
 *
 * @param sockfd Descripteur de socket valide.
 * @param buf Pointeur vers les données à envoyer.
 * @param len Nombre exact d'octets à transmettre.
 * @return len en cas de succès, ou -1 en cas d'erreur.
 */
ssize_t net_send_all(int sockfd, const void *buf, size_t len) {
    if (sockfd < 0 || (buf == NULL && len > 0)) {
        errno = EINVAL;
        return -1;
    }

    const uint8_t *ptr = (const uint8_t *)buf;
    size_t total_sent = 0;

    while (total_sent < len) {
        ssize_t sent = send(sockfd, ptr + total_sent, len - total_sent, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (sent == 0) {
            errno = EPIPE;
            return -1;
        }
        total_sent += (size_t)sent;
    }

    return (ssize_t)total_sent;
}

/**
 * @brief Lit exactement len octets depuis une socket TCP.
 *
 * @param sockfd Descripteur de socket valide.
 * @param buf Pointeur vers le tampon de réception.
 * @param len Nombre exact d'octets attendus.
 * @return len si tout a été lu, 0 si EOF avant tout octet lu, ou -1 en cas d'erreur.
 */
ssize_t net_recv_all(int sockfd, void *buf, size_t len) {
    if (sockfd < 0 || (buf == NULL && len > 0)) {
        errno = EINVAL;
        return -1;
    }

    uint8_t *ptr = (uint8_t *)buf;
    size_t total_recv = 0;

    while (total_recv < len) {
        ssize_t recvd = recv(sockfd, ptr + total_recv, len - total_recv, 0);
        if (recvd < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (recvd == 0) {
            /* EOF propre uniquement si aucun octet n'a encore été lu */
            if (total_recv == 0) {
                return 0;
            }
            /* Coupure en milieu de message : données incomplètes */
            errno = ECONNRESET;
            return -1;
        }
        total_recv += (size_t)recvd;
    }

    return (ssize_t)total_recv;
}

/**
 * @brief Ferme proprement un descripteur de socket et réinitialise sa variable.
 *
 * @param sockfd Pointeur vers le descripteur de socket à fermer.
 */
void net_close_socket(int *sockfd) {
    if (sockfd == NULL || *sockfd < 0) {
        return;
    }

    int fd = *sockfd;
    *sockfd = -1;

    /* Sous Linux, close() libère toujours le fd même si EINTR est retourné */
    if (close(fd) < 0 && errno != EINTR) {
        perror("close");
    }
}

/**
 * @brief Convertit un entier non signé 64 bits de l'ordre hôte vers l'ordre réseau (big-endian).
 *
 * @param host_value Valeur 64 bits en ordre hôte.
 * @return Valeur 64 bits en ordre réseau (big-endian).
 */
uint64_t net_htonll(uint64_t host_value) {
    /* Sur machine big-endian, htonl(1) == 1 : aucune inversion nécessaire */
    if (htonl(1u) == 1u) {
        return host_value;
    }

    uint32_t high = htonl((uint32_t)(host_value >> 32));
    uint32_t low = htonl((uint32_t)(host_value & 0xFFFFFFFFULL));

    /* En mémoire (little-endian), high occupe les 4 premiers octets et low les 4 suivants */
    return ((uint64_t)low << 32) | (uint64_t)high;
}

/**
 * @brief Convertit un entier non signé 64 bits de l'ordre réseau (big-endian) vers l'ordre hôte.
 *
 * @param net_value Valeur 64 bits en ordre réseau.
 * @return Valeur 64 bits en ordre hôte.
 */
uint64_t net_ntohll(uint64_t net_value) {
    return net_htonll(net_value);
}

