#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT
g++ -std=c++17 -Wall -Wextra -Werror -O2 \
    "$ROOT/hybridworld/companion/inrealm_clean_feed_controller.cpp" \
    "$DIR/test_clean_feed.cpp" -o "$BUILD_DIR/test_clean_feed"
"$BUILD_DIR/test_clean_feed"
python3 "$DIR/test_source_guards.py"
