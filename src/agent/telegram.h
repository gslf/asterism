// Control from Telegram: messages go to a session, commands manage sessions, projects and asters, tool calls
// that need an OK come with Allow/Deny buttons, and the notify tool sends to the phone.
// Setup: a bot token from @BotFather in the settings, then /pair <code> to the bot (the code is in the web UI).
#ifndef ASTERISM_AGENT_TELEGRAM_H
#define ASTERISM_AGENT_TELEGRAM_H

#include <stdbool.h>

void tg_start(void);
void tg_stop(void);
bool tg_notify(const char *text);   // false when Telegram is off or not paired
char *tg_status_json(void);         // {"enabled","paired","pair_code","bot","error"} (malloc'ed)

#endif
