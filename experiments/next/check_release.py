"""Verify actual production decisions against the previously measured configuration."""
import csv
from analyze import read, save

test = read("third")
with open("data/third_summary.csv") as f:
    chosen = "Y" if next(csv.DictReader(f))["enable"] == "True" else "P"
with open("data/replay.csv") as f:
    raw = list(csv.reader(f))
assert [r[0] for r in raw] == list(test["O"])
checked = []
for name, ids, prompt, tokens, drafted, accepted, steps, finish in raw:
    ref, trial = test["O"][name][0], test[chosen][name][0]
    assert ids.strip() == ref["ids"] and tokens == ref["tokens"] and finish == ref["finish"]
    assert prompt == ref["prompt"]
    assert (drafted,accepted,steps) == (trial["drafted"],trial["accepted"],trial["steps"]), name
    checked.append(dict(name=name, profile=chosen, tokens=tokens, drafted=drafted, accepted=accepted,
                        steps=steps, identical=True))
save("release_checked",checked)
print(chosen, len(checked), "prompts,", sum(int(x["tokens"]) for x in checked), "identical tokens")
