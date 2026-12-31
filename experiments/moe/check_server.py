"""Local end-to-end smoke check, with a private settings directory and a temporary server."""
import argparse
from pathlib import Path
import json
import os
import socket
import subprocess
import tempfile
import time
from urllib.request import Request, urlopen

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("model", choices=["qwen4-35b-a3b", "nemochonk-nano-95b-a7b-preview"])
parser.add_argument("--effort", default="low")
cases_group = parser.add_mutually_exclusive_group()
cases_group.add_argument("--suite", type=Path)
cases_group.add_argument("--long", action="store_true", help="retrieve a key after the sparse attention threshold")
parser.add_argument("--max-tokens", type=int, default=768)
parser.add_argument("--results", type=Path)
parser.add_argument("--no-spec", action="store_true")
args = parser.parse_args()
mismatches = []
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    port = str(sock.getsockname()[1])


def api(path, body=None):
    data = json.dumps(body).encode() if body else None
    req = Request(f"http://127.0.0.1:{port}/v1/{path}", data, {"Content-Type": "application/json"})
    with urlopen(req, timeout=600) as r:
        return json.load(r)


with tempfile.TemporaryDirectory() as tmp:
    env = dict(os.environ, XDG_DATA_HOME=tmp, XDG_CACHE_HOME=tmp)
    command = ["./asterism", "serve", "--host", "127.0.0.1", "--port", port, "--data", tmp,
               "-m", args.model, "--state-dir", "off", "--hotlist", "off"]
    if args.no_spec:
        command.append("--no-spec")
    with subprocess.Popen(command, env=env) as proc:
        try:
            until = time.monotonic() + 600
            while proc.poll() is None and time.monotonic() < until:
                try:
                    if args.model in [m["id"] for m in api("models")["data"]]:
                        break
                except OSError:
                    pass
                time.sleep(1)
            else:
                raise RuntimeError("model did not become ready")
            cases = [
                ("Quanto fa 17 per 23? Rispondi solo con il numero.", "391"),
                ("What is the next prime after 100? Return only the number.", "101"),
                ("Qual è il capoluogo della Toscana? Una sola parola.", "Firenze"),
                ("Un treno parte alle 8:47, fa due soste di 9 minuti ciascuna e viaggia per 125 minuti al netto delle soste. A che ora arriva? Solo HH:MM.", "11:10"),
                ("What does Python print? Reply with only the result.\nx = [[0]] * 3\nx[1].append(4)\nprint(sum(map(sum, x)))", "12"),
                ("Un oggetto costa 108 euro dopo un aumento del 20% e un successivo sconto del 10%. Quanto costava prima? Scrivi solo il numero.", "100"),
                ("How many positive integers below 1000 are multiples of either 7 or 11, counting each once? Reply with the integer alone.", "220"),
            ]
            if args.suite:
                cases = [(p + "\nReturn only the final answer, no explanation or units.", a)
                         for cat, a, p in (line.split("\t") for line in args.suite.read_text().splitlines())]
            if args.long:
                records = [f"Record {i}: key {(i*541+121)%10000:04d}." for i in range(310)]
                records[47] = "Record 47: key 7396."
                cases = [("\n".join(records) + "\nWhat key is stored in record 47? Output just the four digits.", "7396")]
            results = []
            for prompt, answer in cases:
                start = time.monotonic()
                response = api("chat/completions", dict(model=args.model, max_tokens=args.max_tokens, temperature=0,
                               reasoning_effort=args.effort,
                               messages=[dict(role="user", content=prompt)]))
                choice = response["choices"][0]
                text = choice["message"].get("content") or ""
                print(answer, repr(text), choice["finish_reason"], response.get("usage"),
                      round(time.monotonic()-start, 3), flush=True)
                ok = text.strip().strip("*").casefold() == answer.casefold() and choice["finish_reason"] == "stop"
                used = response["usage"]["prompt_tokens"]
                if args.long and used <= 2048:
                    raise RuntimeError("prompt too short to exercise sparse attention")
                results.append(dict(prompt_tokens=used, expected=answer, output=text, correct=ok, tokens=response["usage"]["completion_tokens"],
                                    seconds=round(time.monotonic()-start, 3), finish=choice["finish_reason"]))
                if args.results:
                    args.results.write_text(json.dumps(results, ensure_ascii=False, indent=2)+"\n")
                if not ok:
                    mismatches.append(answer)
            print("Score", len(cases)-len(mismatches), "/", len(cases))
            if mismatches and not args.suite:
                raise RuntimeError(f"Exact-answer mismatches for {mismatches}")
        finally:
            proc.terminate()
            proc.wait(timeout=45)
