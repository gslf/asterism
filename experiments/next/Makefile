OUT = ../../build/next
# The overlays and the original reference must use the pre-integration sources.
BASE = c6834f15a899811f52576109a747b6f844a12fa0
SRC = $(OUT)/$(BASE)/src
CORE = chat json gguf gpu quant tokenizer sampler threadpool diag util vision
CFLAGS = -O3 -march=native -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LIBS = -lm -lpthread -luring -ldl -lpng -lturbojpeg
SOURCES = $(addprefix $(SRC)/,$(addsuffix .c,$(CORE)))
$(OUT)/bench: bench.c common.h lab.h shortlist.c overlay.py restore.inc Makefile
	mkdir -p $(OUT)/$(BASE)
	git -C ../.. archive $(BASE) src | tar -xf - -C $(OUT)/$(BASE)
	python3 overlay.py $(SRC)
	cat $(SRC)/expert_cache.c restore.inc > $(OUT)/cache.c
	$(CC) $(CFLAGS) -I. -I$(SRC) -o $@ bench.c shortlist.c $(OUT)/engine.c $(OUT)/model_fwd.c $(OUT)/cache.c $(SOURCES) $(LIBS)

# Link the production objects built with the normal Makefile.
OBJS = $(addprefix ../../build/,$(addsuffix .o,$(CORE) engine model_fwd expert_cache quant_vnni))
$(OUT)/release: check_release.c common.h $(OBJS)
	$(CC) $(CFLAGS) -I../../src -o $@ check_release.c $(OBJS) $(LIBS)
