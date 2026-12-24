OUT = ../../build/token_io
include ../reference.mk
.DEFAULT_GOAL := $(OUT)/compare
CORE = chat json gguf quant quant_vnni tokenizer sampler threadpool expert_cache diag util
LAB = bench.c packed.c adaptive.c
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
$(OUT)/compare: Makefile $(LAB) lab.h cache.inc overlay.patch $(REFERENCE)
	mkdir -p $(OUT)
	cp $(SRC)/*.h $(addprefix $(SRC)/,engine.c model_fwd.c vision.c gpu.c) $(OUT)
	patch --batch --fuzz=0 -d $(OUT) -p1 < overlay.patch
	$(CC) $(CFLAGS) -I$(OUT) -I. -I$(SRC) -o $@ $(LAB) $(addprefix $(OUT)/,engine.c model_fwd.c vision.c gpu.c) \
	    $(addprefix $(SRC)/,$(addsuffix .c,$(CORE))) -lm -lpthread -luring -ldl -lpng -lturbojpeg -lzstd

.PHONY: test
test: $(OUT)/compare
	$(CC) $(CFLAGS) -I$(OUT) -I. -I$(SRC) -o $(OUT)/test test.c adaptive.c $(SRC)/util.c -lm -lpthread
	$(OUT)/test
