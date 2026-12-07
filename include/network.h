#ifndef NETWORK_H
#define NETWORK_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/**
 * @brief Port TCP par défaut du serveur FTP.
 */
#define NET_DEFAULT_PORT 2121

/**
 * @brief Taille maximale de la file d'attente des connexions entrantes.
 */
#define NET_LISTEN_BACKLOG 16

/**
 * @brief Initialise une socket serveur TCP en écoute sur le port spécifié.
 *
 * Crée une socket IPv4 (AF_INET), active l'option SO_REUSEADDR pour éviter
 * l'erreur "Address already in use" au redémarrage rapide du serveur, lie la
 * socket à toutes les interfaces locales (INADDR_ANY) et la passe en écoute.
 *
 * @param port Port d'écoute en ordre hôte (ex: 2121). Doit être différent de 0.
 * @return Le descripteur de fichier de la socket d'écoute, ou -1 en cas d'erreur
 *         (errno est positionné).
 */
int net_server_init(uint16_t port);

/**
 * @brief Établit une connexion TCP vers un hôte distant.
 *
 * Résout le nom de domaine ou l'adresse IP via getaddrinfo() et tente de se
 * connecter séquentiellement à chaque adresse renvoyée jusqu'à réussite.
 *
 * @param host Adresse IPv4/IPv6 sous forme de chaîne ou nom d'hôte (non NULL).
 * @param port Port cible en ordre hôte (doit être différent de 0).
 * @return Le descripteur de fichier de la socket connectée, ou -1 en cas d'erreur.
 */
int net_client_connect(const char *host, uint16_t port);

/**
 * @brief Envoie exactement len octets sur une socket TCP.
 *
 * Gère les envois partiels du noyau ainsi que les interruptions par signal
 * (EINTR). Utilise MSG_NOSIGNAL pour éviter l'arrêt brutal du processus via
 * SIGPIPE si le pair ferme la connexion prématurément.
 *
 * @param sockfd Descripteur de socket valide.
 * @param buf Pointeur vers les données à envoyer (non NULL si len > 0).
 * @param len Nombre exact d'octets à transmettre.
 * @return len en cas de succès, ou -1 en cas d'erreur ou de déconnexion du pair.
 */
ssize_t net_send_all(int sockfd, const void *buf, size_t len);

/**
 * @brief Lit exactement len octets depuis une socket TCP.
 *
 * Gère la fragmentation TCP (lectures partielles) et les interruptions par
 * signal (EINTR). Distingue une fermeture propre avant tout transfert (retour 0)
 * d'une coupure en milieu de trame (retour -1 avec ECONNRESET).
 *
 * @param sockfd Descripteur de socket valide.
 * @param buf Pointeur vers le tampon de réception (non NULL si len > 0).
 * @param len Nombre exact d'octets attendus.
 * @return len si tous les octets ont été lus, 0 si EOF propre avant le premier
 *         octet, ou -1 en cas d'erreur ou de trame tronquée.
 */
ssize_t net_recv_all(int sockfd, void *buf, size_t len);

/**
 * @brief Ferme proprement un descripteur de socket et réinitialise sa variable.
 *
 * Vérifie que le pointeur et le descripteur sont valides avant d'appeler
 * close(), gère une éventuelle interruption EINTR et force la variable pointée
 * à -1 pour éviter tout risque de double fermeture (double close).
 *
 * @param sockfd Pointeur vers le descripteur de socket à fermer.
 */
void net_close_socket(int *sockfd);

#endif /* NETWORK_H */