#define _POSIX_C_SOURCE 200809L

#include "network.h"
#include "protocol.h"
#include "transfer.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/** @brief Contexte global de test passé en ligne de commande. */
typedef struct {
    const char *host;
    uint16_t port;
    const char *password;
    const char *root_dir;
    const char *tmp_dir;
    int failures;
} test_ctx_t;

/**
 * @brief Calcule le CRC32 standard (polynôme 0xEDB88320, compatible zlib/IEEE 802.3).
 *
 * @param data Tampon d'octets à hacher (peut être NULL si len == 0).
 * @param len Nombre d'octets à traiter.
 * @return Empreinte CRC32 sur 32 bits.
 */
static uint32_t compute_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i=0; i<len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int bit=0; bit<8; ++bit) {
            if ((crc & 1u) != 0u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

/**
 * @brief Ouvre une connexion TCP vers le serveur et effectue l'authentification.
 *
 * @param ctx Contexte de test contenant hôte, port et mot de passe.
 * @return Descripteur de socket authentifié, ou -1 en cas d'erreur.
 */
static int connect_and_auth(const test_ctx_t *ctx) {
    int fd = net_client_connect(ctx->host, ctx->port);
    if (fd < 0) {
        return -1;
    }

    size_t pass_len = strlen(ctx->password);
    if (pass_len == 0 || pass_len > PROTO_MAX_PASS_LEN) {
        net_close_socket(&fd);
        return -1;
    }

    uint8_t cmd = (uint8_t)cmd_auth;
    uint16_t net_len = htons((uint16_t)pass_len);

    if (net_send_all(fd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd) ||
        net_send_all(fd, &net_len, sizeof(net_len)) != (ssize_t)sizeof(net_len) ||
        net_send_all(fd, ctx->password, pass_len) != (ssize_t)pass_len) {
        net_close_socket(&fd);
        return -1;
    }

    uint8_t status = 0xFFu;
    if (net_recv_all(fd, &status, sizeof(status)) != (ssize_t)sizeof(status) ||
        status != (uint8_t)status_ok) {
        net_close_socket(&fd);
        return -1;
    }

    return fd;
}

/**
 * @brief Envoie l'en-tête d'une requête cmd_upload et lit la Réponse 1 du serveur.
 *
 * @param fd Socket authentifiée.
 * @param flags Drapeaux de commande (enum proto_cmd_flags).
 * @param rel_path Chemin de destination relatif à la racine du serveur.
 * @param status_out Pointeur recevant l'octet de statut (Réponse 1).
 * @return 0 si l'échange réseau a abouti, -1 en cas d'erreur socket.
 */
static int send_upload_request(int fd, uint8_t flags, const char *rel_path, uint8_t *status_out) {
    size_t path_len = strlen(rel_path);
    uint8_t cmd = (uint8_t)cmd_upload;
    uint16_t net_path_len = htons((uint16_t)path_len);

    if (net_send_all(fd, &cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd) ||
        net_send_all(fd, &flags, sizeof(flags)) != (ssize_t)sizeof(flags) ||
        net_send_all(fd, &net_path_len, sizeof(net_path_len)) != (ssize_t)sizeof(net_path_len)) {
        return -1;
    }

    if (path_len > 0 &&
        net_send_all(fd, rel_path, path_len) != (ssize_t)path_len) {
        return -1;
    }

    if (net_recv_all(fd, status_out, sizeof(*status_out)) != (ssize_t)sizeof(*status_out)) {
        return -1;
    }

    return 0;
}

/**
 * @brief Envoie une commande cmd_quit propre avant de fermer la socket.
 *
 * @param fd Pointeur vers le descripteur de socket.
 */
static void close_session_cleanly(int *fd) {
    if (fd == NULL || *fd < 0) {
        return;
    }
    uint8_t cmd = (uint8_t)cmd_quit;
    uint8_t st = 0xFFu;
    if (net_send_all(*fd, &cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd)) {
        (void)net_recv_all(*fd, &st, sizeof(st));
    }
    net_close_socket(fd);
}

/**
 * @brief Génère un fichier local déterministe de taille donnée.
 *
 * @param path Chemin du fichier local à créer.
 * @param size Taille exacte en octets.
 * @param seed Graine permettant de varier le contenu entre fichiers.
 * @return 0 en cas de succès, -1 en cas d'erreur d'écriture.
 */
static int generate_local_file(const char *path, size_t size, uint8_t seed) {
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return -1;
    }

    uint8_t buf[16384];
    size_t remaining = size;
    size_t offset = 0;

    while (remaining > 0) {
        size_t chunk = (remaining < sizeof(buf)) ? remaining : sizeof(buf);
        for (size_t i=0; i<chunk; ++i) {
            buf[i] = (uint8_t)(((offset + i) * 131u + seed) & 0xFFu);
        }
        if (fwrite(buf, 1, chunk, fp) != chunk) {
            fclose(fp);
            return -1;
        }
        remaining -= chunk;
        offset += chunk;
    }

    if (fclose(fp) != 0) {
        return -1;
    }
    return 0;
}

/**
 * @brief Compare octet par octet deux fichiers locaux (taille et contenu).
 *
 * @param path_a Premier fichier.
 * @param path_b Second fichier.
 * @return true si les deux fichiers existent et sont strictement identiques.
 */
static bool files_are_identical(const char *path_a, const char *path_b) {
    struct stat st_a;
    struct stat st_b;
    if (stat(path_a, &st_a) < 0 || stat(path_b, &st_b) < 0) {
        return false;
    }
    if (st_a.st_size != st_b.st_size) {
        return false;
    }

    FILE *fa = fopen(path_a, "rb");
    FILE *fb = fopen(path_b, "rb");
    if (fa == NULL || fb == NULL) {
        if (fa != NULL) {
            fclose(fa);
        }
        if (fb != NULL) {
            fclose(fb);
        }
        return false;
    }

    uint8_t buf_a[16384];
    uint8_t buf_b[16384];
    bool equal = true;

    for (;;) {
        size_t ra = fread(buf_a, 1, sizeof(buf_a), fa);
        size_t rb = fread(buf_b, 1, sizeof(buf_b), fb);
        if (ra != rb || memcmp(buf_a, buf_b, ra) != 0) {
            equal = false;
            break;
        }
        if (ra == 0) {
            break;
        }
    }

    if (ferror(fa) || ferror(fb)) {
        equal = false;
    }

    fclose(fa);
    fclose(fb);
    return equal;
}

/**
 * @brief Vérifie récursivement qu'aucun fichier temporaire ".part." ne subsiste.
 *
 * @param dir_path Répertoire à inspecter.
 * @return true si aucun fichier ".part." n'est trouvé, false sinon.
 */
static bool verify_no_part_files(const char *dir_path) {
    DIR *dir = opendir(dir_path);
    if (dir == NULL) {
        return false;
    }

    bool clean = true;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        if (strstr(ent->d_name, ".part.") != NULL) {
            clean = false;
            break;
        }

        char child[4096];
        int n = snprintf(child, sizeof(child), "%s/%s", dir_path, ent->d_name);
        if (n < 0 || (size_t)n >= sizeof(child)) {
            clean = false;
            break;
        }

        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (!verify_no_part_files(child)) {
                clean = false;
                break;
            }
        }
    }

    closedir(dir);
    return clean;
}

/**
 * @brief Enregistre et affiche le résultat d'un cas de test.
 *
 * @param ctx Contexte de test.
 * @param ok true si le test a réussi.
 * @param label Description courte du test.
 */
static void report_test(test_ctx_t *ctx, bool ok, const char *label) {
    if (ok) {
        printf("[OK]    %s\n", label);
    } else {
        printf("[ECHEC] %s\n", label);
        ctx->failures++;
    }
}

/**
 * @brief Teste l'upload réussi d'un fichier de taille donnée et vérifie son contenu.
 *
 * @param ctx Contexte de test.
 * @param size Taille du fichier en octets.
 * @param remote_rel Chemin relatif sur le serveur.
 * @param seed Graine de génération.
 * @param label Libellé affiché.
 */
static void test_upload_valid_size(test_ctx_t *ctx,
                                   size_t size,
                                   const char *remote_rel,
                                   uint8_t seed,
                                   const char *label) {
    char local_path[4096];
    char server_path[4096];
    snprintf(local_path, sizeof(local_path), "%s/src_%zu_%u.bin",
             ctx->tmp_dir, size, (unsigned int)seed);
    snprintf(server_path, sizeof(server_path), "%s/%s", ctx->root_dir, remote_rel);

    if (generate_local_file(local_path, size, seed) < 0) {
        report_test(ctx, false, label);
        return;
    }

    int fd = connect_and_auth(ctx);
    if (fd < 0) {
        report_test(ctx, false, label);
        return;
    }

    uint8_t st1 = 0xFFu;
    uint8_t st2 = 0xFFu;
    bool ok = false;

    if (send_upload_request(fd, 0u, remote_rel, &st1) == 0 &&
        st1 == (uint8_t)status_ok &&
        trf_send_file(fd, local_path, false, NULL, NULL) == 0 &&
        net_recv_all(fd, &st2, sizeof(st2)) == (ssize_t)sizeof(st2) &&
        st2 == (uint8_t)status_ok &&
        files_are_identical(local_path, server_path)) {
        ok = true;
    }

    close_session_cleanly(&fd);
    report_test(ctx, ok, label);
}

/**
 * @brief Teste les refus avant transfert (Réponse 1) et la continuité de la session.
 *
 * @param ctx Contexte de test.
 */
static void test_refusals_and_session_sync(test_ctx_t *ctx) {
    int fd = connect_and_auth(ctx);
    if (fd < 0) {
        report_test(ctx, false, "Connexion pour tests de refus");
        return;
    }

    uint8_t st = 0xFFu;

    /* 1. Dossier parent inexistant -> status_err_noent */
    bool ok_noent = (send_upload_request(fd, 0u, "dossier_inexistant/fichier.txt", &st) == 0 &&
                     st == (uint8_t)status_err_noent);
    report_test(ctx, ok_noent, "Destination dans un dossier inexistant -> status_err_noent");

    /* 2. Traversée "../x" -> status_err_perm et aucun fichier hors racine */
    char outside_path[4096];
    snprintf(outside_path, sizeof(outside_path), "%s/evasion_upload.txt", ctx->tmp_dir);
    (void)unlink(outside_path);

    st = 0xFFu;
    bool ok_dotdot = (send_upload_request(fd, 0u, "../evasion_upload.txt", &st) == 0 &&
                      st == (uint8_t)status_err_perm &&
                      access(outside_path, F_OK) != 0);
    report_test(ctx, ok_dotdot, "Chemin '../evasion_upload.txt' -> status_err_perm et rien hors racine");

    /* 3. Chemin absolu -> status_err_perm */
    st = 0xFFu;
    bool ok_abs = (send_upload_request(fd, 0u, "/etc/passwd", &st) == 0 &&
                   st == (uint8_t)status_err_perm);
    report_test(ctx, ok_abs, "Chemin absolu '/etc/passwd' -> status_err_perm");

    /* 4. Destination qui est un dossier existant -> status_err_perm */
    char sub_dir[4096];
    snprintf(sub_dir, sizeof(sub_dir), "%s/sous_dossier", ctx->root_dir);
    (void)mkdir(sub_dir, 0755);

    st = 0xFFu;
    bool ok_dir = (send_upload_request(fd, 0u, "sous_dossier", &st) == 0 &&
                   st == (uint8_t)status_err_perm);
    report_test(ctx, ok_dir, "Destination existante qui est un dossier -> status_err_perm");

    /* 5. Destination qui est un lien symbolique -> status_err_perm */
    char link_path[4096];
    char link_target[4096];
    snprintf(link_path, sizeof(link_path), "%s/lien_interdit", ctx->root_dir);
    snprintf(link_target, sizeof(link_target), "%s/cible_externe.txt", ctx->tmp_dir);
    (void)unlink(link_path);
    (void)unlink(link_target);
    bool symlink_created = (symlink(link_target, link_path) == 0);

    st = 0xFFu;
    bool ok_sym = (symlink_created &&
                   send_upload_request(fd, 0u, "lien_interdit", &st) == 0 &&
                   st == (uint8_t)status_err_perm &&
                   access(link_target, F_OK) != 0);
    report_test(ctx, ok_sym, "Destination existante qui est un lien symbolique -> status_err_perm");

    /* 6. flags = 1 (compression non supportée) -> status_err_io */
    st = 0xFFu;
    bool ok_flags = (send_upload_request(fd, (uint8_t)cmd_flag_compress, "test_flag.txt", &st) == 0 &&
                     st == (uint8_t)status_err_io);
    report_test(ctx, ok_flags, "Drapeau flags = 1 -> status_err_io");

    /* 7. Commande valide sur la MÊME session après tous ces refus */
    char local_ok[4096];
    char server_ok[4096];
    snprintf(local_ok, sizeof(local_ok), "%s/apres_refus.bin", ctx->tmp_dir);
    snprintf(server_ok, sizeof(server_ok), "%s/sous_dossier/apres_refus.bin", ctx->root_dir);

    bool ok_sync = false;
    uint8_t st1 = 0xFFu;
    uint8_t st2 = 0xFFu;
    if (generate_local_file(local_ok, 512, 0x5Au) == 0 &&
        send_upload_request(fd, 0u, "sous_dossier/apres_refus.bin", &st1) == 0 &&
        st1 == (uint8_t)status_ok &&
        trf_send_file(fd, local_ok, false, NULL, NULL) == 0 &&
        net_recv_all(fd, &st2, sizeof(st2)) == (ssize_t)sizeof(st2) &&
        st2 == (uint8_t)status_ok &&
        files_are_identical(local_ok, server_ok)) {
        ok_sync = true;
    }
    report_test(ctx, ok_sync, "Upload valide sur la meme session apres refus (synchronisation)");

    close_session_cleanly(&fd);
}

/**
 * @brief Construit et envoie un chunk brut (20 octets d'en-tête + payload).
 *
 * @param fd Descripteur de socket.
 * @param seq Numéro de séquence du chunk.
 * @param flags Drapeaux du chunk (chunk_flag_last, etc.).
 * @param payload Données utiles.
 * @param payload_len Taille des données utiles.
 * @param corrupt_crc Si true, inverse le CRC32 pour provoquer un rejet.
 * @return 0 en cas de succès d'envoi, -1 sinon.
 */
static int send_raw_chunk(int fd,
                          uint32_t seq,
                          uint8_t flags,
                          const uint8_t *payload,
                          uint32_t payload_len,
                          bool corrupt_crc) {
    uint8_t header[PROTO_CHUNK_HEADER_LEN];
    memset(header, 0, sizeof(header));

    uint32_t net_magic = htonl(PROTO_CHUNK_MAGIC);
    uint32_t net_seq = htonl(seq);
    uint32_t net_len = htonl(payload_len);
    uint32_t crc = compute_crc32(payload, payload_len);
    if (corrupt_crc) {
        crc ^= 0xFFFFFFFFu;
    }
    uint32_t net_crc = htonl(crc);

    memcpy(header + 0, &net_magic, 4);
    memcpy(header + 4, &net_seq, 4);
    memcpy(header + 8, &net_len, 4);
    header[12] = flags;
    memcpy(header + 16, &net_crc, 4);

    if (net_send_all(fd, header, sizeof(header)) != (ssize_t)sizeof(header)) {
        return -1;
    }
    if (payload_len > 0 &&
        net_send_all(fd, payload, payload_len) != (ssize_t)payload_len) {
        return -1;
    }
    return 0;
}

/**
 * @brief Teste une coupure brutale au milieu de l'envoi puis la survie du serveur.
 *
 * @param ctx Contexte de test.
 */
static void test_mid_transfer_disconnect(test_ctx_t *ctx) {
    int fd = connect_and_auth(ctx);
    if (fd < 0) {
        report_test(ctx, false, "Connexion pour test coupure milieu transfert");
        return;
    }

    uint8_t st1 = 0xFFu;
    uint8_t partial_data[1024];
    memset(partial_data, 0xAB, sizeof(partial_data));

    /* Envoi d'un chunk non final (flags = 0), puis fermeture brutale de la socket */
    bool sent = (send_upload_request(fd, 0u, "interrompu.bin", &st1) == 0 &&
                 st1 == (uint8_t)status_ok &&
                 send_raw_chunk(fd, 0u, 0u, partial_data, sizeof(partial_data), false) == 0);
    net_close_socket(&fd);

    /* Courte pause pour laisser le serveur détecter l'EOF et nettoyer .part */
    struct timespec ts = {0, 50000000L};
    nanosleep(&ts, NULL);

    char target_file[4096];
    snprintf(target_file, sizeof(target_file), "%s/interrompu.bin", ctx->root_dir);

    bool no_target = (access(target_file, F_OK) != 0);
    bool no_part = verify_no_part_files(ctx->root_dir);

    /* Vérifier que le serveur accepte immédiatement le client suivant */
    int fd_next = connect_and_auth(ctx);
    bool next_ok = (fd_next >= 0);
    close_session_cleanly(&fd_next);

    report_test(ctx, sent && no_target && no_part && next_ok,
                "Deconnexion brutale en plein upload : pas de .part et client suivant accepte");
}

/**
 * @brief Teste l'envoi d'un chunk avec CRC32 corrompu.
 *
 * @param ctx Contexte de test.
 */
static void test_corrupted_crc(test_ctx_t *ctx) {
    int fd = connect_and_auth(ctx);
    if (fd < 0) {
        report_test(ctx, false, "Connexion pour test CRC corrompu");
        return;
    }

    uint8_t st1 = 0xFFu;
    uint8_t st2 = 0xFFu;
    uint8_t payload[256];
    memset(payload, 0x42, sizeof(payload));

    bool got_err = false;
    bool session_closed = false;

    if (send_upload_request(fd, 0u, "crc_faux.bin", &st1) == 0 &&
        st1 == (uint8_t)status_ok &&
        send_raw_chunk(fd, 0u, (uint8_t)chunk_flag_last, payload, sizeof(payload), true) == 0 &&
        net_recv_all(fd, &st2, sizeof(st2)) == (ssize_t)sizeof(st2) &&
        st2 == (uint8_t)status_err_io) {
        got_err = true;
        /* Vérifier que le serveur ferme bien la session immédiatement après l'erreur */
        uint8_t eof_byte = 0;
        ssize_t r = net_recv_all(fd, &eof_byte, sizeof(eof_byte));
        session_closed = (r <= 0);
    }

    net_close_socket(&fd);

    char target_file[4096];
    snprintf(target_file, sizeof(target_file), "%s/crc_faux.bin", ctx->root_dir);

    bool no_target = (access(target_file, F_OK) != 0);
    bool no_part = verify_no_part_files(ctx->root_dir);

    report_test(ctx, got_err && session_closed && no_target && no_part,
                "Chunk avec CRC faux -> erreur, fermeture session, aucun .part ni fichier partiel");
}

int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "Usage: %s <host> <port> <password> <root_dir> <tmp_dir>\n", argv[0]);
        return 2;
    }

    long parsed_port = strtol(argv[2], NULL, 10);
    if (parsed_port <= 0 || parsed_port > 65535) {
        fprintf(stderr, "Port invalide : %s\n", argv[2]);
        return 2;
    }

    test_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.host = argv[1];
    ctx.port = (uint16_t)parsed_port;
    ctx.password = argv[3];
    ctx.root_dir = argv[4];
    ctx.tmp_dir = argv[5];

    /* 1. Uploads de tailles variées (0, 1, 16384, 40000 octets et 3 Mo) */
    test_upload_valid_size(&ctx, 0u, "vide.bin", 0x11u, "Upload fichier 0 octet");
    test_upload_valid_size(&ctx, 1u, "un_octet.bin", 0x22u, "Upload fichier 1 octet");
    test_upload_valid_size(&ctx, 16384u, "exact_chunk.bin", 0x33u, "Upload fichier 16384 octets (1 chunk plein)");
    test_upload_valid_size(&ctx, 40000u, "multi_chunks.bin", 0x44u, "Upload fichier 40000 octets");
    test_upload_valid_size(&ctx, 3u * 1024u * 1024u, "gros_3mo.bin", 0x55u, "Upload fichier 3 Mo");

    /* 2. Écrasement d'un fichier existant (un_octet.bin remplacé par un nouveau contenu) */
    test_upload_valid_size(&ctx, 2048u, "un_octet.bin", 0x99u, "Ecrasement d'un fichier existant");

    /* 3. Refus protocolaires et continuité de session */
    test_refusals_and_session_sync(&ctx);

    /* 4. Coupure en plein transfert */
    test_mid_transfer_disconnect(&ctx);

    /* 5. CRC32 invalide */
    test_corrupted_crc(&ctx);

    printf("\nBilan : %d echec(s).\n", ctx.failures);
    return (ctx.failures == 0) ? 0 : 1;
}