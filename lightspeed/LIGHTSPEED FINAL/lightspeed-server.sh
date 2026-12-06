#!/bin/bash
# LIGHTSPEED SERVER launcher — usage:  ./lightspeed-server [server_config.txt]
# Works from any location: it finds its own folder, builds the server if the
# binary is missing (plain g++, no CUDA needed) and runs it from there.
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
CFG="${1:-config/server_config.txt}"
if [ -f "$CFG" ]; then CFG="$(readlink -f "$CFG")"
elif [ -f "$SCRIPT_DIR/$CFG" ]; then CFG="$(readlink -f "$SCRIPT_DIR/$CFG")"
else echo "Config '$1' not found (looked in $(pwd) and $SCRIPT_DIR)"; exit 1; fi

cd "$SCRIPT_DIR" || exit 1
if [ ! -x lightspeed_server ]; then
    command -v g++ >/dev/null 2>&1 || { echo "No g++ and no lightspeed_server binary: install build-essential libsecp256k1-dev"; exit 1; }
    echo "Building lightspeed_server..."
    make lightspeed_server || { echo "Server build FAILED"; exit 1; }
fi
exec ./lightspeed_server "$CFG"
