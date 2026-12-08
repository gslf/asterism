// `asterism chat`: the assistant in the terminal. It talks to a running `asterism serve` through the agent API,
// so its sessions are the same ones the web UI and Telegram show.
#ifndef ASTERISM_AGENT_CLI_H
#define ASTERISM_AGENT_CLI_H

int cli_main(int argc, char **argv);

#endif
