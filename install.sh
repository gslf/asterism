#!/bin/sh
# The same installer stages a specific, checked release for the local web UI.
(
set -eu
umask 077
die() { echo "install: $1" >&2; exit 1; }
download() {
    curl -q --proto '=https' --proto-redir '=https' -fsSL --retry 2 --connect-timeout 15 --max-time 600 -o "$1" "$2"
}
valid() { printf '%s\n' "$1" | grep -Exq '(0|[1-9][0-9]{0,5})(\.(0|[1-9][0-9]{0,5})){2}'; }
[ "$(uname -s)-$(uname -m)" = Linux-x86_64 ] || die "Linux x86-64 required"
for flag in avx2 fma f16c; do
    grep -qw "$flag" /proc/cpuinfo || die "CPU support for $flag required"
done
for tool in curl tar sha256sum awk sed; do
    command -v "$tool" >/dev/null || die "$tool is needed"
done
data=${XDG_DATA_HOME:-$HOME/.local/share}
dir=${ASTERISM_DIR:-$data/asterism}
if [ -z "${ASTERISM_DIR:-}" ] && [ -x "$HOME/asterism/asterism" ] && [ -d "$HOME/asterism/models" ]; then
    dir=$HOME/asterism
fi
stage=false
if [ "${1:-}" = --stage ]; then
    stage=true
    dir=${ASTERISM_INSTALL_ROOT:?missing installation root}
    version=$2
fi
mkdir -p "$dir/releases"
dir=$(cd "$dir" && pwd -P)
case "$dir" in *'
'*) die 'invalid installation path';; esac
tmp=$(mktemp -d "$dir/releases/.install.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
base=https://github.com/gslf/asterism/releases
file=asterism-linux-x64.tar.gz
if ! $stage; then
    download "$tmp/VERSION" "$base/latest/download/VERSION"
    version=$(cat "$tmp/VERSION")
fi
case "$version" in *[!0-9.]*|'') die 'invalid version';; esac
valid "$version" || die 'invalid version'
url=$base/download/v$version
dest=$dir/releases/$version
echo "Installing Asterism $version"
download "$tmp/SHA256SUMS" "$url/SHA256SUMS"
want=$(awk -v f="$file" '$2==f {print $1}' "$tmp/SHA256SUMS")
[ "${#want}" = 64 ] && echo "$want" | grep -Eq '^[0-9a-fA-F]+$' || die 'invalid release checksum'
if [ ! -d "$dest" ]; then
    download "$tmp/$file" "$url/$file"
    (cd "$tmp" && printf '%s  %s\n' "$want" "$file" | sha256sum -c -) || die 'checksum mismatch'
    tar -xzf "$tmp/$file" -C "$tmp" --no-same-owner
    pkg=$tmp/asterism
    [ -x "$pkg/asterism-launch" ] && [ -f "$pkg/install.sh" ] && [ -f "$pkg/asterism.svg" ] || die 'incomplete package'
    [ "$("$pkg/asterism" --version)" = "$version" ] || die 'incompatible program (requires glibc 2.36 or newer)'
    echo "$want" > "$pkg/.sha256"
    mv -T "$pkg" "$dest"
fi
[ "$(cat "$dest/.sha256")" = "$want" ] && [ "$("$dest/asterism" --version)" = "$version" ] || die "invalid installation in $dest"
if $stage; then exit 0; fi

# Publish on the same filesystem. Running instances keep their open executable.
cp "$dest/asterism-launch" "$tmp/launcher"
mv -f "$tmp/launcher" "$dir/asterism-launch"
cp "$dest/asterism.svg" "$dir/asterism.svg"
if [ -f "$dir/current" ] && [ "$(cat "$dir/current")" != "$version" ]; then
    cp "$dir/current" "$tmp/previous"
    mv -f "$tmp/previous" "$dir/previous"
fi
echo "$version" > "$tmp/current"
mv -f "$tmp/current" "$dir/current"
mkdir -p "$data/applications"
# Escape Exec quoting, field codes and desktop entry string escapes.
execpath=$(printf '%s' "$dir/asterism-launch" | sed 's/["$`\\]/\\&/g;s/%/%%/g;s/\\/\\\\/g')
icon=$(printf '%s' "$dir/asterism.svg" | sed 's/\\/\\\\/g')
cat > "$data/applications/io.github.gslf.asterism.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=Asterism
Exec="$execpath"
Icon=$icon
Terminal=false
Categories=Utility;
ENTRY
echo "Open Asterism from the applications menu or run \"$dir/asterism-launch\"."
)
