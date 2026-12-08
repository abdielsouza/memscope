#!/usr/bin/env bash
set -euo pipefail

project_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
prefix="${1:-$HOME/.local}"

platform="$(uname -s)"
if [[ "$platform" != "Linux" && "$platform" != "Darwin" ]]; then
    printf 'MemScope installation currently supports Linux and macOS only; native Windows support is not available yet.\n' >&2
    exit 1
fi

if ! command -v xmake >/dev/null 2>&1; then
    printf 'xmake is required. Install it from https://xmake.io/ and retry.\n' >&2
    exit 1
fi

cd "$project_root"
xmake config -m release

for target in memscope memscope_gui memscope_hook; do
    xmake build -y "$target"
done

for target in memscope memscope_gui memscope_hook; do
    xmake install -y -o "$prefix" --bindir=bin --libdir=bin "$target"
done

printf 'MemScope installed under %s/bin\n' "$prefix"
printf 'Add %s/bin to PATH if it is not already present.\n' "$prefix"
