#ifndef TRANSFER_H
#define TRANSFER_H

/**
 * @file transfer.h
 * @brief Envoi et réception de fichiers sous forme de chunks binaires.
 *
 * Le format des chunks (en-tête, CRC32, drapeaux) est défini dans protocol.h.
 * Les fonctions ne gèrent que le flux de chunks : l'authentification et les
 * commandes (cmd_upload, cmd_download) sont traitées par le client et le
 * serveur.
 */

#include <stdbool.h>
#include <stddef.h>

/**
 * @brief Callback de progression d'un transfert.
 *
 * Doit être appelé après chaque chunk traité, pour alimenter l'interface et
 * les animations.
 *
 * @param bytes_done Nombre d'octets déjà transférés.
 * @param bytes_total Nombre total d'octets attendus (0 si inconnu).
 * @param instant_speed Débit instantané, en octets par seconde.
 * @param user_data Contexte fourni par l'appelant lors du transfert.
 */
typedef void (*trf_progress_cb)(size_t bytes_done, size_t bytes_total,
                                double instant_speed, void *user_data);

/**
 * @brief Envoie un fichier régulier sous forme de chunks.
 *
 * Le fichier est lu par blocs, sans être chargé entièrement en mémoire. Le
 * dernier chunk porte le drapeau chunk_flag_last.
 *
 * @param sockfd Socket connectée, déjà authentifiée.
 * @param local_path Chemin du fichier à envoyer (non NULL).
 * @param compress Compression demandée (flux zlib si vrai).
 * @param cb Callback de progression, peut être NULL (aucune notification).
 * @param user_data Contexte transmis au callback.
 * @return 0 en cas de succès, ou un code -errno en cas d'erreur.
 */
int trf_send_file(int sockfd, const char *local_path, bool compress,
                  trf_progress_cb cb, void *user_data);

/**
 * @brief Reçoit un fichier envoyé sous forme de chunks.
 *
 * Les données sont écrites dans un fichier temporaire, renommé en dest_path
 * seulement si tous les chunks sont valides. En cas d'erreur, la destination
 * n'est pas modifiée et le flux restant n'est plus synchronisé : l'appelant
 * doit alors fermer la session.
 *
 * @param sockfd Socket connectée, déjà authentifiée.
 * @param dest_path Chemin du fichier à créer (non NULL).
 * @param cb Callback de progression, peut être NULL (aucune notification).
 * @param user_data Contexte transmis au callback.
 * @return 0 en cas de succès, ou un code -errno en cas d'erreur.
 */
int trf_recv_file(int sockfd, const char *dest_path,
                  trf_progress_cb cb, void *user_data);

/** @brief Envoie les entrées d'un dossier au format de protocol.h. */
int trf_send_dir(int sockfd, const char *path, bool compress,
                 trf_progress_cb cb, void *user_data);

/** @brief Reçoit un dossier dans une destination neuve ou vide. */
int trf_recv_dir(int sockfd, const char *path,
                 trf_progress_cb cb, void *user_data);

#endif /* TRANSFER_H */
