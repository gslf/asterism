# ⁂ asterism Linux build (see CMakeLists.txt for Windows)
.DEFAULT_GOAL := all
CC      ?= gcc
ARCH    ?= -march=native
CFLAGS  ?= -O3 $(ARCH) -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LDLIBS  = -lm -lpthread -luring -ldl -lpng -lturbojpeg -lcrypto

# The desktop launcher has its own entry point and links only the HTTP client.
AGENT = $(wildcard src/agent/*.c src/agent/*/*.c src/agent/tools/*/*.c)
AGENT_CORE = $(filter-out src/agent/cli.c src/agent/terminal/% src/agent/agent.c src/agent/api.c src/agent/api/%,$(AGENT))
MODULES = $(filter-out src/agent/% src/nano/%,$(wildcard src/*/*.c))
SRC = $(filter-out src/launcher.c,$(wildcard src/*.c)) $(MODULES) $(AGENT)
OBJ = $(SRC:src/%.c=build/%.o)
CORE_OBJ = $(filter-out build/main.o,$(OBJ))
HDR = $(wildcard src/*.h src/*/*.h src/agent/*/*.h src/agent/tools/*/*.h)

# the web UI: C compiled to WebAssembly with clang and wasm-ld (package lld), no C library
WASM_CC ?= clang
WASM_LD ?= wasm-ld
WASM_CFLAGS = --target=wasm32 -O2 -std=c2x -nostdlib -ffreestanding -fno-builtin -isystem web/ui/libc -Wall -Wextra -Wno-unused-parameter
UI_SRC = $(wildcard web/ui/*.c web/ui/*/*.c) src/json.c
UI_OBJ = $(UI_SRC:%.c=build/wasm/%.o)
UI_HDR = $(wildcard web/ui/*.h web/ui/*/*.h) src/json.h
UI_TEST_SRC = $(filter-out web/ui/main.c web/ui/libc/%,$(UI_SRC))

NVCC ?= nvcc
CUDA ?= $(shell command -v $(NVCC) >/dev/null 2>&1 && echo 1 || echo 0)
ifeq ($(CUDA),1)
asterism: libasterism_cuda.so
endif

libasterism_cuda.so: src/cuda_head.cu src/cuda_experts.cuh src/cuda_prefill.cuh src/model.h src/cuda_head.h src/quant.h
	$(NVCC) -O3 -shared -Xcompiler -fPIC -arch=compute_75 -code=compute_75 -o $@ $<

all: asterism asterism-qwen4 asterism-nano

PCRE2_LIBS ?= -lpcre2-8
NANO_SRC = $(filter-out src/engine.c src/engine/% src/forward.c src/forward/% src/vision.c src/vision/% src/chat/tools.c,$(SRC)) $(wildcard src/nano/*.c)
NANO_OBJ = $(NANO_SRC:src/%.c=build/nano-worker/%.o)
NANO_FLAGS = $(CFLAGS) -DASTERISM_NANO -DASTERISM_CPU_ONLY -ffunction-sections -fdata-sections
-include $(NANO_OBJ:.o=.d)
build/nano-worker/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(NANO_FLAGS) --embed-dir=build -MMD -MP -c $< -o $@

build/nano-worker/server.o: web/index.html $(wildcard web/styles/*.css web/bridge/*.js) build/app.wasm
build/nano-worker/catalog.o: models.json
build/nano-worker/backend.o: src/qwen2.5.Modelfile src/backend.sh src/ollama.ps1
build/nano-worker/tokenizer/unicode.o: src/unicode_tables.inc
build/nano-worker/agent/tools/ui.o: src/agent/tools/ui.py
build/nano-worker/agent/tools/shell.o: src/agent/tools/terminal.py

build/test_nano: tests/test_nano.c $(filter-out build/nano-worker/main.o,$(NANO_OBJ))
	$(CC) $(NANO_FLAGS) -Wl,--gc-sections -o $@ $^ $(LDLIBS) $(PCRE2_LIBS)

asterism-nano: $(NANO_OBJ)
	$(CC) $(NANO_FLAGS) -Wl,--gc-sections -o $@ $^ $(LDLIBS) $(PCRE2_LIBS)

# The decoder and its state layout use compile-time shapes. Never link a
# Flash Next engine object or load its CUDA module into the smaller worker.
Q4_OBJ = $(OBJ:build/%.o=build/qwen4/%.o)
Q4_FLAGS = $(CFLAGS) -DASTERISM_QWEN4 -DASTERISM_CPU_ONLY
-include $(Q4_OBJ:.o=.d)
build/qwen4/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(Q4_FLAGS) --embed-dir=build -MMD -MP -c $< -o $@

build/qwen4/server.o: web/index.html $(wildcard web/styles/*.css web/bridge/*.js) build/app.wasm
build/qwen4/catalog.o: models.json
build/qwen4/backend.o: src/qwen2.5.Modelfile src/backend.sh src/ollama.ps1
build/qwen4/tokenizer/unicode.o: src/unicode_tables.inc
build/qwen4/agent/tools/ui.o: src/agent/tools/ui.py
build/qwen4/agent/tools/shell.o: src/agent/tools/terminal.py

asterism-qwen4: $(Q4_OBJ)
	$(CC) $(Q4_FLAGS) -o $@ $^ $(LDLIBS)

build/test_qwen4_chat: tests/test_chat.c $(filter-out build/qwen4/main.o,$(Q4_OBJ))
	$(CC) $(Q4_FLAGS) -o $@ $^ $(LDLIBS)

build/test_qwen4: tests/test_forward.c $(filter-out build/qwen4/main.o,$(Q4_OBJ))
	$(CC) $(Q4_FLAGS) -o $@ $^ $(LDLIBS)

asterism-launch: src/launcher.c src/desktop.h src/release.h src/agent/hclient.c src/agent/hclient.h src/util.h
	$(CC) -O2 -std=gnu2x -Wall -Wextra -o $@ src/launcher.c src/agent/hclient.c

asterism: $(OBJ) | asterism-launch
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

# Track private headers per object so a local change stays local.
-include $(OBJ:.o=.d) $(UI_OBJ:.o=.d)

build/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

build/agent/tools/ui.o tests/test_agent: src/agent/tools/ui.py
build/agent/tools/shell.o tests/test_agent: src/agent/tools/terminal.py

build/server.o: src/server.c Makefile web/index.html $(wildcard web/styles/*.css web/bridge/*.js) build/app.wasm
	$(CC) $(CFLAGS) --embed-dir=build -MMD -MP -c $< -o $@

build/wasm/%.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(WASM_CC) $(WASM_CFLAGS) -MMD -MP -c $< -o $@

build/app.wasm: $(UI_OBJ)
	$(WASM_LD) --no-entry --allow-undefined --initial-memory=1048576 -z stack-size=262144 --strip-all -o $@ $(UI_OBJ)

build/backend.o: src/qwen2.5.Modelfile src/backend.sh src/ollama.ps1
build/catalog.o: models.json

build/tokenizer/unicode.o: src/unicode_tables.inc

tools/hwprobe: tools/hwprobe.c
	$(CC) -O3 $(ARCH) -pthread -o $@ $< -luring

test: asterism build/test_nano build/test_qwen4 tests/test_quant tests/test_tokenizer tests/test_chat tests/test_chat_parse tests/test_forward tests/test_kernels tests/test_kernels_avx2 tests/test_threadpool test-agent build/test_hardware build/test_pixels
	./build/test_hardware
	./build/test_pixels
	./tests/test_quant 1024 2048
	./tests/test_chat_parse
	./tests/test_forward
	./build/test_qwen4
	./build/test_nano
	./tests/test_kernels
	ASTERISM_VNNI=0 ./tests/test_kernels_avx2
	./tests/test_threadpool
	python3 tests/test_regressions.py
	python3 tests/code_eval.py --selftest

# Compile a second real release for the offline installer and restart test.
VERSION_OBJ := $(patsubst src/%.c,build/%.o,$(shell grep -l ASTERISM_VERSION $(SRC)))
build/next/%.o: src/%.c build/%.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) --embed-dir=build -DASTERISM_VERSION='"999998.0.0"' -c $< -o $@

build/asterism-next: $(filter-out $(VERSION_OBJ),$(OBJ)) $(VERSION_OBJ:build/%=build/next/%)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

test-web: asterism
	python3 tests/test_web.py

test-launcher: asterism build/asterism-next
	python3 tests/test_launcher.py

# the assistant and the web UI, without a model: unit tests, the whole server against a fake model and Telegram,
# and the bench's checks against its reference solutions
test-agent: asterism tests/test_agent tests/test_ui test-launcher
	./tests/test_agent
	./tests/test_ui
	python3 tests/agent_e2e.py
	python3 tests/test_models.py
	python3 tests/test_openai.py
	python3 tests/test_gpu_monitor.py
	python3 tests/agent_bench.py selftest

tests/test_agent: tests/test_agent.c $(AGENT_CORE) src/json.c src/util.c $(HDR)
	$(CC) $(CFLAGS) -o $@ tests/test_agent.c $(AGENT_CORE) src/json.c src/util.c -lm -lpthread

tests/test_ui: tests/test_ui.c $(UI_TEST_SRC) $(UI_HDR)
	$(CC) $(CFLAGS) -o $@ tests/test_ui.c $(UI_TEST_SRC) -lm

CHAT_SRC = src/chat.c $(wildcard src/chat/*.c src/chat/*.h) src/chat.h src/json.c src/util.c
QUANT_SRC = src/quant.c src/quant_vnni.c $(wildcard src/quant/*.c src/quant/*.h src/quant/*.inc) src/quant.h src/util.c
TOKENIZER_SRC = src/tokenizer.c $(wildcard src/tokenizer/*.c src/tokenizer/*.h) src/tokenizer.h src/unicode_tables.inc

tests/test_chat tests/test_chat_parse: tests/test_%: tests/test_%.c $(CHAT_SRC)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lm

tests/test_quant tests/test_kernels: tests/test_%: tests/test_%.c $(QUANT_SRC)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lm

tests/test_kernels_avx2: tests/test_kernels.c $(QUANT_SRC)
	$(CC) $(CFLAGS) -mno-avxvnni -mno-avx512vnni -o $@ $(filter %.c,$^) -lm

tests/test_threadpool: tests/test_threadpool.c src/threadpool.c src/threadpool/topology.c
	$(CC) $(CFLAGS) -o $@ $^ -lpthread

# Exercise the same objects as the application, including ISA-specific kernels.
tests/test_forward tests/test_vision: tests/test_%: tests/test_%.c $(CORE_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

build/test_hardware build/test_pixels build/test_spec: build/test_%: tests/test_%.c $(CORE_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

tests/test_tokenizer: tests/test_tokenizer.c $(TOKENIZER_SRC) src/json.c src/util.c
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lm

tests/bench_matvec: tests/bench_matvec.c $(QUANT_SRC) src/threadpool.c src/threadpool/topology.c
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lm -lpthread

clean:
	rm -rf build asterism asterism-qwen4 asterism-nano asterism-launch libasterism_cuda.so tests/test_quant tests/test_tokenizer tests/test_chat tests/test_chat_parse tests/test_forward tests/test_kernels tests/test_kernels_avx2 tests/test_threadpool tests/bench_matvec tools/hwprobe tests/test_agent tests/test_ui tests/test_vision

.PHONY: all test test-web test-agent test-launcher clean
