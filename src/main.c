// Dispatch terminal commands.
#define _GNU_SOURCE
#include "commands/internal.h"

int main(int argc, char **argv) {
    if (argc < 2) { cmd_usage(); return 1; }
    const char *cmd = argv[1];
    argc--;
    argv++;
    if (!strcmp(cmd, "__worker") && argc >= 6) return cmd_worker(argc, argv);
    if (!strcmp(cmd, "__backend") && (argc == 6 || argc == 7))
        return backend_helper(argv[1], argv[2], argv[3], argv[4], !strcmp(argv[5], "cuda"), argv[6]);
    if (!strcmp(cmd, "--version")) { puts(ASTERISM_VERSION); return 0; }
    if (!strcmp(cmd, "launch") || !strcmp(cmd, "stop") || !strcmp(cmd, "restart")) {
        if (argc != 1) { fprintf(stderr, "usage: asterism %s\n", cmd); return 1; }
        return desktop_command(cmd);
    }
    if (!strcmp(cmd, "serve")) return cmd_serve(argc, argv);
    if (!strcmp(cmd, "chat")) return cli_main(argc, argv);
    if (!strcmp(cmd, "run")) return cmd_run(argc, argv, false);
    if (!strcmp(cmd, "bench")) return cmd_run(argc, argv, true);
    if (!strcmp(cmd, "download") || !strcmp(cmd, "models") || !strcmp(cmd, "backend")) return cmd_download(argc, argv);
    if (!strcmp(cmd, "convert")) return cmd_convert(argc, argv);
    if (!strcmp(cmd, "info")) return cmd_info(argc, argv);
    if (!strcmp(cmd, "dump")) return cmd_dump(argc, argv);
    cmd_usage();
    return 1;
}
