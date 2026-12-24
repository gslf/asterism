// Live events of the agent (text as the model writes it, tool calls, approvals, list changes), kept in a ring
// in memory. The web UI and the terminal follow them through /api/events; Telegram reads them in-process.
// Every event is a JSON object with a "type"; most also name their "session".
#ifndef ASTERISM_AGENT_EVENTS_H
#define ASTERISM_AGENT_EVENTS_H

#include <stdbool.h>
#include <stdint.h>

#define EV_RING 4096

// Publish an event; json is an object without "seq" (the bus adds it). Returns the event's number.
uint64_t ev_emit(const char *session, const char *json);
// Shorthand for {"type":"changed","what":what}: a list (projects, sessions, asters, settings) changed.
void ev_changed(const char *what);
void ev_forget(const char *session);   // discard replay data for a deleted session

// The next event after `after` for `session` (NULL = all), waiting up to timeout_ms.
// Returns a malloc'ed JSON text with "seq" set and stores its number in *seq; NULL on timeout, with *seq set to
// where the reader goes on from (events in between were for other sessions).
// When the reader fell behind the ring it gets {"type":"reset"} and should reload what it shows.
char *ev_next(uint64_t after, const char *session, int timeout_ms, uint64_t *seq);
uint64_t ev_last(void);

#endif
