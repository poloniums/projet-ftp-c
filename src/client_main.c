#include <stdio.h>
#include <unistd.h>
#include "client.h"
#include "protocol.h"
#include "ui_ncurses.h"

static int show_listing(const cli_options_t *opts) {
    cli_entry_t *entries = NULL;
    uint32_t count = 0;
    int sock = cli_connect(opts);
    int rc;

    if (sock < 0) {
        return 2;
    }
    rc = cli_list(sock, "", &entries, &count);
    if (rc != 0) {
        fprintf(stderr, "Listing impossible (code %d)\n", rc);
        cli_disconnect(&sock);
        return rc > 0 ? 3 : 5;
    }
    for (uint32_t i=0; i<count; ++i) {
        printf("%c %12llu  %s\n", entries[i].type == entry_dir ? 'D' : 'F',
               (unsigned long long)entries[i].size, entries[i].name);
    }
    cli_free_entries(entries, count);
    cli_disconnect(&sock);
    return 0;
}

static int run_interactive(const cli_options_t *opts) {
    int sock;
    int rc;

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return show_listing(opts);
    }
    sock = cli_connect(opts);
    if (sock < 0) {
        return 2;
    }
    rc = ui_run_arcade_menu(sock, opts);
    cli_disconnect(&sock);
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    cli_options_t opts = {0};
    int ret = cli_parse_args(argc, argv, &opts);

    if (ret != 0) {
        cli_print_usage(argv[0]);
        return ret < 0 ? 1 : 0;
    }
    if (opts.action == action_interactive) {
        return run_interactive(&opts);
    }
    return cli_run_batch(&opts);
}
