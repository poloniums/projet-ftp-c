#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "transfer.h"
#include "compress.h"
#include "network.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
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

struct transfer_progress {
    size_t done;
    size_t total;
    struct timespec previous;
};

static void report_progress(struct transfer_progress *progress, size_t length,
                            trf_progress_cb cb, void *user_data) {
    if (cb == NULL) {
        return;
    }

    struct timespec now;
    double seconds = 0.0;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        seconds = (double)(now.tv_sec - progress->previous.tv_sec)
            + (double)(now.tv_nsec - progress->previous.tv_nsec) / 1e9;
        progress->previous = now;
    }
    progress->done += length;
    cb(progress->done, progress->total,
       seconds > 0.0 ? (double)length / seconds : 0.0, user_data);
}

static int send_chunks(int sockfd, FILE *file, bool compressed,
                       trf_progress_cb cb, void *user_data) {
    struct transfer_progress progress = {0};
    struct stat stats;
    if (cb != NULL) {
        (void)clock_gettime(CLOCK_MONOTONIC, &progress.previous);
        if (fstat(fileno(file), &stats) == 0 && S_ISREG(stats.st_mode)
            && stats.st_size >= 0 && (uintmax_t)stats.st_size <= SIZE_MAX) {
            progress.total = (size_t)stats.st_size;
        }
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
        if (compressed) {
            header[12] |= chunk_flag_compressed;
        }
        write_u32(header + 16, chunk_crc32(data, length));

        if (net_send_all(sockfd, header, sizeof(header)) != (ssize_t)sizeof(header)
            || (length > 0
                && net_send_all(sockfd, data, length) != (ssize_t)length)) {
            result = -EIO;
            break;
        }

        report_progress(&progress, length, cb, user_data);
        if (last) {
            break;
        }
        sequence++;
    }

    return result;
}

static int trf_send_stream(int sockfd, FILE *file, bool compress,
                    trf_progress_cb cb, void *user_data) {
    if (!compress) {
        return send_chunks(sockfd, file, false, cb, user_data);
    }
    FILE *compressed = tmpfile();
    if (compressed == NULL) {
        return -errno;
    }
    int result = trf_compress_stream(file, compressed, true);
    if (result == 0 && fseek(compressed, 0, SEEK_SET) != 0) {
        result = -errno;
    }
    if (result == 0) {
        result = send_chunks(sockfd, compressed, true, cb, user_data);
    }
    fclose(compressed);
    return result;
}

int trf_send_file(int sockfd, const char *local_path, bool compress,
                  trf_progress_cb cb, void *user_data) {
    if (sockfd < 0 || local_path == NULL) {
        return -EINVAL;
    }
    FILE *file = fopen(local_path, "rb");
    if (file == NULL) {
        return -errno;
    }
    int result = trf_send_stream(sockfd, file, compress, cb, user_data);
    fclose(file);
    return result;
}

static int trf_recv_stream(int sockfd, FILE *file,
                    trf_progress_cb cb, void *user_data) {
    struct transfer_progress progress = {0};
    if (cb != NULL) {
        (void)clock_gettime(CLOCK_MONOTONIC, &progress.previous);
    }
    FILE *packed = NULL;
    bool compressed = false;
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
            || (flags & ~(chunk_flag_last | chunk_flag_compressed)) != 0
            || (length == 0 && !(flags & chunk_flag_last))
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

        bool chunk_compressed = (flags & chunk_flag_compressed) != 0;
        if (sequence == 0 && chunk_compressed) {
            compressed = true;
            packed = tmpfile();
            if (packed == NULL) {
                result = -errno;
                break;
            }
        }
        if (chunk_compressed != compressed) {
            result = -EPROTO;
            break;
        }
        FILE *output = compressed ? packed : file;
        if (length > 0 && fwrite(data, 1, length, output) != length) {
            result = -EIO;
            break;
        }

        report_progress(&progress, length, cb, user_data);
        if (flags & chunk_flag_last) {
            break;
        }
        sequence++;
    }

    if (packed != NULL) {
        if (result == 0 && fseek(packed, 0, SEEK_SET) != 0) {
            result = -errno;
        }
        if (result == 0) {
            result = trf_compress_stream(packed, file, false);
        }
        fclose(packed);
    }
    return result;
}

int trf_recv_file(int sockfd, const char *dest_path,
                  trf_progress_cb cb, void *user_data) {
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

    int result = trf_recv_stream(sockfd, file, cb, user_data);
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

static char *join_path(const char *parent, const char *name) {
    size_t size = strlen(parent) + strlen(name) + 2;
    char *path = malloc(size);
    if (path != NULL) {
        snprintf(path, size, "%s/%s", parent, name);
    }
    return path;
}

static int copy_bytes(FILE *input, FILE *output, uint64_t remaining) {
    unsigned char data[PROTO_CHUNK_MAX_PAYLOAD];
    while (remaining > 0) {
        size_t length = remaining > sizeof(data) ? sizeof(data) : (size_t)remaining;
        if (fread(data, 1, length, input) != length
            || fwrite(data, 1, length, output) != length) {
            return -EIO;
        }
        remaining -= length;
    }
    return 0;
}

static int pack_directory(FILE *archive, const char *root, const char *prefix);

static int pack_entry(FILE *archive, const char *root, const char *relative) {
    size_t length = strlen(relative);
    if (length > PROTO_MAX_PATH_LEN || length > UINT16_MAX) {
        return -ENAMETOOLONG;
    }

    char *path = join_path(root, relative);
    if (path == NULL) {
        return -ENOMEM;
    }
    struct stat stats;
    int result = lstat(path, &stats) == 0 ? 0 : -errno;
    if (result != 0 || (!S_ISDIR(stats.st_mode) && !S_ISREG(stats.st_mode))) {
        free(path);
        return result;
    }

    bool directory = S_ISDIR(stats.st_mode);
    FILE *source = NULL;
    if (!directory) {
        int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) {
            result = -errno;
        } else if (fstat(fd, &stats) != 0 || !S_ISREG(stats.st_mode) || stats.st_size < 0) {
            close(fd);
            result = -EIO;
        } else {
            source = fdopen(fd, "rb");
            if (source == NULL) {
                result = -errno;
                close(fd);
            }
        }
    }

    uint64_t size = directory ? 0 : (uint64_t)stats.st_size;
    uint64_t net_size = net_htonll(size);
    uint16_t net_length = htons((uint16_t)length);
    if (result == 0
        && (fputc(directory ? archive_dir : archive_file, archive) == EOF
            || fwrite(&net_length, sizeof(net_length), 1, archive) != 1
            || fwrite(relative, 1, length, archive) != length
            || fwrite(&net_size, sizeof(net_size), 1, archive) != 1)) {
        result = -EIO;
    }
    if (result == 0) {
        result = directory ? pack_directory(archive, root, relative)
                           : copy_bytes(source, archive, size);
    }
    if (source != NULL) {
        fclose(source);
    }
    free(path);
    return result;
}

static int pack_directory(FILE *archive, const char *root, const char *prefix) {
    char *path = prefix != NULL ? join_path(root, prefix) : strdup(root);
    if (path == NULL) {
        return -ENOMEM;
    }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    free(path);
    if (fd < 0) {
        return -errno;
    }
    DIR *dir = fdopendir(fd);
    if (dir == NULL) {
        int result = -errno;
        close(fd);
        return result;
    }

    int result = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (entry == NULL) {
            result = -errno;
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *relative = prefix != NULL ? join_path(prefix, entry->d_name)
                                        : strdup(entry->d_name);
        if (relative == NULL) {
            result = -ENOMEM;
            break;
        }
        result = pack_entry(archive, root, relative);
        free(relative);
        if (result != 0) {
            break;
        }
    }
    closedir(dir);
    return result;
}

static bool valid_relative_path(const char *path, size_t length) {
    if (length == 0 || memchr(path, '\0', length) != NULL) {
        return false;
    }
    size_t start = 0;
    for (size_t i = 0; i <= length; ++i) {
        if (i != length && path[i] != '/') {
            continue;
        }
        size_t component = i - start;
        if (component == 0
            || (component == 1 && path[start] == '.')
            || (component == 2 && path[start] == '.' && path[start + 1] == '.')) {
            return false;
        }
        start = i + 1;
    }
    return true;
}

static int unpack_entry(FILE *archive, const char *root, int type) {
    uint16_t net_length;
    uint64_t net_size;
    char relative[PROTO_MAX_PATH_LEN + 1];

    if (type != archive_file && type != archive_dir) {
        return -EPROTO;
    }
    if (fread(&net_length, sizeof(net_length), 1, archive) != 1) {
        return -EPROTO;
    }
    size_t length = ntohs(net_length);
    if (length > PROTO_MAX_PATH_LEN
        || fread(relative, 1, length, archive) != length
        || !valid_relative_path(relative, length)
        || fread(&net_size, sizeof(net_size), 1, archive) != 1) {
        return -EPROTO;
    }
    relative[length] = '\0';
    uint64_t size = net_ntohll(net_size);
    if (type == archive_dir && size != 0) {
        return -EPROTO;
    }

    char *path = join_path(root, relative);
    if (path == NULL) {
        return -ENOMEM;
    }
    int result = 0;
    if (type == archive_dir) {
        result = mkdir(path, 0755) == 0 ? 0 : -errno;
    } else {
        FILE *file = fopen(path, "wbx");
        if (file == NULL) {
            result = -errno;
        } else {
            result = copy_bytes(archive, file, size);
            if (fclose(file) != 0 && result == 0) {
                result = -EIO;
            }
        }
    }
    free(path);
    return result;
}

static int remove_entry(const char *path, const struct stat *stats,
                        int type, struct FTW *walk) {
    (void)stats;
    (void)type;
    (void)walk;
    return remove(path);
}

int trf_send_dir(int sockfd, const char *path, bool compress,
                 trf_progress_cb cb, void *user_data) {
    if (sockfd < 0 || path == NULL) {
        return -EINVAL;
    }
    FILE *archive = tmpfile();
    if (archive == NULL) {
        return -errno;
    }

    int result = pack_directory(archive, path, NULL);
    if (result == 0
        && (fputc(archive_end, archive) == EOF || fseek(archive, 0, SEEK_SET) != 0)) {
        result = -EIO;
    }
    if (result == 0) {
        result = trf_send_stream(sockfd, archive, compress, cb, user_data);
    }
    fclose(archive);
    return result;
}

int trf_recv_dir(int sockfd, const char *path,
                 trf_progress_cb cb, void *user_data) {
    if (sockfd < 0 || path == NULL || *path == '\0') {
        return -EINVAL;
    }

    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') {
        --length;
    }
    const char suffix[] = ".part.XXXXXX";
    char *dest = strndup(path, length);
    char *temp = malloc(length + sizeof(suffix));
    if (dest == NULL || temp == NULL) {
        free(dest);
        free(temp);
        return -ENOMEM;
    }
    memcpy(temp, dest, length);
    memcpy(temp + length, suffix, sizeof(suffix));

    FILE *archive = tmpfile();
    if (archive == NULL) {
        int result = -errno;
        free(dest);
        free(temp);
        return result;
    }
    int result = trf_recv_stream(sockfd, archive, cb, user_data);
    if (result == 0 && fseek(archive, 0, SEEK_SET) != 0) {
        result = -errno;
    }

    bool created = false;
    if (result == 0) {
        created = mkdtemp(temp) != NULL;
        if (!created) {
            result = -errno;
        }
    }
    while (result == 0) {
        int type = fgetc(archive);
        if (type == archive_end) {
            if (fgetc(archive) != EOF || ferror(archive)) {
                result = -EPROTO;
            }
            break;
        }
        result = unpack_entry(archive, temp, type);
    }

    if (result == 0 && rename(temp, dest) != 0) {
        result = -errno;
    }
    if (result != 0 && created) {
        (void)nftw(temp, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
    fclose(archive);
    free(dest);
    free(temp);
    return result;
}
