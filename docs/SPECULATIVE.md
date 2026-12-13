# Speculative decoding with the MTP layer

[README](../README.md)

Producing one token reads every dense weight and ten experts per layer. That cost is nearly the same when the model checks two tokens in one pass. The model comes with one extra layer (MTP, multi-token prediction) trained to guess the token after the next. The engine uses it to draft a token, and the main model checks the draft while it produces its own next token. When the draft is right, two tokens come out for little more than the cost of one.

## The MTP layer

It is one attention and MoE layer. It shares the embeddings and the LM head with the main model, and its experts live in the same cache as the others.

Its input is the main model's output at one position plus the token that follows; from them it predicts the token after that. It therefore runs one position behind the main model, and keeps its own attention cache.

## One step

1. **Token.** The step starts from the token sampled by the step before.
2. **Draft.** The MTP layer drafts the next token. With `--spec-k` 2 or 3 it goes on from its own output and drafts more.
3. **Verify.** One pass of the main model over the token and the drafts gives the scores at every position.
4. **Accept.** Each draft is kept or rejected, in order.
5. **Rewind.** After a rejection, the recurrent state goes back to the copy taken after the last accepted token. A wrong draft costs a copy, not a new pass.

## The output does not change

A draft is kept with a probability that depends on how likely the main model finds it, compared with how likely the MTP layer found it. When it is rejected, the token is drawn again from what the main model adds over the draft. With this rule the tokens follow the main model's probabilities exactly, whatever the drafts were. At temperature 0 it means: keep the draft while it is the main model's first choice.

## Options

| Option | Effect |
|---|---|
| `--no-spec` | no drafts |
| `--spec-k N` | drafts per step, 1 to 3 (default 1) |
| request field `"speculative": false` | no drafts for one request |

The monitor shows the tokens drafted and accepted.
