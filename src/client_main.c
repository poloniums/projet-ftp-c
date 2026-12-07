#include <stdio.h>
#include "client.h"

int main(int argc, char **argv) {
    cli_options_t opts = {0};
    int ret = cli_parse_args(argc, argv, &opts);

    if (ret != 0) {
        cli_print_usage(argv[0]);
        return ret < 0 ? 1 : 0;
    }
    printf("serveur=%s port=%d action=%d compress=%d\n",
           opts.server, opts.port, opts.action, opts.compress);
    return 0;
}
