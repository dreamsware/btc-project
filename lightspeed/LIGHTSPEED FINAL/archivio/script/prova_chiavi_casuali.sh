#!/bin/bash
# Finora abbiamo variato il SEME dei salti ma il bersaglio e' sempre stato lo
# stesso: db22d0e56040, che sta al 71,3% del suo intervallo. Il costo del
# kangaroo dipende da DOVE sta la chiave. Un K medio onesto si misura su chiavi
# CASUALI nell'intervallo, non su una sola.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
echo "chiave;posizione;K_effective;hop;secondi;chiave_ritrovata" > archivio/misure/sweep_chiavi.csv
for i in $(seq 1 12); do
  read -r K POS PUB <<< "$(python3 - <<PY
import random, sys
sys.path.insert(0,"$PUZZLE_DIR/script")
from verifica_chiavi import mul
random.seed(1000+$i)
lo, hi = 2**47, 2**48
k = random.randrange(lo, hi)
x, y = mul(k)
print(f"{k:012x}", f"{(k-lo)/lo:.4f}", ("02" if y%2==0 else "03")+f"{x:064x}")
PY
)"
  sed -e "s/^TAME_SEEDS=.*/TAME_SEEDS=262144/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=524288/" \
      -e "s/^DP_MODULUS=.*/DP_MODULUS=4/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
      -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgk.txt
  timeout 300 ./lightspeed_core /tmp/cfgk.txt > /tmp/runk.log 2>&1
  KE=$(strip < /tmp/runk.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  H=$(strip < /tmp/runk.log  | grep -a "total_hops=" | tail -1 | sed 's/.*total_hops=\([0-9.e+]*\).*/\1/')
  T=$(strip < /tmp/runk.log  | grep -aoE "time=[0-9.]+s" | tail -1 | tr -d 'times=')
  OK=$(strip < /tmp/runk.log | grep -ac "$K")
  echo "$K;$POS;${KE:-NONSOLTO};${H:-};${T:-};${OK:-0}" | tee -a archivio/misure/sweep_chiavi.csv
done
echo FINITO_CHIAVI
