#ifndef CLIENT_H
#define CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#define DEFAULT_PORT 2121

typedef enum {
    action_none,
    action_upload,
    action_download,
    action_remove,
    action_interactive
} cli_action_t;

typedef struct {
    char *server;
    uint16_t port;
    char *password;
    char *source;
    char **items;
    int item_count;
    cli_action_t action;
    bool compress;
} cli_options_t;

typedef struct {
    uint8_t type;
    uint64_t size;
    char *name;
} cli_entry_t;

int cli_parse_args(int argc, char **argv, cli_options_t *opts);
void cli_print_usage(const char *prog);
int cli_connect(const cli_options_t *opts);
int cli_run_batch(const cli_options_t *opts);
int cli_list(int sock, const char *path, cli_entry_t **entries,
             uint32_t *count);
void cli_free_entries(cli_entry_t *entries, uint32_t count);
void cli_disconnect(int *sock);

#endif
