#ifndef ASTERISM_INTERNAL_RT_H
#define ASTERISM_INTERNAL_RT_H

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#undef EV_RING
typedef struct { HANDLE process, job; } child;
#else
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
typedef struct { int pid; } child;
#endif
#include <pthread.h>
#include <stdatomic.h>
#include "../runtime.h"
#include "../monitor.h"
#include "../fetch.h"
#include "../hardware.h"
#include "../util.h"
#include "../agent/agent.h"
#include "../agent/events.h"
#include "../agent/hclient.h"
#include "../agent/night.h"
#include "../agent/os.h"
#include "../agent/run.h"
#include "../agent/store.h"

typedef struct {
    const char *engine, *custom;
    const jval *model;
    footprint cost;
    int64_t before_ram, before_vram;
    char port[16], url[80];
} selection;

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t done;
    atomic_bool stopping;
    bool busy, switching;
    int clients, nargs;
    char **args, exe[4096], status[512];
    const char *worker_key;
    selection initial, current;
    // Readiness describes the requested pair during a switch. The inference
    // route can still point at the previous pair while downloads are running.
    selection target;
    enum { IDLE, PREPARING, INSTALLING, STARTING, WARMING, FAILED } stage;
    char weight_meter[4096];
    bool engine_up, model_up;
    unsigned generation;
    const char *installing;
    char progress[4200];
    child server;
    speeds measured;
    hardware available;
    double checked;
} runtime_manager;
extern runtime_manager manager;
typedef struct { runtime_action action; selection target; bool save; } task;

// process.c
bool rt_spawn(child *c, char **av);
void rt_terminate(child *c);
int rt_poll_child(child *c);
int rt_private_port(void);

// startup.c
void rt_phase(const char *text);
bool rt_helper(selection *s, char *action, child *background);
bool rt_listed(const char *data, const char *id, bool ollama);
bool rt_launch(selection *s);

// switch.c
bool rt_fits(selection *s, hardware h);
const char *rt_activate(selection next, bool save);

// runtime.c
hardware rt_capacity(bool refresh);

#endif
