#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "transfer.h"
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
#include <unistd.h>

/**
 * @brief Calcule le CRC32 (polynôme 0xEDB88320) d'un bloc de données.
 *
 * @param data Données à contrôler (peut être NULL si length vaut 0).
 * @param length Nombre d'octets à traiter.
 * @return Le CRC32 des length octets de data.
 */
static uint32_t chunk_crc32(const unsigned char *data, size_t length) {
    uint32_t crc = 0xffffffffu;

    for (size_t i=0; i<length; ++i) {
        crc ^= data[i];
        for (int bit=0; bit<8; ++bit) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xedb88320u;
            } else {
                crc >>= 1;
            }
        }
    }

    return crc ^ 0xffffffffu;
}

/**
 * @brief Écrit un entier de 32 bits en big-endian dans un tampon.
 *
 * @param dest Tampon d'au moins 4 octets (non NULL).
 * @param value Valeur en ordre hôte.
 */
static void write_u32(unsigned char *dest, uint32_t value) {
    uint32_t network_value = htonl(value);
    memcpy(dest, &network_value, sizeof(network_value));
}

/**
 * @brief Lit un entier de 32 bits big-endian depuis un tampon.
 *
 * @param src Tampon d'au moins 4 octets (non NULL).
 * @return La valeur en ordre hôte.
 */
static uint32_t read_u32(const unsigned char *src) {
    uint32_t network_value;
    memcpy(&network_value, src, sizeof(network_value));
    return ntohl(network_value);
}

/**
 * @brief Envoie un fichier régulier sous forme de chunks (mode brut).
 *
 * Le fichier est lu par blocs de PROTO_CHUNK_MAX_PAYLOAD octets, sans jamais
 * être chargé entièrement en mémoire. Le dernier chunk porte chunk_flag_last ;
 * il peut être de taille 0 si la taille du fichier est un multiple du bloc.
 *
 * @param sockfd Socket connectée, déjà authentifiée.
 * @param local_path Chemin du fichier à envoyer (non NULL).
 * @param compress Compression demandée (pas encore supportée).
 * @param cb Callback de progression (pas encore utilisé).
 * @param user_data Contexte transmis au callback.
 * @return 0 en cas de succès, ou un code -errno en cas d'erreur.
 */
int trf_send_file(int sockfd, const char *local_path, bool compress,
                  trf_progress_cb cb, void *user_data) {
    (void)cb;
    (void)user_data;

    if (sockfd < 0 || local_path == NULL) {
        return -EINVAL;
    }

    if (compress) {
        return -ENOTSUP;
    }

    FILE *file = fopen(local_path, "rb");
    if (file == NULL) {
        return -errno;
    }

    unsigned char data[PROTO_CHUNK_MAX_PAYLOAD];
    uint32_t sequence = 0;
    int result = 0;

    for (;;) {
        size_t length = fread(data, 1, sizeof(data), file);
        if (ferror(file)) {
            result = -EIO;
            break;
        }

        unsigned char header[PROTO_CHUNK_HEADER_LEN] = {0};
        bool last = feof(file) != 0;

        write_u32(header, PROTO_CHUNK_MAGIC);
        write_u32(header + 4, sequence);
        write_u32(header + 8, (uint32_t)length);
        header[12] = last ? (unsigned char)chunk_flag_last : 0;
        write_u32(header + 16, chunk_crc32(data, length));

        if (net_send_all(sockfd, header, sizeof(header)) != (ssize_t)sizeof(header)
            || (length > 0
                && net_send_all(sockfd, data, length) != (ssize_t)length)) {
            result = -EIO;
            break;
        }

        if (last) {
            break;
        }
        sequence++;
    }

    fclose(file);
    return result;
}

/**
 * @brief Reçoit un fichier envoyé sous forme de chunks (mode brut).
 *
 * Les données sont écrites dans un fichier temporaire voisin de la
 * destination, renommé seulement si tous les chunks sont valides (magic,
 * numéro de séquence, taille, octets réservés et CRC32). En cas d'erreur, le
 * fichier temporaire est supprimé et la destination n'est pas modifiée.
 * Après une erreur, le flux restant n'est plus synchronisé : l'appelant doit
 * fermer la session.
 *
 * @param sockfd Socket connectée, déjà authentifiée.
 * @param dest_path Chemin du fichier à créer (non NULL).
 * @param cb Callback de progression (pas encore utilisé).
 * @param user_data Contexte transmis au callback.
 * @return 0 en cas de succès, ou un code -errno en cas d'erreur.
 */
int trf_recv_file(int sockfd, const char *dest_path,
                  trf_progress_cb cb, void *user_data) {
    (void)cb;
    (void)user_data;

    if (sockfd < 0 || dest_path == NULL) {
        return -EINVAL;
    }

    const char suffix[] = ".part.XXXXXX";
    size_t path_length = strlen(dest_path);
    char *temp_path = malloc(path_length + sizeof(suffix));
    if (temp_path == NULL) {
        return -ENOMEM;
    }

    memcpy(temp_path, dest_path, path_length);
    memcpy(temp_path + path_length, suffix, sizeof(suffix));

    int fd = mkstemp(temp_path);
    if (fd == -1) {
        int result = -errno;
        free(temp_path);
        return result;
    }

    /* mkstemp crée le fichier en 0600 : on le met en 0644 comme un fichier ordinaire */
    if (fchmod(fd, 0644) != 0) {
        int result = -errno;
        close(fd);
        unlink(temp_path);
        free(temp_path);
        return result;
    }

    FILE *file = fdopen(fd, "wb");
    if (file == NULL) {
        int result = -errno;
        close(fd);
        unlink(temp_path);
        free(temp_path);
        return result;
    }

    unsigned char header[PROTO_CHUNK_HEADER_LEN];
    unsigned char data[PROTO_CHUNK_MAX_PAYLOAD];
    uint32_t sequence = 0;
    int result = 0;

    for (;;) {
        if (net_recv_all(sockfd, header, sizeof(header)) != (ssize_t)sizeof(header)) {
            result = -EIO;
            break;
        }

        size_t length = read_u32(header + 8);
        unsigned char flags = header[12];

        /* Rejette tout en-tête incohérent avant de lire ou d'écrire des données */
        if (read_u32(header) != PROTO_CHUNK_MAGIC
            || read_u32(header + 4) != sequence
            || length > sizeof(data)
            || (flags != 0 && flags != chunk_flag_last)
            || (length == 0 && flags != chunk_flag_last)
            || header[13] != 0 || header[14] != 0 || header[15] != 0) {
            result = -EPROTO;
            break;
        }

        if (length > 0 && net_recv_all(sockfd, data, length) != (ssize_t)length) {
            result = -EIO;
            break;
        }

        if (chunk_crc32(data, length) != read_u32(header + 16)) {
            result = -EBADMSG;
            break;
        }

        if (length > 0 && fwrite(data, 1, length, file) != length) {
            result = -EIO;
            break;
        }

        if (flags == chunk_flag_last) {
            break;
        }
        sequence++;
    }

    if (fclose(file) != 0 && result == 0) {
        result = -EIO;
    }

    if (result == 0 && rename(temp_path, dest_path) != 0) {
        result = -errno;
    }
    if (result != 0) {
        unlink(temp_path);
    }

    free(temp_path);
    return result;
}