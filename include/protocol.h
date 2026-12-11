#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>

/**
 * @file protocol.h
 * @brief Contrat du protocole applicatif client/serveur, partagé par les 4 modules.
 *
 * Toutes les valeurs entières multi-octets circulent en big-endian
 * (ordre réseau : htons/htonl à l'envoi, ntohs/ntohl à la réception).
 */

/** @brief Taille maximale autorisée (en octets) pour le mot de passe transmis. */
#define PROTO_MAX_PASS_LEN 256

/** @brief Taille maximale (en octets) d'un chemin relatif transmis. */
#define PROTO_MAX_PATH_LEN 4096

/**
 * @brief Codes de commande (1 octet) envoyés par le client.
 */
enum proto_cmd {
    cmd_auth = 0x01,     /**< Authentification (obligatoire en premier). */
    cmd_list = 0x02,     /**< Liste le contenu d'un chemin relatif à --root. */
    cmd_upload = 0x03,   /**< Envoi d'un fichier ou dossier vers le serveur. */
    cmd_download = 0x04, /**< Téléchargement d'un fichier ou dossier. */
    cmd_remove = 0x05,   /**< Suppression d'un élément sur le serveur. */
    cmd_quit = 0x06      /**< Fermeture propre de la session. */
};

/**
 * @brief Codes de statut (1 octet) renvoyés par le serveur.
 */
enum proto_status {
    status_ok = 0x00,         /**< Succès. */
    status_err_auth = 0x01,   /**< Mot de passe refusé. */
    status_err_io = 0x02,     /**< Erreur d'entrée/sortie côté serveur. */
    status_err_noent = 0x03,  /**< Élément introuvable. */
    status_err_perm = 0x04    /**< Droits insuffisants ou chemin interdit. */
};

/**
 * @brief Drapeaux (1 octet) des commandes upload et download.
 */
enum proto_cmd_flags {
    cmd_flag_compress = 0x01, /**< Bit 0 : transfert compressé. */
    cmd_flag_dir = 0x02       /**< Bit 1 : l'élément est un dossier. */
};

/** @brief Longueur maximale (en octets) du nom d'une entrée de listing. */
#define PROTO_MAX_NAME_LEN 255

/**
 * @brief Type d'une entrée dans la réponse à cmd_list (1 octet).
 */
enum proto_entry_type {
    entry_file = 0x00, /**< Fichier régulier. */
    entry_dir = 0x01   /**< Dossier. */
};

/*
 * ---- Réponse à cmd_list ----
 * Le serveur répond : status_ok (1 octet), puis count (uint32_t), puis count
 * entrées, chacune au format :
 *   type      : 1 octet (enum proto_entry_type)
 *   size      : uint64_t (taille en octets, 0 pour un dossier)
 *   name_len  : uint16_t (1 à PROTO_MAX_NAME_LEN)
 *   name      : name_len octets (sans '\0')
 *
 * ---- Réponse à cmd_download ----
 * Le serveur répond : status_ok (1 octet), puis total_size (uint64_t),
 * puis le flux de chunks. total_size est le nombre d'octets utiles du flux
 * de chunks qui suit (taille de l'archive si cmd_flag_compress est actif).
 * En cas d'erreur, seul le statut est envoyé, sans total_size.
 *
 * Tous les entiers sont en big-endian.
 */

/*
 * ---- Format d'un chunk ----
 * Octets  0 à  3 : magic (PROTO_CHUNK_MAGIC).
 * Octets  4 à  7 : numéro de séquence, à partir de 0 pour chaque transfert.
 * Octets  8 à 11 : taille du payload, de 0 à PROTO_CHUNK_MAX_PAYLOAD.
 * Octet  12      : flags (enum proto_chunk_flags).
 * Octets 13 à 15 : réservés, tous à zéro.
 * Octets 16 à 19 : CRC32 du payload tel qu'il est transmis.
 * Le payload commence à l'octet 20.
 */

/** @brief Constante de resynchronisation en tête de chunk ("FTPC"). */
#define PROTO_CHUNK_MAGIC 0x46545043u

/** @brief Taille de l'en-tête d'un chunk (magic, seq, len, flags, 3 réservés, crc32). */
#define PROTO_CHUNK_HEADER_LEN 20

/** @brief Taille utile maximale d'un chunk (en octets). */
#define PROTO_CHUNK_MAX_PAYLOAD 16384

/**
 * @brief Drapeaux (1 octet) de l'en-tête d'un chunk.
 */
enum proto_chunk_flags {
    chunk_flag_last = 0x01,       /**< Dernier chunk du flux. */
    chunk_flag_compressed = 0x02  /**< Payload compressé. */
};

/**
 * @brief Type d'une entrée dans le flux d'un dossier (1 octet).
 */
enum proto_archive_type {
    archive_file = 0x00, /**< Fichier : son contenu suit l'en-tête de l'entrée. */
    archive_dir = 0x01,  /**< Dossier : size vaut 0, aucun contenu. */
    archive_end = 0xFF   /**< Fin du flux : aucun autre champ ne suit. */
};

/*
 * ---- Flux d'un dossier (cmd_flag_dir) ----
 * Un dossier circule comme UN SEUL flux, découpé en chunks. Ce flux est une
 * suite d'entrées. Chaque entrée archive_file ou archive_dir a le format :
 *   type      : 1 octet (enum proto_archive_type)
 *   path_len  : uint16_t (1 à PROTO_MAX_PATH_LEN)
 *   path      : path_len octets, sans '\0'
 *   size      : uint64_t (taille du contenu ; 0 pour un dossier)
 *   contenu   : size octets (archive_file uniquement)
 * Le flux se termine par une entrée archive_end (1 octet, rien d'autre).
 *
 * Règles :
 * - path est relatif au dossier transféré (le dossier lui-même n'est pas
 *   listé), avec '/' comme séparateur. Sa destination est le chemin donné
 *   dans la requête (dest pour cmd_upload, src pour cmd_download).
 * - Un dossier est toujours listé avant son contenu.
 * - Seuls les fichiers réguliers et les dossiers sont transmis : l'émetteur
 *   ignore les liens symboliques et les autres types.
 * - Le récepteur DOIT valider chaque path avant de créer quoi que ce soit :
 *   refus d'un chemin absolu, vide, contenant un octet nul ou un composant
 *   "." ou "..", ou qui sortirait de la destination.
 * - Avec cmd_flag_compress, tout ce flux d'entrées est compressé, puis
 *   découpé en chunks (chunk_flag_compressed actif).
 * - total_size (download) est le nombre d'octets du flux de chunks à
 *   transmettre, calculé avant l'envoi.
 */

#endif /* PROTOCOL_H */