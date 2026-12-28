#!/bin/sh
# Builds engine.wasm — the firmware's drawing engine for the web UI
# (engine.cpp) — with Emscripten (em++ on PATH, or EMSDK set). The result is
# committed: the firmware build only embeds it. After a change of the effects
# or of engine.cpp:
#     components/web_config/engine/build.sh
# or, without Emscripten installed:
#     docker run --rm -v "$PWD":/src -w /src -u "$(id -u):$(id -g)" \
#         emscripten/emsdk:latest components/web_config/engine/build.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
COMPONENTS=$(cd "$HERE/../.." && pwd)
if [ -n "$EMSDK" ] && [ -z "$(command -v em++)" ]; then . "$EMSDK/emsdk_env.sh" >/dev/null 2>&1; fi
em++ -std=c++17 -Oz -fno-exceptions -fno-rtti -Wall -Wextra \
    -I "$COMPONENTS/config_store/include" \
    -I "$COMPONENTS/dmx_manager/include" \
    -I "$COMPONENTS/dmx_manager/src" \
    -I "$COMPONENTS/led_protocols/include" \
    -s STANDALONE_WASM -s PURE_WASI=0 -s INITIAL_MEMORY=262144 --no-entry \
    "$HERE/engine.cpp" -o "$HERE/engine.wasm"
ls -l "$HERE/engine.wasm"
