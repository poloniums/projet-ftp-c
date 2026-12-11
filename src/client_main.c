#include <stdio.h>
#include "client.h"

int main(int argc, char **argv) {
    cli_options_t opts = {0};
    int ret = cli_parse_args(argc, argv, &opts);

    if (ret != 0) {
        cli_print_usage(argv[0]);
        return ret < 0 ? 1 : 0;
    }
    if (opts.action == action_interactive) {
        fprintf(stderr, "Mode interactif : pas encore implemente\n");
        return 0;
    }
    return cli_run_batch(&opts);
}
