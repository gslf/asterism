# Quantization

[README](../README.md)

This guide covers Flash Next. See the [Qwen4 and NemoChonk conversion recipes](../experiments/moe/README.md) for the other native models.

To produce each token, the model reads gigabytes of weights from RAM, and on a laptop the speed of memory is the limit. Storing each weight in fewer bits means fewer bytes to read per token: faster generation, a smaller file, and more experts that fit in RAM.

The price is precision. A weight stored in 4 bits is only an approximation of the original, and the error has to stay small enough not to change what the model writes.

## The formats

Weights are stored in groups of 64. In the quantized formats each group shares one scale factor, and each weight is stored with a few bits.

| Format | Bits per weight | What it is | Used for |
|---|---:|---|---|
| F32 | 32 | exact | small tensors that control gates and decay rates |
| F16 | 16 | the original weights, without loss | routers, the LM head, embeddings, the vision encoder |
| FP8 | 8 | the original 8-bit format, kept as is | the n-gram table |
| Q8G | 8.25 | 8-bit integers | dense weights |
| Q4L | 4.25 | 4-bit index into a table of 16 levels | experts |

## Three ideas that keep the error small

**Rotation.** Some inputs of a layer carry a few very large values. In a group that contains one, the shared scale has to be large, and every other weight in the group loses precision. So the weights are rotated before quantizing, with a fixed transform that spreads the large values over the group. At run time the layer's input is rotated the same way, and the result does not change.

**Learned levels.** A 4-bit weight can take 16 values. Instead of spacing them evenly, the converter chooses them for each tensor: more levels where weights are frequent, fewer at the extremes.

**Importance.** Not all inputs matter equally. The engine runs the model on a sample text and records how strongly each input is used; the converter then spends more precision where it matters. This adds no work during generation.

## Why decoding is cheap

The table of levels is small enough that the CPU looks up 32 weights with one instruction and multiplies them by the layer's input with another. Turning a 4-bit weight back into a number costs almost nothing, so the speed is set by how fast memory delivers the bytes.

**Prefetch.** The CPU fetches memory ahead only after it has seen a few steps of a regular pattern, and every row of a matrix starts a new one. The kernels therefore ask for the next rows while they compute the current ones.

**AVX-VNNI.** Recent CPUs multiply and add 8-bit integers with one instruction. The program holds the 8-bit kernels in two versions and picks one at start, so the same build runs on older CPUs too.

## The LM head in two stages

To pick each token, the model scores all 248,320 tokens of its vocabulary: 1.27 GB of weights at full precision. Most of those tokens are obviously wrong, so scoring them exactly is wasted work.

1. A 4-bit copy of the head (0.34 GB) gives every token a rough score.
2. The tokens whose rough score is close to the best, about 240 of them, are scored again exactly.
3. The others keep their rough score, slightly lowered so that together they do not get more probability than they should.

This is an approximation: the rough scores can miss a candidate. `--exact-head` scores the whole vocabulary exactly, at a higher cost.

## Prompts use a different kernel

Generating a token is limited by memory, because each weight is used once. Reading a prompt is limited by computation, because each weight is used for every token of the prompt. For 12 tokens or more, the engine turns blocks of weights into plain 8-bit integers once and multiplies them by several tokens at a time.

## Choosing the recipe

- **4-bit experts** cost little precision, and they are most of the model.
- **4-bit dense weights** cost much more, above all the attention projections, the most sensitive weights of the model.

The recipe therefore keeps every dense weight at 8 bits and stores the experts at 4 bits: a 124 GB file. See the [conversion commands](#get-the-model-and-convert-it).

## Get the model and convert it

The converted files are on [Hugging Face](https://huggingface.co/gioeleslfierro/qwen3.8-flash-next-asterism). To convert them yourself you need about 300 GB of free disk.

`tools/hfget.py` downloads the official FP8 checkpoint in priority order: dense weights first, then the n-gram table, then the experts layer by layer. It resumes after interruptions. The converter can start while the download is still running.

```sh
mkdir -p models && chattr +C models          # btrfs: no CoW/compression, so O_DIRECT works
python3 -I tools/hfget.py Qwen/Qwen3.8-Flash-Next-FP8 models/Qwen3.8-Flash-Next-FP8   # --skip-vision: no pictures

# 1. the exact recipe (also the reference for the others)
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-q8.asterism.gguf --head F16 --embed F16

# 2. importance matrix: input statistics of every matrix on a calibration text (token ids, comma-separated)
ASTERISM_IMATRIX=qwen38.imx ./asterism dump -m models/qwen3.8-flash-next-q8.asterism.gguf --exact-head --tokens @calib.txt --last 1 --out /dev/null

# 3. the recommended recipe
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-q4q8.asterism.gguf --imatrix qwen38.imx --experts Q4L --dense Q8G --hc Q8G --shared Q8G --ple Q8G --router F16 --head F16 --screen Q4L --embed F16

# 4. the vision encoder (F16: smaller formats change what it sees)
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-vision.asterism.gguf --vision
```
