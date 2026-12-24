#ifndef ASTERISM_GPU_INTERNAL_H
#define ASTERISM_GPU_INTERNAL_H

#include "../gpu.h"
#include "../cuda_head.h"
#include "../util.h"
#ifdef _WIN32
#include <windows.h>
typedef HMODULE module;
#define symbol GetProcAddress
#define unload FreeLibrary
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
typedef void *module;
#define symbol dlsym
#define unload dlclose
#endif

module gpu_load_module(void);

#endif
