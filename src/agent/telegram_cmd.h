// Between telegram.c (Bot API transport, polling, pairing) and telegram_cmd.c (commands and the event mirror).
#ifndef ASTERISM_AGENT_TELEGRAM_CMD_H
#define ASTERISM_AGENT_TELEGRAM_CMD_H

#include <stdbool.h>

#include "../json.h"

// transport, to the paired user
long long tg_send(const char *text, const char *keyboard);   // returns the message id, 0 on failure
void tg_edit(long long message_id, const char *text, const char *keyboard);
void tg_answer(const char *callback_id, const char *text);
bool tg_download(const char *file_id, const char *dest);

// commands and messages from the paired user
void tgc_message(const jval *msg);
void tgc_callback(const jval *cb);
// thread: mirrors the agent's events to the phone until *(volatile int *)stop
void *tgc_watch(void *stop);

#endif
