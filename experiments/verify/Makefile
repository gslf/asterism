OUT = ../../build/verify
include ../reference.mk
.DEFAULT_GOAL := $(OUT)/paired
CORE = chat json gguf gpu tokenizer sampler threadpool expert_cache diag util vision
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LIBS = -lm -lpthread -luring -ldl -lpng -lturbojpeg
SOURCES = $(addprefix $(SRC)/,$(addsuffix .c,$(CORE)))
$(OUT)/paired: bench.c common.h lab.h shortlist.c paired.inc overlay.py Makefile $(REFERENCE)
	mkdir -p $(OUT)
	python3 overlay.py $(SRC)
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ bench.c shortlist.c $(OUT)/engine.c $(OUT)/model_fwd.c $(OUT)/quant.c $(SOURCES) $(LIBS)
.PHONY: check
check: $(OUT)/test_kernels
	$(OUT)/test_kernels
$(OUT)/test_kernels: kernels.c overlay.py paired.inc Makefile $(REFERENCE)
	mkdir -p $(OUT)
	python3 overlay.py $(SRC)
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ kernels.c $(OUT)/quant.c $(SRC)/util.c $(LIBS)
$(OUT)/bench: bench.c common.h lab.h shortlist.c overlay.py Makefile $(REFERENCE)
	mkdir -p $(OUT)
	python3 overlay.py $(SRC)
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ bench.c shortlist.c $(OUT)/engine.c $(OUT)/model_fwd.c $(SRC)/quant.c $(SOURCES) $(LIBS)
