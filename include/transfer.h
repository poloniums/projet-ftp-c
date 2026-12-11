#ifndef TRANSFER_H
#define TRANSFER_H

#include <stdbool.h>
#include <stddef.h>

typedef void (*trf_progress_cb)(size_t bytes_done, size_t bytes_total,
                                double instant_speed, void *user_data);

int trf_send_file(int sockfd, const char *local_path, bool compress,
                  trf_progress_cb cb, void *user_data);

int trf_recv_file(int sockfd, const char *dest_path,
                  trf_progress_cb cb, void *user_data);

#endif