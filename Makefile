# ⁂ asterism Linux build (see CMakeLists.txt for Windows)
.DEFAULT_GOAL := all
CC      ?= gcc
ARCH    ?= -march=native
CFLAGS  ?= -O3 $(ARCH) -std=gnu23 -fopenmp -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing -g
LDLIBS  = -lm -lpthread -luring -ldl -lpng -lturbojpeg

SRC = src/main.c src/engine.c src/model_fwd.c src/server.c src/http.c src/chat.c src/json.c src/gguf.c \
      src/gpu.c src/quant.c src/quant_vnni.c src/tokenizer.c src/sampler.c src/threadpool.c src/expert_cache.c src/diag.c \
      src/safetensors.c src/convert.c src/util.c src/vision.c src/catalog.c src/fetch.c src/hardware.c src/runtime.c src/openai.c src/monitor.c src/gpu_metrics.c src/update.c src/backend.c src/explore.c $(AGENT)
# the assistant: projects, sessions, tools, permissions, asters, Telegram, terminal client (src/agent)
AGENT_CORE = $(filter-out src/agent/cli.c src/agent/agent.c src/agent/api.c,$(wildcard src/agent/*.c src/agent/tools/*.c))
AGENT = $(wildcard src/agent/*.c src/agent/tools/*.c)
OBJ = $(SRC:src/%.c=build/%.o)
HDR = $(wildcard src/*.h src/agent/*.h src/agent/tools/*.h)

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

all: asterism

asterism-launch: src/launcher.c src/release.h src/agent/hclient.c src/agent/hclient.h src/util.h
	$(CC) -O2 -std=gnu2x -Wall -Wextra -o $@ src/launcher.c src/agent/hclient.c

asterism: $(OBJ) | asterism-launch
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

build/%.o: src/%.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/agent/tools/ui.o tests/test_agent: src/agent/tools/ui.py
build/agent/tools/shell.o tests/test_agent: src/agent/tools/terminal.py

build/server.o: src/server.c $(HDR) web/index.html web/style.css web/app.js build/app.wasm
	$(CC) $(CFLAGS) --embed-dir=build -c $< -o $@

build/wasm/%.o: %.c $(UI_HDR)
	@mkdir -p $(dir $@)
	$(WASM_CC) $(WASM_CFLAGS) -c $< -o $@

build/app.wasm: $(UI_OBJ)
	$(WASM_LD) --no-entry --allow-undefined --initial-memory=1048576 -z stack-size=262144 --strip-all -o $@ $(UI_OBJ)

build/backend.o: src/qwen2.5.Modelfile src/backend.sh src/ollama.ps1
build/catalog.o: models.json

build/tokenizer.o: src/unicode_tables.inc

tools/hwprobe: tools/hwprobe.c
	$(CC) -O3 $(ARCH) -pthread -o $@ $< -luring

test: asterism tests/test_quant tests/test_tokenizer tests/test_chat tests/test_chat_parse tests/test_forward tests/test_kernels tests/test_kernels_avx2 tests/test_threadpool test-agent build/test_hardware build/test_pixels
	./build/test_hardware
	./build/test_pixels
	./tests/test_quant 1024 2048
	./tests/test_chat_parse
	./tests/test_forward
	./tests/test_kernels
	ASTERISM_VNNI=0 ./tests/test_kernels_avx2
	./tests/test_threadpool
	python3 tests/test_regressions.py
	python3 tests/code_eval.py --selftest

# Compile a second real release for the offline installer and restart test.
VERSION_OBJ = build/main.o build/server.o build/update.o build/agent/api.o build/agent/mcp.o build/fetch.o build/convert.o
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

tests/test_chat: tests/test_chat.c src/chat.c src/json.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm

tests/test_chat_parse: tests/test_chat_parse.c src/chat.c src/json.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm

tests/test_quant: tests/test_quant.c src/quant.c src/quant_vnni.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm

tests/test_kernels: tests/test_kernels.c src/quant.c src/quant_vnni.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm

tests/test_kernels_avx2: tests/test_kernels.c src/quant.c src/quant_vnni.c src/util.c
	$(CC) $(CFLAGS) -mno-avxvnni -mno-avx512vnni -o $@ $^ -lm

tests/test_threadpool: tests/test_threadpool.c src/threadpool.c
	$(CC) $(CFLAGS) -o $@ $^ -lpthread

tests/test_forward: tests/test_forward.c $(HDR) src/gpu.c src/model_fwd.c src/quant.c src/quant_vnni.c src/threadpool.c src/util.c
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ tests/test_forward.c src/gpu.c src/quant.c src/quant_vnni.c src/threadpool.c src/util.c -lm -lpthread -ldl

build/test_hardware build/test_pixels: build/test_%: tests/test_%.c $(filter-out build/main.o,$(OBJ))
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# Optional real-model checks (see tests/test_spec.c).
build/test_spec: tests/test_spec.c $(addprefix build/,catalog.o engine.o model_fwd.o chat.o json.o gguf.o gpu.o quant.o quant_vnni.o tokenizer.o sampler.o threadpool.o expert_cache.o diag.o util.o vision.o)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# the vision encoder on one picture, for tests/ref_vision.py (needs the converted vision weights)
tests/test_vision: tests/test_vision.c src/vision.c src/gguf.c src/gpu.c src/model_fwd.c src/quant.c src/quant_vnni.c src/threadpool.c src/util.c $(HDR)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ tests/test_vision.c src/vision.c src/gguf.c src/gpu.c src/quant.c src/quant_vnni.c src/threadpool.c src/util.c -lm -lpthread -ldl -lpng -lturbojpeg

tests/test_tokenizer: tests/test_tokenizer.c src/tokenizer.c src/json.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm

tests/bench_matvec: tests/bench_matvec.c src/quant.c src/quant_vnni.c src/threadpool.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^ -lm -lpthread

clean:
	rm -rf build asterism asterism-launch libasterism_cuda.so tests/test_quant tests/test_tokenizer tests/test_chat tests/test_chat_parse tests/test_forward tests/test_kernels tests/test_kernels_avx2 tests/test_threadpool tests/bench_matvec tools/hwprobe tests/test_agent tests/test_ui tests/test_vision

.PHONY: all test test-web test-agent test-launcher clean
