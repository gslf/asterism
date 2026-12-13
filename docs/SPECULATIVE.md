# Speculative decoding with the MTP layer

[README](../README.md)

Producing one token reads every dense weight and ten experts per layer. That cost is nearly the same when the model checks two tokens in one pass. The model comes with one extra layer (MTP, multi-token prediction) trained to guess the token after the next. The engine uses it to draft a token, and the main model checks the draft while it produces its own next token. When the draft is right, two tokens come out for little more than the cost of one.

## The MTP layer

It is one attention and MoE layer. It shares the embeddings and the LM head with the main model, and its experts live in the same cache as the others.

Its input is the main model's output at one position plus the token that follows; from them it predicts the token after that. It therefore runs one position behind the main model, and keeps its own attention cache.

## One step

1. **Token.** The step starts from the token sampled by the step before.
2. **Draft.** The MTP layer drafts the next token. It can feed its own output back into the same layer to draft another token.
3. **Verify.** One pass of the main model over the token and the drafts gives the scores at every position.
4. **Accept.** Each draft is kept or rejected, in order.
5. **Rewind.** During verification each successive DeltaNet update writes to a spare buffer. After a rejection the engine swaps in the saved DeltaNet and convolution buffers for the last accepted position. The attention cache stays in place.

## Automatic drafting

With the CPU Q4L screening head, automatic greedy decoding (temperature zero) starts with one draft. If the best candidate leads the runner-up by at least 1.8 logit units after penalties, the engine proposes a second token when the remaining budget and context allow it. Positive temperatures, GPU inference, importance collection and other head formats default to one full-vocabulary draft.

The adaptive draft projects the first 65,536 token IDs plus up to 4,096 recent IDs outside that range. The ring starts with the prompt and receives candidates rescored by the main head. Duplicate rows are computed once. Each request gets a fresh ring even on a prefix cache hit. The main head still screens all 248,320 tokens.

During CPU Q4L verification, the engine also limits speculative SSD reads by layer and predicted expert rank. The mask retains pairs with an estimated hit rate of at least 32% on absent experts, smoothed with 20 observations at the average for that rank. Every expert selected by the actual router is still loaded and evaluated. The filter also applies to fixed-depth verification and sampling.

## Verification

A draft is kept with a probability that depends on how likely the main model finds it, compared with how likely the MTP layer found it. When it is rejected, the token is drawn again from what the main model adds over the draft. With this rule the tokens follow the main model's probabilities exactly, whatever the drafts were. At temperature 0 it means: keep the draft while it is the main model's first choice.

## Options

| Option | Effect |
|---|---|
| `--no-spec` | no drafts |
| `--spec-k N` | fixed full-vocabulary drafts per step, 1 to 3. Omit for automatic drafting |
| `--lookahead 0` | disable expert prefetch |
| request field `"speculative": false` | no drafts for one request |

The monitor shows the tokens drafted and accepted.
