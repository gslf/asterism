#ifndef ASTERISM_INTERNAL_GGUF_H
#define ASTERISM_INTERNAL_GGUF_H

#include "../gguf.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include "../file_io.h"

#define GGUF_MAGIC 0x46554747u

#endif
