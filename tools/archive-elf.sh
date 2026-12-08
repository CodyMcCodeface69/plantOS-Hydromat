#!/usr/bin/env bash
# Keep the firmware.elf of every flashed build, so a later crash record can be decoded.
#
# The crash record (wdt_manager) prints fw=<8 hex> = the first 4 bytes of the ELF SHA-256
# (esp_app_desc_t.app_elf_sha256). This script stores the ELF under exactly that name:
#   elf-archive/firmware-<sha8>.elf.xz   (gzip if xz is missing)
#   elf-archive/INDEX.txt                one line per flash: date, sha8, commit, dirty, how
# elf-archive/ is gitignored and stays on this machine. Same sha8 twice = stored once.
#
# Usage: tools/archive-elf.sh [label]        (called by task flash / task run after an upload)
#        tools/archive-elf.sh --path <sha8>  (print the archived file for that build, exit 1 if none)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ELF="$ROOT/.esphome/build/plantos/.pioenvs/plantos/firmware.elf"
DIR="$ROOT/elf-archive"

if [ "${1:-}" = "--path" ]; then
    sha="${2:?usage: archive-elf.sh --path <sha8>}"
    for f in "$DIR/firmware-$sha.elf.xz" "$DIR/firmware-$sha.elf.gz"; do
        [ -f "$f" ] && { echo "$f"; exit 0; }
    done
    exit 1
fi

if [ ! -f "$ELF" ]; then
    echo "archive-elf: no ELF at $ELF, nothing archived" >&2
    exit 1
fi

if command -v sha256sum >/dev/null; then
    sha8=$(sha256sum "$ELF" | cut -c1-8)
else
    sha8=$(shasum -a 256 "$ELF" | cut -c1-8)   # macOS
fi

mkdir -p "$DIR"
commit=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)
dirty=clean
[ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ] && dirty=dirty
echo "$(date '+%Y-%m-%d %H:%M:%S %z')  fw=$sha8  commit=$commit  $dirty  ${1:-manual}" >> "$DIR/INDEX.txt"

if "$0" --path "$sha8" >/dev/null; then
    echo "archive-elf: fw=$sha8 already archived"
    exit 0
fi

if command -v xz >/dev/null; then
    out="$DIR/firmware-$sha8.elf.xz"
    xz -c "$ELF" > "$out.tmp"
else
    out="$DIR/firmware-$sha8.elf.gz"
    gzip -9 -c "$ELF" > "$out.tmp"
fi
mv "$out.tmp" "$out"
echo "archive-elf: fw=$sha8 -> ${out#"$ROOT"/} ($(du -h "$out" | cut -f1), commit $commit $dirty)"
