/**
 * @file server.c
 * @brief Implémentation de la logique métier du serveur FTP (commandes, résolution de chemins, authentification).
 */

#define _XOPEN_SOURCE 700

#include "network.h"
#include "protocol.h"
#include "server.h"
#include "transfer.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

/** @brief Délai maximal (en secondes) accordé au client pour s'authentifier. */
#define SRV_AUTH_TIMEOUT_SEC 10

/** @brief Délai maximal (en secondes) d'attente réseau lors d'un transfert de chunks. */
#define SRV_TRANSFER_TIMEOUT_SEC 30

/** @brief Taille interne maximale d'un chemin absolu canonisé côté serveur. */
#define SRV_PATH_BUF_SIZE 8192

/** @brief Profondeur maximale de récursion lors d'une suppression de répertoire. */
#define SRV_MAX_REMOVE_DEPTH 64u

/** @brief Drapeau atomique positionné par SIGINT ou SIGTERM pour arrêter la boucle accept(). */
static volatile sig_atomic_t g_stop_requested = 0;

/**
 * @brief Gestionnaire asynchrone-sûr pour SIGINT et SIGTERM.
 *
 * @param sig Numéro du signal reçu (inutilisé).
 */
static void handle_stop_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

/**
 * @brief Installe les gestionnaires de signaux pour un arrêt propre sans SA_RESTART.
 *
 * @return 0 en cas de succès, -1 en cas d'erreur sigaction.
 */
static int install_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    /* Pas de SA_RESTART : accept() doit retourner -1 (EINTR) dès réception du signal */
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) < 0) {
        return -1;
    }
    if (sigaction(SIGTERM, &sa, NULL) < 0) {
        return -1;
    }

    /* Ignorer SIGPIPE globalement par sécurité complémentaire à MSG_NOSIGNAL */
    struct sigaction sa_ign;
    memset(&sa_ign, 0, sizeof(sa_ign));
    sa_ign.sa_handler = SIG_IGN;
    sigemptyset(&sa_ign.sa_mask);
    sa_ign.sa_flags = 0;

    if (sigaction(SIGPIPE, &sa_ign, NULL) < 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief Configure ou désactive le délai maximal de réception sur une socket.
 *
 * @param sockfd Descripteur de socket valide.
 * @param seconds Délai en secondes (0 pour revenir en mode bloquant sans timeout).
 * @return 0 en cas de succès, -1 en cas d'erreur setsockopt.
 */
static int set_recv_timeout(int sockfd, time_t seconds) {
    struct timeval tv;
    tv.tv_sec = seconds;
    tv.tv_usec = 0;

    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        return -1;
    }
    return 0;
}

/**
 * @brief Compare deux secrets en temps constant pour prévenir les attaques temporelles.
 *
 * Parcourt systématiquement PROTO_MAX_PASS_LEN octets afin de ne divulguer
 * ni la longueur exacte du secret attendu, ni l'indice du premier octet erroné.
 *
 * @param received Tampon reçu du client (taille >= recv_len).
 * @param recv_len Longueur reçue (<= PROTO_MAX_PASS_LEN).
 * @param expected Chaîne de référence terminée par '\0' (non NULL).
 * @return true si les deux secrets sont identiques, false sinon.
 */
static bool constant_time_password_equal(const uint8_t *received,
                                         size_t recv_len,
                                         const char *expected) {

    if (expected == NULL || received == NULL) {
    return false;
}
    size_t exp_len = strlen(expected);
    uint8_t diff = (recv_len != exp_len) ? 1u : 0u;

    for (size_t i=0; i<PROTO_MAX_PASS_LEN; ++i) {
        uint8_t a = (i < recv_len) ? received[i] : 0u;
        uint8_t b = (i < exp_len) ? (uint8_t)expected[i] : 0u;
        diff |= (uint8_t)(a ^ b);
    }

    return diff == 0u;
}

/**
 * @brief Envoie un octet de statut protocolaire au client.
 *
 * @param client_fd Descripteur de socket du client.
 * @param status Code de statut à transmettre.
 * @return 0 si l'envoi réussit, -1 sinon.
 */
static int send_status(int client_fd, enum proto_status status) {
    uint8_t code = (uint8_t)status;
    if (net_send_all(client_fd, &code, sizeof(code)) != (ssize_t)sizeof(code)) {
        return -1;
    }
    return 0;
}

/**
 * @brief Traduit un code errno système en code de statut protocolaire.
 *
 * @param err Valeur d'errno à convertir.
 * @return Code enum proto_status correspondant.
 */
static enum proto_status errno_to_proto_status(int err) {
    if (err == ENOENT || err == ENOTDIR) {
        return status_err_noent;
    }
    if (err == EACCES || err == EPERM || err == ELOOP || err == EROFS) {
        return status_err_perm;
    }
    return status_err_io;
}

/**
 * @brief Vérifie qu'un chemin absolu canonique se situe strictement dans root.
 *
 * Contrôle la frontière de répertoire afin qu'un chemin tel que "/srv/ftp2"
 * ne soit pas accepté lorsque root vaut "/srv/ftp".
 *
 * @param root Chemin canonique du répertoire racine (non NULL, commence par '/').
 * @param resolved Chemin absolu canonisé à tester (non NULL).
 * @return true si resolved est égal à root ou contenu dans root, false sinon.
 */
static bool is_path_within_root(const char *root, const char *resolved) {

    if (root == NULL || resolved == NULL) {
    return false;
    }

    size_t root_len = strlen(root);

    if (strcmp(root, "/") == 0) {
        return resolved[0] == '/';
    }

    if (strncmp(resolved, root, root_len) == 0) {
        return resolved[root_len] == '\0' || resolved[root_len] == '/';
    }

    return false;
}

/**
 * @brief Résout et valide un chemin relatif à l'intérieur du répertoire racine.
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu canonique (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si le chemin est valide et confiné dans root, -1 sinon.
 */
int srv_resolve_path(const char *root, const char *rel_path, char *out, size_t out_size) {
    if (root == NULL || root[0] != '/' || rel_path == NULL || out == NULL || out_size == 0) {
        errno = EINVAL;
        return -1;
    }

    /* Ignorer les '/' initiaux pour traiter le chemin relativement à root (ex: LIST "/") */
    const char *trimmed = rel_path;
    while (*trimmed == '/') {
        trimmed++;
    }

    char candidate[SRV_PATH_BUF_SIZE];
    int written = 0;

    if (trimmed[0] == '\0' || strcmp(trimmed, ".") == 0) {
        written = snprintf(candidate, sizeof(candidate), "%s", root);
    } else if (strcmp(root, "/") == 0) {
        written = snprintf(candidate, sizeof(candidate), "/%s", trimmed);
    } else {
        written = snprintf(candidate, sizeof(candidate), "%s/%s", root, trimmed);
    }

    if (written < 0 || (size_t)written >= sizeof(candidate)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    char *resolved = realpath(candidate, NULL);
    if (resolved == NULL) {
        return -1;
    }

    /* Vérification stricte de confinement dans root (avec frontière de répertoire) */
    if (!is_path_within_root(root, resolved)) {
        free(resolved);
        errno = EACCES;
        return -1;
    }

    size_t res_len = strlen(resolved);
    if (res_len + 1 > out_size) {
        free(resolved);
        errno = ENAMETOOLONG;
        return -1;
    }

    memcpy(out, resolved, res_len + 1);
    free(resolved);
    return 0;
}

/**
 * @brief Résout et valide le chemin cible d'une suppression sans suivre le lien final.
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu de la cible (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si la cible est valide et supprimable, -1 sinon.
 */
int srv_resolve_remove_target(const char *root, const char *rel_path, char *out, size_t out_size) {
    if (root == NULL || root[0] != '/' || rel_path == NULL || out == NULL || out_size == 0) {
        errno = EINVAL;
        return -1;
    }

    /* Refuser tout chemin vide ou commençant par '/' (chemin absolu interdit pour REMOVE) */
    if (rel_path[0] == '\0' || rel_path[0] == '/') {
        errno = EACCES;
        return -1;
    }

    const char *trimmed = rel_path;

    /* Supprimer les éventuels '/' finaux (ex: "dossier/" -> "dossier") */
    size_t trimmed_len = strlen(trimmed);
    while (trimmed_len > 0 && trimmed[trimmed_len - 1] == '/') {
        trimmed_len--;
    }

    if (trimmed_len == 0 || trimmed_len >= SRV_PATH_BUF_SIZE) {
        errno = (trimmed_len == 0) ? EACCES : ENAMETOOLONG;
        return -1;
    }

    char clean_rel[SRV_PATH_BUF_SIZE];
    memcpy(clean_rel, trimmed, trimmed_len);
    clean_rel[trimmed_len] = '\0';

    /* Séparation en dossier parent et composant final */
    const char *parent_rel = ".";
    const char *base_name = clean_rel;
    char *last_slash = strrchr(clean_rel, '/');

    if (last_slash != NULL) {
        *last_slash = '\0';
        parent_rel = (clean_rel[0] != '\0') ? clean_rel : ".";
        base_name = last_slash + 1;
    }

    /* Interdire la suppression de "." ou ".." */
    if (base_name[0] == '\0' || strcmp(base_name, ".") == 0 || strcmp(base_name, "..") == 0) {
        errno = EACCES;
        return -1;
    }

    /* Canoniser uniquement le répertoire parent via srv_resolve_path */
    char resolved_parent[SRV_PATH_BUF_SIZE];
    if (srv_resolve_path(root, parent_rel, resolved_parent, sizeof(resolved_parent)) < 0) {
        return -1;
    }

    /* Reconstruire le chemin complet de la cible sans déréférencer base_name */
    int written = 0;
    if (strcmp(resolved_parent, "/") == 0) {
        written = snprintf(out, out_size, "/%s", base_name);
    } else {
        written = snprintf(out, out_size, "%s/%s", resolved_parent, base_name);
    }

    if (written < 0 || (size_t)written >= out_size) {
        errno = ENAMETOOLONG;
        return -1;
    }

    /* Ultime garde-fou : la cible ne doit jamais être la racine elle-même */
    if (strcmp(out, root) == 0) {
        errno = EACCES;
        return -1;
    }

    return 0;
}

/**
 * @brief Résout et valide le chemin cible d'un téléversement (cmd_upload).
 *
 * @param root Chemin canonique du répertoire racine du serveur (non NULL).
 * @param rel_path Chemin relatif demandé par le client (non NULL).
 * @param out Tampon recevant le chemin absolu de destination (non NULL).
 * @param out_size Taille totale du tampon out en octets.
 * @return 0 si la destination est valide, -1 sinon (errno est positionné).
 */
int srv_resolve_upload_target(const char *root, const char *rel_path, char *out, size_t out_size) {
    if (root == NULL || root[0] != '/' || rel_path == NULL || out == NULL || out_size == 0) {
        errno = EINVAL;
        return -1;
    }

    /* Refuser chemin vide, chemin absolu ('/...') ou chemin se terminant par '/' (dossier) */
    size_t rel_len = strlen(rel_path);
    if (rel_len == 0 || rel_path[0] == '/' || rel_path[rel_len - 1] == '/') {
        errno = EACCES;
        return -1;
    }

    if (rel_len >= SRV_PATH_BUF_SIZE) {
        errno = ENAMETOOLONG;
        return -1;
    }

    char clean_rel[SRV_PATH_BUF_SIZE];
    memcpy(clean_rel, rel_path, rel_len + 1);

    /* Séparation en répertoire parent et composant final */
    const char *parent_rel = ".";
    const char *base_name = clean_rel;
    char *last_slash = strrchr(clean_rel, '/');

    if (last_slash != NULL) {
        *last_slash = '\0';
        parent_rel = (clean_rel[0] != '\0') ? clean_rel : ".";
        base_name = last_slash + 1;
    }

    /* Interdire "." ou ".." comme nom de fichier cible */
    if (base_name[0] == '\0' || strcmp(base_name, ".") == 0 || strcmp(base_name, "..") == 0) {
        errno = EACCES;
        return -1;
    }

    /* Canoniser le parent : échoue avec ENOENT s'il n'existe pas, EACCES s'il sort de root */
    char resolved_parent[SRV_PATH_BUF_SIZE];
    if (srv_resolve_path(root, parent_rel, resolved_parent, sizeof(resolved_parent)) < 0) {
        return -1;
    }

    /* Vérifier que le parent canonisé est bien un répertoire */
    struct stat parent_st;
    if (stat(resolved_parent, &parent_st) < 0) {
        return -1;
    }
    if (!S_ISDIR(parent_st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }

    /* Construire le chemin complet sans déréférencer le composant final */
    int written = 0;
    if (strcmp(resolved_parent, "/") == 0) {
        written = snprintf(out, out_size, "/%s", base_name);
    } else {
        written = snprintf(out, out_size, "%s/%s", resolved_parent, base_name);
    }

    if (written < 0 || (size_t)written >= out_size) {
        errno = ENAMETOOLONG;
        return -1;
    }

    /* Vérifier que cible + ".part.XXXXXX" (12 octets) tient dans PATH_MAX */
    size_t final_len = (size_t)written;
    size_t suffix_len = strlen(".part.XXXXXX");
    if (final_len + suffix_len >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }

    /* Garde-fou : la cible ne doit jamais être la racine elle-même */
    if (strcmp(out, root) == 0) {
        errno = EACCES;
        return -1;
    }

    /* Si la cible existe déjà, lstat() inspecte l'entrée sans suivre les liens symboliques */
    struct stat target_st;
    if (lstat(out, &target_st) == 0) {
        if (!S_ISREG(target_st.st_mode)) {
            errno = EACCES;
            return -1;
        }
    } else if (errno != ENOENT) {
        return -1;
    }

    return 0;
}

/**
 * @brief Supprime récursivement un fichier, un lien symbolique ou une arborescence.
 *
 * Utilise lstat() pour ne jamais suivre les liens symboliques (un lien est
 * supprimé par unlink() sans toucher à sa cible). Limite la profondeur de
 * récursion à SRV_MAX_REMOVE_DEPTH pour éviter tout débordement de pile.
 *
 * @param path Chemin absolu de l'élément à supprimer (non NULL).
 * @param depth Profondeur courante de récursion (0 à l'appel initial).
 * @return 0 en cas de succès, -1 en cas d'erreur (errno est préservé).
 */
static int srv_remove_recursive(const char *path, unsigned int depth) {
    if (path == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (depth > SRV_MAX_REMOVE_DEPTH) {
        errno = ELOOP;
        return -1;
    }

    struct stat st;
    if (lstat(path, &st) < 0) {
        return -1;
    }

    /* Tout élément autre qu'un vrai répertoire (fichier, lien symbolique, FIFO, etc.) */
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }

    DIR *dir = opendir(path);
    if (dir == NULL) {
        return -1;
    }

    errno = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }

        char child_path[SRV_PATH_BUF_SIZE];
        int written = 0;
        if (strcmp(path, "/") == 0) {
            written = snprintf(child_path, sizeof(child_path), "/%s", ent->d_name);
        } else {
            written = snprintf(child_path, sizeof(child_path), "%s/%s", path, ent->d_name);
        }

        if (written < 0 || (size_t)written >= sizeof(child_path)) {
            closedir(dir);
            errno = ENAMETOOLONG;
            return -1;
        }

        if (srv_remove_recursive(child_path, depth + 1u) < 0) {
            int saved_errno = errno;
            closedir(dir);
            errno = saved_errno;
            return -1;
        }

        errno = 0;
    }

    if (errno != 0) {
        int saved_errno = errno;
        closedir(dir);
        errno = saved_errno;
        return -1;
    }

    if (closedir(dir) < 0) {
        return -1;
    }

    return rmdir(path);
}


/**
 * @brief Évalue si une entrée de répertoire est valide et récupère ses métadonnées.
 *
 * Ignore ".", "..", les noms dépassant PROTO_MAX_NAME_LEN et les liens
 * symboliques (via lstat) afin d'empêcher toute fuite hors de la racine.
 *
 * @param dir_path Chemin absolu du répertoire parent (non NULL).
 * @param name Nom de l'entrée retourné par readdir() (non NULL).
 * @param type_out Reçoit entry_file ou entry_dir (non NULL).
 * @param size_out Reçoit la taille en octets (0 pour un dossier, non NULL).
 * @return true si l'entrée doit être incluse dans le listing, false sinon.
 */
static bool inspect_dir_entry(const char *dir_path,
                              const char *name,
                              uint8_t *type_out,
                              uint64_t *size_out) {
    
    if (dir_path == NULL || name == NULL || type_out == NULL || size_out == NULL) {
        return -1;
    }
    
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }

    size_t name_len = strlen(name);
    if (name_len == 0 || name_len > PROTO_MAX_NAME_LEN) {
        return false;
    }

    char full_path[SRV_PATH_BUF_SIZE];
    int written = 0;
    if (strcmp(dir_path, "/") == 0) {
        written = snprintf(full_path, sizeof(full_path), "/%s", name);
    } else {
        written = snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, name);
    }

    if (written < 0 || (size_t)written >= sizeof(full_path)) {
        return false;
    }

    struct stat st;
    if (lstat(full_path, &st) < 0) {
        return false;
    }

    /* Ignorer les liens symboliques et fichiers spéciaux (FIFO, sockets, périphériques) */
    if (S_ISLNK(st.st_mode)) {
        return false;
    }

    if (S_ISDIR(st.st_mode)) {
        *type_out = (uint8_t)entry_dir;
        *size_out = 0;
        return true;
    }

    if (S_ISREG(st.st_mode)) {
        *type_out = (uint8_t)entry_file;
        *size_out = (st.st_size >= 0) ? (uint64_t)st.st_size : 0;
        return true;
    }

    return false;
}

/**
 * @brief Traite la requête cmd_list envoyée par un client authentifié.
 *
 * @param client_fd Descripteur de socket du client.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la commande a été traitée (succès ou erreur protocolaire envoyée),
 *         -1 en cas d'erreur réseau fatale nécessitant la fermeture de session.
 */
static int handle_cmd_list(int client_fd, const srv_config_t *cfg) {
    if (client_fd < 0 || cfg == NULL || cfg->root == NULL) {
        return -1;
    }
    
    uint16_t net_path_len = 0;
    if (net_recv_all(client_fd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }

    uint16_t path_len = ntohs(net_path_len);
    if (path_len > PROTO_MAX_PATH_LEN) {
        fprintf(stderr, "[Serveur] Chemin LIST trop long (%u octets).\n", (unsigned int)path_len);
        (void)send_status(client_fd, status_err_perm);
        return -1;
    }

    char rel_path[PROTO_MAX_PATH_LEN + 1];
    memset(rel_path, 0, sizeof(rel_path));

    if (path_len > 0) {
        if (net_recv_all(client_fd, rel_path, path_len) != (ssize_t)path_len) {
            return -1;
        }
        /* Rejeter tout octet nul embarqué dans le chemin */
        if (memchr(rel_path, '\0', path_len) != NULL) {
            fprintf(stderr, "[Serveur] Octet nul detecte dans le chemin LIST.\n");
            return send_status(client_fd, status_err_perm);
        }
    }
    rel_path[path_len] = '\0';

    char resolved_path[SRV_PATH_BUF_SIZE];
    if (srv_resolve_path(cfg->root, rel_path, resolved_path, sizeof(resolved_path)) < 0) {
        return send_status(client_fd, errno_to_proto_status(errno));
    }

    struct stat target_st;
    if (stat(resolved_path, &target_st) < 0) {
        return send_status(client_fd, errno_to_proto_status(errno));
    }

    if (!S_ISDIR(target_st.st_mode)) {
        return send_status(client_fd, status_err_noent);
    }

    DIR *dir = opendir(resolved_path);
    if (dir == NULL) {
        return send_status(client_fd, errno_to_proto_status(errno));
    }

    /* Passe 1 : comptage des entrées valides */
    uint32_t count = 0;
    errno = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        uint8_t dummy_type = 0;
        uint64_t dummy_size = 0;
        if (inspect_dir_entry(resolved_path, ent->d_name, &dummy_type, &dummy_size)) {
            if (count == UINT32_MAX) {
                closedir(dir);
                return send_status(client_fd, status_err_io);
            }
            count++;
        }
        errno = 0;
    }

    if (errno != 0) {
        int saved_errno = errno;
        closedir(dir);
        return send_status(client_fd, errno_to_proto_status(saved_errno));
    }

    /* Envoi de l'en-tête de réponse : status_ok + count (big-endian) */
    if (send_status(client_fd, status_ok) < 0) {
        closedir(dir);
        return -1;
    }

    uint32_t net_count = htonl(count);
    if (net_send_all(client_fd, &net_count, sizeof(net_count)) != (ssize_t)sizeof(net_count)) {
        closedir(dir);
        return -1;
    }

    /* Passe 2 : sérialisation et envoi de chaque entrée valide */
    rewinddir(dir);
    uint32_t sent_entries = 0;
    while (sent_entries < count && (ent = readdir(dir)) != NULL) {
        uint8_t entry_type = 0;
        uint64_t entry_size = 0;
        if (!inspect_dir_entry(resolved_path, ent->d_name, &entry_type, &entry_size)) {
            continue;
        }

        uint16_t name_len = (uint16_t)strlen(ent->d_name);
        uint64_t net_size = net_htonll(entry_size);
        uint16_t net_name_len = htons(name_len);

        if (net_send_all(client_fd, &entry_type, sizeof(entry_type)) != (ssize_t)sizeof(entry_type) ||
            net_send_all(client_fd, &net_size, sizeof(net_size)) != (ssize_t)sizeof(net_size) ||
            net_send_all(client_fd, &net_name_len, sizeof(net_name_len)) != (ssize_t)sizeof(net_name_len) ||
            net_send_all(client_fd, ent->d_name, name_len) != (ssize_t)name_len) {
            closedir(dir);
            return -1;
        }

        sent_entries++;
    }

    closedir(dir);
    return 0;
}

/**
 * @brief Authentifie un client fraîchement connecté selon le protocole FTP.
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration du serveur contenant le mot de passe attendu (non NULL).
 * @return 0 si le client est authentifié, -1 en cas d'échec ou d'erreur réseau.
 */
int srv_authenticate(int client_fd, const srv_config_t *cfg) {
    if (client_fd < 0 || cfg == NULL || cfg->password == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (set_recv_timeout(client_fd, SRV_AUTH_TIMEOUT_SEC) < 0) {
        perror("setsockopt(SO_RCVTIMEO)");
        return -1;
    }

    /* 1. Lecture de l'octet de commande (doit impérativement être cmd_auth) */
    uint8_t cmd = 0;
    ssize_t n = net_recv_all(client_fd, &cmd, sizeof(cmd));
    if (n <= 0) {
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            fprintf(stderr, "[Serveur] Delai d'authentification depasse.\n");
        }
        return -1;
    }

    if (cmd != (uint8_t)cmd_auth) {
        fprintf(stderr, "[Serveur] Commande inattendue avant authentification (0x%02x).\n",
                (unsigned int)cmd);
        (void)send_status(client_fd, status_err_auth);
        return -1;
    }

    /* 2. Lecture de la longueur du mot de passe (uint16_t big-endian) */
    uint16_t net_pass_len = 0;
    if (net_recv_all(client_fd, &net_pass_len, sizeof(net_pass_len)) != (ssize_t)sizeof(net_pass_len)) {
        return -1;
    }

    uint16_t pass_len = ntohs(net_pass_len);
    if (pass_len == 0 || pass_len > PROTO_MAX_PASS_LEN) {
        fprintf(stderr, "[Serveur] Longueur de mot de passe invalide (%u octets).\n",
                (unsigned int)pass_len);
        (void)send_status(client_fd, status_err_auth);
        return -1;
    }

    /* 3. Lecture du mot de passe dans un tampon fixe sur la pile (aucun malloc) */
    uint8_t recv_pass[PROTO_MAX_PASS_LEN];
    memset(recv_pass, 0, sizeof(recv_pass));

    if (net_recv_all(client_fd, recv_pass, pass_len) != (ssize_t)pass_len) {
        memset(recv_pass, 0, sizeof(recv_pass));
        return -1;
    }

    bool valid = constant_time_password_equal(recv_pass, pass_len, cfg->password);
    memset(recv_pass, 0, sizeof(recv_pass));

    if (!valid) {
        fprintf(stderr, "[Serveur] Echec d'authentification d'un client.\n");
        (void)send_status(client_fd, status_err_auth);
        return -1;
    }

    /* 4. Restauration du mode bloquant standard avant de valider la session */
    if (set_recv_timeout(client_fd, 0) < 0) {
        perror("setsockopt(SO_RCVTIMEO reset)");
        return -1;
    }

    if (send_status(client_fd, status_ok) < 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief Copie un chemin dans un tampon de log en neutralisant les caractères de contrôle.
 *
 * Remplace tout octet < 0x20 ou égal à 0x7F (notamment '\n', '\r', '\0', codes ANSI)
 * par '?' afin de prévenir l'injection de journaux (log injection).
 *
 * @param src Chaîne source à nettoyer (non NULL).
 * @param dst Tampon de destination (non NULL).
 * @param dst_size Taille totale du tampon dst en octets (> 0).
 */
static void sanitize_path_for_log(const char *src, char *dst, size_t dst_size) {

    if (src == NULL || dst == NULL || dst_size == 0) {
        return;
    }

    size_t i = 0;
    for (; i + 1 < dst_size && src[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c < 0x20u || c == 0x7Fu) ? '?' : (char)c;
    }
    dst[i] = '\0';
}

/**
 * @brief Traite la requête cmd_remove envoyée par un client authentifié.
 *
 * Lit path_len (uint16_t big-endian), rejette immédiatement toute longueur nulle
 * ou supérieure à PROTO_MAX_PATH_LEN en fermant la session (flux désynchronisé),
 * lit le chemin relatif, valide la cible via srv_resolve_remove_target(), puis
 * supprime l'élément récursivement via srv_remove_recursive().
 *
 * @param client_fd Descripteur de socket du client.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la session peut continuer, -1 si une erreur réseau ou de cadrage
 *         impose la fermeture immédiate de la connexion.
 */
static int srv_handle_remove(int client_fd, const srv_config_t *cfg) {
    uint16_t net_path_len = 0;
    if (net_recv_all(client_fd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }

    uint16_t path_len = ntohs(net_path_len);
    if (path_len == 0 || path_len > PROTO_MAX_PATH_LEN) {
        fprintf(stderr, "[Serveur] Longueur de chemin REMOVE invalide (%u octets), fermeture session.\n",
                (unsigned int)path_len);
        (void)send_status(client_fd, status_err_perm);
        return -1;
    }

    char rel_path[PROTO_MAX_PATH_LEN + 1];
    memset(rel_path, 0, sizeof(rel_path));

    if (net_recv_all(client_fd, rel_path, path_len) != (ssize_t)path_len) {
        return -1;
    }
    rel_path[path_len] = '\0';

    /* Rejeter tout octet nul embarqué avant de traiter rel_path comme chaîne C */
    if (memchr(rel_path, '\0', path_len) != NULL) {
        fprintf(stderr, "[Serveur] Octet nul detecte dans le chemin REMOVE.\n");
        return send_status(client_fd, status_err_perm);
    }

    char safe_log[256];
    sanitize_path_for_log(rel_path, safe_log, sizeof(safe_log));

    char target_path[SRV_PATH_BUF_SIZE];
    if (srv_resolve_remove_target(cfg->root, rel_path, target_path, sizeof(target_path)) < 0) {
        enum proto_status st = errno_to_proto_status(errno);
        fprintf(stderr, "[Serveur] REMOVE refuse pour '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)st);
        return send_status(client_fd, st);
    }

    if (srv_remove_recursive(target_path, 0u) < 0) {
        int saved_errno = errno;
        enum proto_status st = errno_to_proto_status(saved_errno);
        fprintf(stderr, "[Serveur] Echec REMOVE sur '%s' : %s.\n",
                safe_log, strerror(saved_errno));
        return send_status(client_fd, st);
    }

    printf("[Serveur] REMOVE reussi : '%s'.\n", safe_log);
    return send_status(client_fd, status_ok);
}

/**
 * @brief Traite la requête cmd_download envoyée par un client authentifié.
 *
 * Lit l'intégralité de la requête (flags, path_len, chemin relatif) avant
 * toute validation sémantique afin de garder le flux TCP synchronisé.
 * Envoie status_ok suivi de total_size (big-endian) et du flux de chunks via
 * trf_send_file(). Dès que status_ok est émis, toute erreur impose la fermeture
 * immédiate de la session (retour -1).
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la session peut continuer, -1 si elle doit être fermée.
 */
static int srv_handle_download(int client_fd, const srv_config_t *cfg) {
    if (client_fd < 0 || cfg == NULL || cfg->root == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* 1. Lecture de l'en-tête fixe de la requête : flags (1) + path_len (2) */
    uint8_t flags = 0;
    if (net_recv_all(client_fd, &flags, sizeof(flags)) != (ssize_t)sizeof(flags)) {
        return -1;
    }

    uint16_t net_path_len = 0;
    if (net_recv_all(client_fd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }

    uint16_t path_len = ntohs(net_path_len);
    if (path_len == 0 || path_len > PROTO_MAX_PATH_LEN) {
        fprintf(stderr, "[Serveur] Longueur de chemin DOWNLOAD invalide (%u octets), fermeture session.\n",
                (unsigned int)path_len);
        (void)send_status(client_fd, status_err_perm);
        return -1;
    }

    /* 2. Lecture complète du chemin relatif pour maintenir la synchronisation TCP */
    char rel_path[PROTO_MAX_PATH_LEN + 1];
    memset(rel_path, 0, sizeof(rel_path));

    if (net_recv_all(client_fd, rel_path, path_len) != (ssize_t)path_len) {
        return -1;
    }
    rel_path[path_len] = '\0';

    /* 3. Validations applicatives (le flux est synchronisé : retour 0 sur erreur) */
    if (memchr(rel_path, '\0', path_len) != NULL) {
        fprintf(stderr, "[Serveur] Octet nul detecte dans le chemin DOWNLOAD.\n");
        return send_status(client_fd, status_err_perm);
    }

    char safe_log[256];
    sanitize_path_for_log(rel_path, safe_log, sizeof(safe_log));

    if (flags != 0u) {
        fprintf(stderr, "[Serveur] Drapeaux DOWNLOAD non supportes (0x%02x) pour '%s'.\n",
                (unsigned int)flags, safe_log);
        return send_status(client_fd, status_err_io);
    }

    if (rel_path[0] == '/') {
        fprintf(stderr, "[Serveur] Chemin absolu DOWNLOAD refuse pour '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)status_err_perm);
        return send_status(client_fd, status_err_perm);
    }

    char resolved_path[SRV_PATH_BUF_SIZE];
    if (srv_resolve_path(cfg->root, rel_path, resolved_path, sizeof(resolved_path)) < 0) {
        enum proto_status st = errno_to_proto_status(errno);
        fprintf(stderr, "[Serveur] DOWNLOAD refuse pour '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)st);
        return send_status(client_fd, st);
    }

    struct stat st;
    if (stat(resolved_path, &st) < 0) {
        enum proto_status proto_st = errno_to_proto_status(errno);
        fprintf(stderr, "[Serveur] Echec stat() DOWNLOAD sur '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)proto_st);
        return send_status(client_fd, proto_st);
    }

    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "[Serveur] Cible DOWNLOAD non reguliere pour '%s'.\n", safe_log);
        return send_status(client_fd, status_err_io);
    }

    if (access(resolved_path, R_OK) < 0) {
        enum proto_status proto_st = errno_to_proto_status(errno);
        fprintf(stderr, "[Serveur] Fichier DOWNLOAD illisible '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)proto_st);
        return send_status(client_fd, proto_st);
    }

    if (st.st_size < 0) {
        return send_status(client_fd, status_err_io);
    }

    /* 4. Point de non-retour : envoi de status_ok + total_size + flux de chunks */
    uint64_t total_size = (uint64_t)st.st_size;
    uint64_t net_total_size = net_htonll(total_size);

    if (send_status(client_fd, status_ok) < 0) {
        return -1;
    }

    if (net_send_all(client_fd, &net_total_size, sizeof(net_total_size)) != (ssize_t)sizeof(net_total_size)) {
        return -1;
    }

    int trf_rc = trf_send_file(client_fd, resolved_path, false, NULL, NULL);
    if (trf_rc < 0) {
        fprintf(stderr, "[Serveur] Erreur transfert DOWNLOAD pour '%s' : %s.\n",
                safe_log, strerror(-trf_rc));
        return -1;
    }

    printf("[Serveur] DOWNLOAD reussi : '%s' (%llu octets).\n",
           safe_log, (unsigned long long)total_size);
    return 0;
}

/**
 * @brief Traite la requête cmd_upload envoyée par un client authentifié.
 *
 * Lit l'en-tête de requête (flags, path_len) et rejette toute longueur nulle
 * ou supérieure à PROTO_MAX_PATH_LEN avant de lire le chemin (session
 * désynchronisée, retour -1). Une fois path_len octets lus, la session reste
 * synchronisée : toute erreur de validation (octet nul, flags != 0, cible
 * invalide) renvoie un code d'erreur (Réponse 1) et laisse la session active
 * (retour 0). Si la destination est acceptée, envoie status_ok (Réponse 1),
 * applique un timeout de réception durant trf_recv_file(), restaure le réglage
 * précédent de SO_RCVTIMEO sur tous les chemins de sortie, puis envoie le
 * statut final (Réponse 2).
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la session peut continuer, -1 si elle doit être fermée.
 */
static int srv_handle_upload(int client_fd, const srv_config_t *cfg) {
    if (client_fd < 0 || cfg == NULL || cfg->root == NULL) {
        errno = EINVAL;
        return -1;
    }

    /* 1. Lecture de l'en-tête fixe : flags (1 octet) + path_len (2 octets) */
    uint8_t flags = 0;
    if (net_recv_all(client_fd, &flags, sizeof(flags)) != (ssize_t)sizeof(flags)) {
        return -1;
    }

    uint16_t net_path_len = 0;
    if (net_recv_all(client_fd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }

    uint16_t path_len = ntohs(net_path_len);
    if (path_len == 0 || path_len > PROTO_MAX_PATH_LEN) {
        fprintf(stderr, "[Serveur] Longueur de chemin UPLOAD invalide (%u octets), fermeture session.\n",
                (unsigned int)path_len);
        (void)send_status(client_fd, status_err_perm);
        return -1;
    }

    /* 2. Lecture intégrale du chemin relatif dans un tampon fixe sur la pile */
    char rel_path[PROTO_MAX_PATH_LEN + 1];
    memset(rel_path, 0, sizeof(rel_path));

    if (net_recv_all(client_fd, rel_path, path_len) != (ssize_t)path_len) {
        return -1;
    }
    rel_path[path_len] = '\0';

    /* 3. Validations avant transfert (flux synchronisé : retour 0 sur refus) */
    if (memchr(rel_path, '\0', path_len) != NULL) {
        fprintf(stderr, "[Serveur] Octet nul detecte dans le chemin UPLOAD.\n");
        return send_status(client_fd, status_err_perm);
    }

    char safe_log[256];
    sanitize_path_for_log(rel_path, safe_log, sizeof(safe_log));

    if (flags != 0u) {
        fprintf(stderr, "[Serveur] Drapeaux UPLOAD non supportes (0x%02x) pour '%s'.\n",
                (unsigned int)flags, safe_log);
        return send_status(client_fd, status_err_io);
    }

    char target_path[SRV_PATH_BUF_SIZE];
    if (srv_resolve_upload_target(cfg->root, rel_path, target_path, sizeof(target_path)) < 0) {
        enum proto_status st = errno_to_proto_status(errno);
        fprintf(stderr, "[Serveur] UPLOAD refuse pour '%s' (statut 0x%02x).\n",
                safe_log, (unsigned int)st);
        return send_status(client_fd, st);
    }

    /* 4. Sauvegarde du SO_RCVTIMEO courant avant d'armer le timeout de transfert */
    struct timeval prev_tv;
    socklen_t prev_tv_len = sizeof(prev_tv);
    bool has_prev_tv = (getsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &prev_tv, &prev_tv_len) == 0);

    /* 5. Réponse 1 : acceptation de la destination avant réception des chunks */
    if (send_status(client_fd, status_ok) < 0) {
        return -1;
    }

    if (set_recv_timeout(client_fd, SRV_TRANSFER_TIMEOUT_SEC) < 0) {
        perror("setsockopt(SO_RCVTIMEO upload)");
        (void)send_status(client_fd, status_err_io);
        return -1;
    }

    /* 6. Réception du flux de chunks via trf_recv_file */
    int trf_rc = trf_recv_file(client_fd, target_path, NULL, NULL);

    /* 7. Restauration systématique du SO_RCVTIMEO précédent */
    if (has_prev_tv) {
        if (setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &prev_tv, sizeof(prev_tv)) < 0) {
            perror("setsockopt(SO_RCVTIMEO restore)");
            if (trf_rc == 0) {
                (void)send_status(client_fd, status_err_io);
            }
            return -1;
        }
    } else {
        (void)set_recv_timeout(client_fd, 0);
    }

    /* 8. Réponse 2 : statut final */
    if (trf_rc < 0) {
        int trf_err = -trf_rc;
        enum proto_status err_st = (trf_err == EACCES || trf_err == EPERM)
                                   ? status_err_perm
                                   : status_err_io;
        fprintf(stderr, "[Serveur] Echec transfert UPLOAD pour '%s' : %s.\n",
                safe_log, strerror(trf_err));
        (void)send_status(client_fd, err_st);
        return -1;
    }

    if (send_status(client_fd, status_ok) < 0) {
        return -1;
    }

    printf("[Serveur] UPLOAD reussi : '%s'.\n", safe_log);
    return 0;
}

/**
 * @brief Gère l'intégralité de la session d'un client connecté.
 *
 * @param client_fd Descripteur de socket du client connecté.
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 si la session s'est terminée proprement, -1 en cas d'erreur ou de coupure.
 */
int srv_handle_client(int client_fd, const srv_config_t *cfg) {
    if (client_fd < 0 || cfg == NULL || cfg->root == NULL || cfg->password == NULL) {
        errno = EINVAL;
        return -1;
    }

    if (srv_authenticate(client_fd, cfg) < 0) {
        return -1;
    }

    for (;;) {
        uint8_t cmd = 0;
        ssize_t n = net_recv_all(client_fd, &cmd, sizeof(cmd));
        if (n == 0) {
            /* Déconnexion propre du client (EOF) sans cmd_quit explicite */
            return 0;
        }
        if (n < 0) {
            /* Coupure réseau brutale ou interruption */
            return -1;
        }

        switch (cmd) {
            case cmd_list:
                if (handle_cmd_list(client_fd, cfg) < 0) {
                    return -1;
                }
                break;

            case cmd_upload:
                if (srv_handle_upload(client_fd, cfg) < 0) {
                    return -1;
                }
                break;

            case cmd_download:
                if (srv_handle_download(client_fd, cfg) < 0) {
                    return -1;
                }
                break;

            case cmd_remove:
                if (srv_handle_remove(client_fd, cfg) < 0) {
                    return -1;
                }
                break;

            case cmd_quit:
                (void)send_status(client_fd, status_ok);
                return 0;

            default:
                fprintf(stderr, "[Serveur] Code de commande inconnu (0x%02x), fermeture session.\n",
                        (unsigned int)cmd);
                (void)send_status(client_fd, status_err_io);
                return -1;
        }
    }
}

/**
 * @brief Démarre le serveur FTP et exécute la boucle d'acceptation des clients.
 *
 * @param cfg Configuration validée du serveur (non NULL).
 * @return 0 en cas d'arrêt propre sur signal, -1 en cas d'erreur d'initialisation.
 */
int srv_run(const srv_config_t *cfg) {
    if (cfg == NULL || cfg->root == NULL || cfg->password == NULL || cfg->port == 0) {
        errno = EINVAL;
        return -1;
    }

    if (install_signal_handlers() < 0) {
        perror("sigaction");
        return -1;
    }

    int server_fd = net_server_init(cfg->port);
    if (server_fd < 0) {
        perror("net_server_init");
        return -1;
    }

    if (cfg->multi) {
        printf("[Serveur] Mode multi-clients actif (fork).\n");
    } else {
        printf("[Serveur] Mode mono-client actif.\n");
    }

    printf("[Serveur] En ecoute sur le port %u (racine : '%s').\n",
           (unsigned int)cfg->port, cfg->root);

    while (!g_stop_requested) {
        /* Nettoyage des éventuels processus fils terminés (anti-zombies) */
        if (cfg->multi) {
            while (waitpid(-1, NULL, WNOHANG) > 0) {
                /* Rien à faire, le fils est récolté */
            }
        }

        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);

        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &addr_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                /* Interrompu par SIGINT/SIGTERM : la condition de boucle va s'évaluer */
                continue;
            }
            perror("accept");
            continue;
        }

        char client_ip[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip)) == NULL) {
            strncpy(client_ip, "inconnu", sizeof(client_ip));
            client_ip[sizeof(client_ip) - 1] = '\0';
        }
        printf("[Serveur] Client connecte depuis %s:%u.\n",
               client_ip, (unsigned int)ntohs(client_addr.sin_port));

        if (cfg->multi) {
            pid_t pid = fork();
            if (pid < 0) {
                perror("fork");
                net_close_socket(&client_fd);
                continue;
            }
            if (pid == 0) {
                /* Processus fils : n'a pas besoin de la socket d'écoute */
                net_close_socket(&server_fd);
                (void)srv_handle_client(client_fd, cfg);
                net_close_socket(&client_fd);
                printf("[Serveur] Session client (PID %ld) fermee.\n", (long)getpid());
                _exit(0);
            }
            /* Processus père : ferme sa copie de client_fd et retourne sur accept() */
            net_close_socket(&client_fd);
        } else {
            (void)srv_handle_client(client_fd, cfg);
            net_close_socket(&client_fd);
            printf("[Serveur] Session client fermee.\n");
        }
    }

    printf("\n[Serveur] Signal d'arret recu, fermeture propre...\n");
    /* Récolte finale des fils restants si mode multi-clients */
    if (cfg->multi) {
        while (waitpid(-1, NULL, 0) > 0) {
        }
    }
    net_close_socket(&server_fd);
    return 0;
}