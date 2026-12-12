#!/bin/sh
# Installs ⁂ asterism on Linux: the program from the latest GitHub release, then the model from Hugging Face.
#
#   curl -fsSL https://raw.githubusercontent.com/gslf/asterism/main/install.sh | sh
#
# ASTERISM_DIR: where to install (default ~/asterism). ASTERISM_NO_MODEL=1: the program only.
# Run it again to update the program; the model is kept.
set -eu

dir=${ASTERISM_DIR:-$HOME/asterism}
url=https://github.com/gslf/asterism/releases/latest/download
file=asterism-linux-x64.tar.gz

die() { echo "install: $1" >&2; exit 1; }

[ "$(uname -s)" = Linux ] || die "this script is for Linux (Windows has install.ps1)"
[ "$(uname -m)" = x86_64 ] || die "asterism needs an x86-64 CPU, this is $(uname -m)"
grep -qw avx2 /proc/cpuinfo || die "asterism needs a CPU with AVX2"
for tool in curl tar sha256sum; do
    command -v $tool >/dev/null || die "$tool is needed"
done

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
echo "install: downloading the program"
curl -fL --progress-bar -o "$tmp/$file" "$url/$file"
curl -fsSL -o "$tmp/SHA256SUMS" "$url/SHA256SUMS"
(cd "$tmp" && grep " $file\$" SHA256SUMS | sha256sum -c --quiet -) || die "$file does not match its checksum"

mkdir -p "$dir"
tar -xzf "$tmp/$file" -C "$dir" --strip-components=1
"$dir/asterism" 2>&1 | grep -q "usage: asterism" || die "the program does not start here (it needs a C library 2.36 or newer)"
echo "install: the program is in $dir"

if [ "${ASTERISM_NO_MODEL:-}" != 1 ]; then
    "$dir/asterism" download
fi

echo
echo "Start it with:  $dir/asterism serve"
echo "Then open:      http://127.0.0.1:8080"
