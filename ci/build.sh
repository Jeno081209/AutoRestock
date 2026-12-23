#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT/.ci-ws/_work/autorestock"
mkdir -p "$ROOT/release"
bash build.sh --variant=unrestricted --package
cp dist/*.levipack "$ROOT/release/"
bash build.sh --variant=nototem --package
cp dist/*.levipack "$ROOT/release/"
