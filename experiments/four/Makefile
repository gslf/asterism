OUT = ../../build/four
include ../reference.mk
.DEFAULT_GOAL := $(OUT)/cal
CORE = engine chat json gguf gpu quant quant_vnni tokenizer sampler threadpool expert_cache diag util vision
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LIBS = -lm -lpthread -luring -ldl -lpng -lturbojpeg
SOURCES = $(addprefix $(SRC)/,$(addsuffix .c,$(CORE)))
$(OUT)/cal: cal.c common.h Makefile $(REFERENCE)
	mkdir -p $(OUT)
	sed -e '/^#include "vmath.h"/a extern void capture(int,int,const float*);' -e '/if (dump) { fwrite(e->X/i\        capture(l,n,e->X);' $(SRC)/model_fwd.c > $(OUT)/cal_fwd.c
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ cal.c $(OUT)/cal_fwd.c $(SOURCES) $(LIBS)

.PHONY: bench
bench: $(OUT)/bench
$(OUT)/bench: bench.c common.h variants.c variants.h variants.patch Makefile $(REFERENCE)
	mkdir -p $(OUT)
	cp $(SRC)/model_fwd.c $(OUT)/bench_fwd.c
	patch --batch --fuzz=0 -d $(OUT) -p1 < variants.patch
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ bench.c variants.c $(OUT)/bench_fwd.c $(SOURCES) $(LIBS)
