OUT = ../../build/drift
include ../reference.mk
.DEFAULT_GOAL := $(OUT)/measure
CORE = engine chat json gguf gpu quant quant_vnni tokenizer sampler threadpool expert_cache diag util vision
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
$(OUT)/measure: Makefile measure.c observe.h observe.c hooks.patch $(REFERENCE)
	mkdir -p $(OUT)
	cp $(SRC)/model_fwd.c $(OUT)
	patch --batch --fuzz=0 -d $(OUT) -p1 < hooks.patch
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ measure.c observe.c $(OUT)/model_fwd.c \
	    $(addprefix $(SRC)/,$(addsuffix .c,$(CORE))) -lm -lpthread -luring -ldl -lpng -lturbojpeg

.PHONY: prefetch
prefetch: $(OUT)/prefetch
$(OUT)/prefetch: Makefile prefetch.c prefetch.patch $(REFERENCE)
	mkdir -p $(OUT)
	cp $(SRC)/model_fwd.c $(OUT)/test_fwd.c
	patch --batch --fuzz=0 -d $(OUT) -p1 < prefetch.patch
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ prefetch.c $(OUT)/test_fwd.c \
	    $(addprefix $(SRC)/,$(addsuffix .c,$(CORE))) -lm -lpthread -luring -ldl -lpng -lturbojpeg
