OUT = ../../build/next
include ../reference.mk
.DEFAULT_GOAL := $(OUT)/bench
CORE = chat json gguf gpu quant tokenizer sampler threadpool diag util vision
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LIBS = -lm -lpthread -luring -ldl -lpng -lturbojpeg
SOURCES = $(addprefix $(SRC)/,$(addsuffix .c,$(CORE)))
$(OUT)/bench: bench.c common.h lab.h shortlist.c overlay.py restore.inc Makefile $(REFERENCE)
	python3 overlay.py $(SRC)
	cat $(SRC)/expert_cache.c restore.inc > $(OUT)/cache.c
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ bench.c shortlist.c $(OUT)/engine.c $(OUT)/model_fwd.c $(OUT)/cache.c $(SOURCES) $(LIBS)

# Link the production objects built with the normal Makefile.
OBJS = $(addprefix ../../build/,$(addsuffix .o,$(CORE) catalog engine model_fwd expert_cache quant_vnni))
MODULES = engine forward cache chat vision tokenizer quant diag gguf gpu threadpool
OBJS += $(patsubst ../../src/%.c,../../build/%.o,$(foreach m,$(MODULES),$(wildcard ../../src/$(m)/*.c)))
$(OUT)/release: check_release.c common.h $(OBJS)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I../../src -o $@ check_release.c $(OBJS) $(LIBS)
