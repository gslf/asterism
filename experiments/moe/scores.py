"""Combine the aligned short-answer results from check_server.py without including generated reasoning."""
import argparse
import csv
import json
from pathlib import Path
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("results", type=Path, nargs="+")
args = parser.parse_args()
cases = [row.split("\t") for row in Path(__file__).with_name("extended.tsv").read_text().splitlines()]
runs = [json.loads(p.read_text()) for p in args.results]
if any(len(r) != len(cases) for r in runs):
    raise ValueError("Incomplete run")
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["id", "category", "expected"] + [p.stem for p in args.results])
for i, (category, expected, _) in enumerate(cases):
    row = [i+1, category, expected]
    for run in runs:
        result = run[i]
        if result["expected"] != expected:
            raise ValueError(f"Different suite at row {i+1}")
        row.append("pass" if result["correct"] else "length" if result["finish"] == "length" else "wrong")
    out.writerow(row)
