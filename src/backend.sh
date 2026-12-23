#!/bin/sh
# Invoked from a managed child. Under WSL the working directory is the
# Windows model directory and the Python environment lives on Linux.
set -eu
umask 077
action=$1
engine=$2
if [ "$action" = prepare ]; then
    if [ "$engine" = ollama ]; then progress=$3; else progress=$4; fi
    case "$progress" in /*) ;; *) progress="$PWD/$progress" ;; esac
fi
root=${XDG_DATA_HOME:-"$HOME/.local/share"}/asterism/runtimes
mkdir -p "$root"
cd "$root"
arch=$(uname -m)
fetch() {
    curl -q --proto '=https' --proto-redir '=https' -fL --retry 3 --connect-timeout 20 \
        --progress-bar --stderr "$progress.curl" -o "$tmp/archive" "$1" || {
        tail -c 1024 "$progress.curl" >&2
        exit 1
    }
    rm -f "$progress.curl"
    printf '%s  %s\n' "$2" "$tmp/archive" | sha256sum -c -
}
if [ "$engine" = ollama ]; then
    bin=./ollama-0.40.25/bin/ollama
    if command -v ollama >/dev/null 2>&1; then bin=ollama; fi
    if [ "$action" != prepare ]; then
        shift 2
        exec "$bin" "$@"
    fi
    if [ "$bin" = ollama ] || [ -x "$bin" ]; then exit 0; fi
    case "$arch" in
        x86_64) suffix=amd64; hash=48dae470e2cf4a5d42d36dcf8a9364facef4bd277bf2a7a5e7518a9991d4ef99 ;;
        aarch64) suffix=arm64; hash=cdc2e8b70f6550fc42979eafc2dc1b8d1d2ed9343f430660696bb0a81027c373 ;;
        *) exit 1 ;;
    esac
    tmp=$(mktemp -d ./install.XXXXXXXX)
    trap 'rm -rf "$tmp"' EXIT
    fetch "https://github.com/ollama/ollama/releases/download/v0.40.25/ollama-linux-$suffix.tar.zst" "$hash"
    mkdir "$tmp/ollama"
    tar --zstd -xf "$tmp/archive" -C "$tmp/ollama"
    test -x "$tmp/ollama/bin/ollama"
    mv -T "$tmp/ollama" ./ollama-0.40.25
    exit 0
fi
device=$3
shift 3
case "$device" in cpu|cuda) ;; *) exit 1 ;; esac
# Never let a CPU wheel shadow a CUDA install (or vice versa).
envdir="$root/vllm-0.35.0-$device"
bin="$envdir/bin/vllm"
if [ "$action" = serve ]; then
    cd - >/dev/null
    export HF_HUB_OFFLINE=1
    if [ "$device" = cpu ]; then
        export CUDA_VISIBLE_DEVICES="" VLLM_CPU_KVCACHE_SPACE=4
        if [ "$arch" = x86_64 ]; then
            # vLLM 0.35 uses the GPU logprob kernels on x86. Compiling the
            # 8192-wide rank reduction can take minutes and several GiB on
            # AVX2. Use vLLM's own CPU implementation for ordinary top-k.
            if [ "$1" = serve ]; then
                moddir="$envdir/asterism"
                mkdir -p "$moddir"
                cat > "$moddir/asterism_cpu.py.$$" <<'PYTHON'
from vllm.v1.worker.cpu_worker import CPUWorker
from vllm.v1.worker.cpu.logprob import compute_topk_scores as cpu_scores
from vllm.v1.worker.gpu.sample import sampler

_original = sampler.compute_topk_scores

def _scores(logits, num_logprobs, sampled_token_ids, cu_num_logits=None, **kw):
    if kw.get("max_per_req_token_ids"):
        return _original(logits, num_logprobs, sampled_token_ids, cu_num_logits, **kw)
    return cpu_scores(logits, num_logprobs, sampled_token_ids, cu_num_logits,
                      logits_mode=kw.get("logits_mode", False))

class AsterismCPUWorker(CPUWorker):
    def __init__(self, *args, **kwargs):
        sampler.compute_topk_scores = _scores
        super().__init__(*args, **kwargs)
PYTHON
                mv "$moddir/asterism_cpu.py.$$" "$moddir/asterism_cpu.py"
                export PYTHONPATH="$moddir${PYTHONPATH:+:$PYTHONPATH}"
                set -- "$@" --worker-cls asterism_cpu.AsterismCPUWorker
            fi
            iomp=$(find "$envdir" -name libiomp5.so -print -quit)
            if [ -n "$iomp" ]; then export LD_PRELOAD="$iomp${LD_PRELOAD:+:$LD_PRELOAD}"; fi
        fi
    elif [ -n "${CUDA_VISIBLE_DEVICES:-}" ]; then
        export CUDA_VISIBLE_DEVICES=${CUDA_VISIBLE_DEVICES%%,*}
    fi
    exec "$bin" "$@"
fi
if [ -x "$bin" ] && [ -f "$envdir/.ready" ]; then exit 0; fi
tmp=$(mktemp -d ./install.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
if command -v uv >/dev/null 2>&1; then
    uv=uv
else
    case "$arch" in
        x86_64) hash=5ef099434875a9c9178db4c6d058b829f9b0619aaf9258ee38dec848acc216b9 ;;
        aarch64) hash=8c02faed8eca1fba99194a9ee56c4795ff78d894bb28559cc2898257d7a88fef ;;
        *) exit 1 ;;
    esac
    fetch "https://github.com/astral-sh/uv/releases/download/0.14.0/uv-$arch-unknown-linux-gnu.tar.gz" "$hash"
    tar -xzf "$tmp/archive" -C "$tmp" --strip-components=1
    uv="$tmp/uv"
fi
# uv emits per-wheel byte counts only on a terminal. Keep the helper in
# the supervised process group, including on WSL, and publish one snapshot
# per redraw. The venv provides Python even on a minimal Linux installation.
run_uv() {
    python=python3
    if [ -x "$envdir/bin/python" ]; then python="$envdir/bin/python"; fi
    if ! command -v "$python" >/dev/null 2>&1; then "$uv" "$@"; return; fi
    "$python" -I - "$progress" "$uv" "$@" <<'PYTHON'
import errno, fcntl, os, pty, re, struct, subprocess, sys, termios, time

path, *cmd = sys.argv[1:]
try:
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 128, 180, 0, 0))
except OSError:
    os.execvp(cmd[0], cmd)
env = dict(os.environ, TERM='xterm-256color')
for key in ('UV_NO_PROGRESS', 'RUST_LOG', 'NO_COLOR'):
    env.pop(key, None)
proc = subprocess.Popen(cmd, stderr=slave, env=env)
os.close(slave)
ansi = re.compile(rb'\x1b\[[0-9;?]*[A-Za-z]')
row = re.compile(rb'([\w.+-]+)\s+\S{5,}\s+([\d.]+)\s*([KMGT]?i?B)\s*/\s*([\d.]+)\s*([KMGT]?i?B)')
units = {k: 1024**i for i, k in enumerate((b'B', b'KiB', b'MiB', b'GiB', b'TiB'))}
units.update({k: 1000**i for i, k in enumerate((b'B', b'KB', b'MB', b'GB', b'TB'))})
active = {}
def publish():
    try:
        with open(path + '.tmp', 'w') as f:
            for name, pct in active.items():
                print(name, round(pct, 3), file=f)
        os.replace(path + '.tmp', path)
    except OSError:
        pass  # A missed meter update must not abort installation.

pending = tail = b''
last = 0
while True:
    try:
        chunk = os.read(master, 65536)
    except OSError as err:
        if err.errno != errno.EIO:
            raise
        break
    if not chunk:
        break
    tail = (tail + chunk)[-8192:]
    frames = re.split(rb'[\r\n]', pending + chunk)
    pending = frames.pop()[-65536:]
    for frame in frames:
        text = ansi.sub(b'', frame).strip()
        if not text:
            continue
        rows = row.findall(text)
        if rows:
            active.clear()
            for name, have, unit, total, scale in rows:
                if unit in units and scale in units and float(total) > 0:
                    pct = 100 * float(have) * units[unit] / (float(total) * units[scale])
                    active[name.decode()] = min(100, pct)
        elif text.startswith(b'Downloading '):
            active[text.split()[1].decode(errors='replace')] = -1
        elif text.startswith(b'Downloaded '):
            active.pop(text.split()[1].decode(errors='replace'), None)
        elif text.startswith((b'Prepared ', b'Installed ')):
            active.clear()
        else:
            continue
        if time.monotonic() - last >= .15 or not active:
            publish()
            last = time.monotonic()
os.close(master)
rc = proc.wait()
if rc:
    sys.stderr.buffer.write(ansi.sub(b'', tail))
sys.exit(rc)
PYTHON
    rm -f "$progress" "$progress.tmp"
}
run_uv venv --python 3.12 --allow-existing "$envdir"
if [ "$device" = cpu ]; then
    case "$arch" in
        x86_64) hash=e4f71bdf01b433772c7b10f7bc4134e47ffba5f0ebe6a5eb6e9b39a3f5e0cc56 ;;
        aarch64) hash=a7259f16009f8bb4a0008508500afa6525cbe52b56c2c11085f2dc5e4c7a1f86 ;;
        *) exit 1 ;;
    esac
    wheel="https://github.com/vllm-project/vllm/releases/download/v0.35.0/vllm-0.35.0%2Bcpu-cp38-abi3-manylinux_2_39_$arch.whl#sha256=$hash"
    run_uv pip install --python "$envdir/bin/python" --torch-backend=cpu "$wheel"
else
    run_uv pip install --python "$envdir/bin/python" --torch-backend=auto 'vllm==0.35.0'
fi
test -x "$bin"
touch "$envdir/.ready"
