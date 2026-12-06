#!/bin/bash
# K ha una dispersione enorme (coefficiente di variazione ~0,75): con 12 chiavi
# l'errore sulla media e' +-30% e due configurazioni vicine non si distinguono.
# Qui: 60 chiavi casuali per configurazione. Un run dura ~1 s, quindi costa poco.
#   uso: prova_K_serio.sh <tame> <wild> <dp> <n_chiavi> <file_uscita>
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
T=$1; W=$2; DP=$3; N=$4; OUT=$5
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
echo "chiave;posizione;K_effective;hop" > "$OUT"
for i in $(seq 1 $N); do
  read -r KEY POS PUB <<< "$(python3 - <<PY
import random, sys
sys.path.insert(0,"$PUZZLE_DIR/script")
from verifica_chiavi import mul
random.seed(50000+$i)
lo, hi = 2**47, 2**48
k = random.randrange(lo, hi)
x, y = mul(k)
print(f"{k:012x}", f"{(k-lo)/lo:.4f}", ("02" if y%2==0 else "03")+f"{x:064x}")
PY
)"
  sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" \
      -e "s/^TAME_SEEDS=.*/TAME_SEEDS=$T/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=$W/" \
      -e "s/^DP_MODULUS=.*/DP_MODULUS=$DP/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
      -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfg_serio_$$.txt
  timeout 300 ./lightspeed_core /tmp/cfg_serio_$$.txt > /tmp/run_serio_$$.log 2>&1
  KE=$(strip < /tmp/run_serio_$$.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  H=$(strip < /tmp/run_serio_$$.log | grep -a "total_hops=" | tail -1 | sed 's/.*total_hops=\([0-9.e+]*\).*/\1/')
  echo "$KEY;$POS;${KE:-NONSOLTO};${H:-}" >> "$OUT"
  [ $((i % 15)) -eq 0 ] && echo "  ...$i/$N"
done
rm -f /tmp/cfg_serio_$$.txt /tmp/run_serio_$$.log
echo "FINITO $OUT"
