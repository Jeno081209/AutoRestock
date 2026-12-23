#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT/.ci-ws/_work/autorestock"
ver="$(python3 -c 'import json; print(json.load(open("manifest.json", encoding="utf-8"))["version"])')"
mkdir -p "$ROOT/release"
bash build.sh --variant=unrestricted --package
cp dist/*unrestricted*.levipack "$ROOT/release/AutoRestock_v${ver}_unrestricted.levipack" 2>/dev/null || cp dist/*无限制*.levipack "$ROOT/release/AutoRestock_v${ver}_unrestricted.levipack"
bash build.sh --variant=nototem --package
cp dist/*nototem*.levipack "$ROOT/release/AutoRestock_v${ver}_nototem.levipack" 2>/dev/null || cp dist/*无图腾*.levipack "$ROOT/release/AutoRestock_v${ver}_nototem.levipack"
