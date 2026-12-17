/**
 * @file server.h
 * @brief Déclarations publiques et configuration du serveur FTP.
 */

#ifndef SERVER_H
#define SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Structure regroupant la configuration validée du serveur FTP.
 */
typedef struct {
    uint16_t port;      /**< Port d'écoute TCP en ordre hôte (1 à 65535). */
    char *password;     /**< Mot de passe exigé (alloué dynamiquement). */
    char *root;         /**< Chemin canonique du répertoire racine (alloué par realpath). */
    bool multi;         /**< Mode multi-clients activé (-m / --multi). */
} srv_config_t;

/**
 * @brief Initialise une structure srv_config_t avec les valeurs par défaut.
 *
 * @param cfg Pointeur vers la structure à initialiser (non NULL).
 */
void srv_config_init(srv_config_t *cfg);

/**
 * @brief Libère les ressources allouées dans une structure srv_config_t.
 *
 * Réinitialise les pointeurs à NULL afin d'éviter tout double free.
 *
 * @param cfg Pointeur vers la structure à nettoyer (peut être NULL).
 */
void srv_config_free(srv_config_t *cfg);

/**
 * @brief Résout et valide un chemin relatif à l'intérieur du répertoire racine.
 *
 * Concatène root et rel_path, canonise le chemin via realpath() et vérifie
 * que la cible reste strictement confinée dans root (frontière de répertoire
 * contrôlée, blocage de "../" et des liens symboliques sortants).
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu canonique (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si le chemin est valide et confiné dans root, -1 sinon (errno est
 *         positionné : ENOENT si inexistant, EACCES si hors racine ou interdit).
 */
int srv_resolve_path(const char *root, const char *rel_path, char *out, size_t out_size);

/**
 * @brief Résout et valide le chemin cible d'une suppression sans suivre le lien final.
 *
 * Sépare le chemin relatif en répertoire parent et composant final, canonise
 * uniquement le parent via realpath(), vérifie son confinement strict dans root,
 * puis rattache le nom final sans le déréférencer. Refuse tout chemin vide,
 * toute référence à "." ou ".." en composant final, tout octet nul embarqué,
 * ainsi que la racine elle-même.
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu de la cible (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si la cible est valide et supprimable, -1 sinon (errno est positionné :
 *         ENOENT si le parent n'existe pas, EACCES si hors racine ou interdit).
 */
int srv_resolve_remove_target(const char *root, const char *rel_path, char *out, size_t out_size);

/**
 * @brief Résout et valide le chemin cible d'un téléversement (cmd_upload).
 *
 * Sépare le chemin relatif en répertoire parent et composant final, canonise
 * uniquement le parent via srv_resolve_path() (qui applique realpath() et
 * contrôle le confinement strict dans root), vérifie que le parent est bien
 * un dossier existant, puis rattache le nom final sans le déréférencer.
 * Si la cible existe déjà, autorise uniquement l'écrasement d'un fichier
 * régulier (refuse les dossiers, liens symboliques et fichiers spéciaux).
 * Vérifie enfin que le chemin résultant augmenté du suffixe temporaire
 * ".part.XXXXXX" tient dans PATH_MAX et dans out_size.
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu de destination (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si la destination est valide, -1 sinon (errno est positionné :
 *         ENOENT si le parent n'existe pas, ENOTDIR si le parent n'est pas
 *         un dossier, EACCES si hors racine, lien symbolique ou dossier cible,
 *         ENAMETOOLONG si le chemin ou son fichier temporaire dépasse PATH_MAX).
 */
int srv_resolve_upload_target(const char *root, const char *rel_path, char *out, size_t out_size);

/**
 * @brief Authentifie un client fraîchement connecté selon le protocole FTP.
 *
 * Applique un délai maximal de réception (SO_RCVTIMEO) durant la poignée de
 * main afin de protéger le serveur mono-client contre un pair inactif, puis
 * restaure le comportement bloquant standard en cas de succès.
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration du serveur contenant le mot de passe attendu (non NULL).
 * @return 0 si le client est authentifié, -1 en cas d'échec ou d'erreur réseau.
 */
int srv_authenticate(int client_fd, const srv_config_t *cfg);

/**
 * @brief Gère l'intégralité de la session d'un client connecté.
 *
 * Fonction autonome (sans état global) conçue pour être appelée aussi bien
 * séquentiellement en mode mono-client que depuis un thread ou un fork()
 * en mode multi-clients. Ne ferme pas client_fd (responsabilité de l'appelant).
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la session s'est terminée proprement, -1 en cas d'erreur ou de coupure.
 */
int srv_handle_client(int client_fd, const srv_config_t *cfg);

/**
 * @brief Démarre le serveur FTP et exécute la boucle d'acceptation des clients.
 *
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 en cas d'arrêt propre sur signal, -1 en cas d'erreur d'initialisation.
 */
int srv_run(const srv_config_t *cfg);

#endif /* SERVER_H */