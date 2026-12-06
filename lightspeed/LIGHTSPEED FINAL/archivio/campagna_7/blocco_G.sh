#!/bin/bash
# BLOCCO G - la dimensione media dei salti e' tarata giusta in entrambi i bracci?
# step_base = (half_range_bits+1)/2 dimensiona i salti su sqrt(half_range) SIA con
# simmetria SIA senza. Ma senza simmetria il canguro percorre l'intervallo intero:
# i suoi salti sarebbero radice-di-due troppo piccoli. Se il dimensionamento e'
# sbagliato in uno dei due bracci, spostando step_base l'ottimo si separa.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_G.csv"
[ -f "$OUT" ] || echo "delta;braccio;chiave;K" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; sleep 60; done; }
for D in -2 -1 0 1 2; do
  fatte=$(awk -F';' -v d=$D 'NR>1&&$1==d' "$OUT" | wc -l)
  for i in $(seq 1 30); do
    [ $((i*2)) -le "$fatte" ] && continue
    read -r KEY PUB <<< "$(python3 - <<PY
import random, sys
sys.path.insert(0,"$PUZZLE_DIR/script")
from verifica_chiavi import mul
random.seed(50000+$i)
k = random.randrange(2**47, 2**48)
x, y = mul(k)
print(f"{k:012x}", ("02" if y%2==0 else "03")+f"{x:064x}")
PY
)"
    sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" -e "s/^TAME_SEEDS=.*/TAME_SEEDS=131072/" \
        -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=262144/" -e "s/^DP_MODULUS=.*/DP_MODULUS=8/" \
        -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgG.txt
    guardia
    for B in ON OFF; do
      K=$(LS_STEP_DELTA=$D timeout 400 ./binari_esperimenti/bin_G_$B /tmp/cfgG.txt 2>&1 | strip | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
      echo "$D;$B;$KEY;${K:-X}" >> "$OUT"
    done
  done
  echo "  delta $D completato ($(date +%H:%M))"
done
echo BLOCCO_G_FINITO
