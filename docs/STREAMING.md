# SSD expert streaming

[README](../README.md)

The experts are 121 of the model's 125 billion parameters: 512 in each of 48 layers, and a token uses 10 per layer. They do not fit in RAM, so the engine keeps the ones in use in a cache and reads the others from the SSD when a token needs them.

## One blob per expert

The converter writes each expert as one contiguous block of 2.5 MiB, padded to 4 KiB.

- **One read brings a whole expert**, straight into its place in the cache. A drive is at its fastest on large reads.
- **The reads bypass the system's file cache** (`O_DIRECT`). The engine has its own cache; a second copy would waste RAM.

On btrfs the model folder must have copy-on-write and compression off (`chattr +C`), or these reads do not work. The download does it for a new folder.

## The cache

- **Size.** Automatic: the whole engine stays within the RAM minus a reserve (`--ram-reserve`, default the larger of 10 GB and 30% of RAM), so the desktop does not swap. `--cache 40G` sets it by hand.
- **One cache for all layers.** Some layers reuse their experts more than others; a shared cache gives the room to those that need it.
- **What is thrown out.** Each expert has a score that rises at every use and fades with time, so both frequent and recent use count. When room is needed, the engine looks at 24 random experts and drops the one with the lowest score. This is nearly as good as a full ranking and costs almost nothing.
- **Scores outlive the expert.** An expert that comes back is remembered as frequent.
- **Warm start.** The scores are saved at exit, and the next start loads the best experts first. Without it every start would begin with an empty cache.
- **Disk I/O.** Linux uses `io_uring`, Windows overlapped reads with a completion port: many reads are in flight at once and no thread waits on one.
- **VRAM.** With CUDA, a second cache holds experts on the GPU. It takes the video memory left free after the other allocations and is filled with the best experts in score order.

## Hiding the SSD behind compute

A read takes time. The engine fills that time with work it has to do anyway. For each layer:

1. **Route:** the router picks the 10 experts.
2. **Ask for the missing ones.** A layer that is waiting always goes before a prefetch.
3. **Look ahead.** The input of this layer goes through the next layer's router too, and the experts it picks are read in advance. This works because the input changes little from one layer to the next. `--lookahead 0` turns it off.
4. **Run the shared expert** while the reads are in flight.
5. **Run the experts as they arrive**, without waiting for all of them.
6. **Add the results in a fixed order**, so the order of arrival does not change the answer.

With CUDA, the experts on the GPU run there while the CPU does the rest.

## Prefill

A prompt is read in chunks of up to 512 tokens. In each layer the tokens are grouped by expert, so each expert is read once per chunk and used for all its tokens. For chunks larger than eight tokens, the cache adds the number of routed tokens to each requested CPU expert’s score. This helps keep frequently used experts in RAM between chunks.

The engine pins every cache hit for the current layer before it reserves slots for missing experts. It starts those reads before computing the shared expert. As each CPU expert finishes, the same thread checks completed reads and refills the SSD queue. The final sum still follows router rank.

Short prompts are the hard case: 100 tokens already use most of the 512 experts of a layer, each for a token or two. A short prompt waits on the SSD unless most experts are already in RAM.
