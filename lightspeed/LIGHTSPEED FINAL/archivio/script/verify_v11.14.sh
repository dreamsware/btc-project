#!/bin/bash
# Self-test 48 bit con v11.14 + campionamento del picco di RSS.
# Serve a dimostrare che la copia pinned dei kangaroo e' sparita.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1

./lightspeed config/config_selftest_48.txt > archivio/log/run/run48_v11.14.stdout.log 2>&1 &
SOLVER=$!

MAX=0
while kill -0 "$SOLVER" 2>/dev/null; do
    R=$(ps -o rss= -C lightspeed_core 2>/dev/null | sort -n | tail -1)
    if [ -n "$R" ] && [ "$R" -gt "$MAX" ]; then MAX=$R; fi
    sleep 1
done

wait "$SOLVER"; RC=$?
echo "EXIT=$RC"
awk -v k="$MAX" 'BEGIN{printf "PICCO RSS = %d kB = %.2f GiB\n", k, k/1048576}'
