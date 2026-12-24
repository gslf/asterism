#ifndef ASTERISM_INTERNAL_PLATFORM_H
#define ASTERISM_INTERNAL_PLATFORM_H

#include "../os.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#include <windows.h>
#define mkdir_one(p) mkdir(p)
#define lstat stat
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#define mkdir_one(p) mkdir(p, 0755)
extern char **environ;
#endif

#endif
