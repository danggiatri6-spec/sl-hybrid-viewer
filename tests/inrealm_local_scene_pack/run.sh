#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT

python3 "$SCRIPT_DIR/gen_fixtures.py" "$BUILD_DIR/fixtures"

"${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror \
    -I"$REPO_ROOT/hybridworld/inrealm_mode" \
    "$REPO_ROOT/hybridworld/inrealm_mode/inrealm_local_scene_pack.cpp" \
    "$SCRIPT_DIR/test_local_scene_pack.cpp" -lz -o "$BUILD_DIR/test_local_scene_pack"
"$BUILD_DIR/test_local_scene_pack" "$BUILD_DIR/fixtures" "$BUILD_DIR/library"
if [ -f "$SCRIPT_DIR/test_local_pack_guards.py" ]; then
    python3 "$SCRIPT_DIR/test_local_pack_guards.py"
fi
