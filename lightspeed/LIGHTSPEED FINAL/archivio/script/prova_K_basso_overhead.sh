#!/bin/bash
# Verifica quantitativa: K = K_metodo + n_canguri*D/sqrt(N).
# Config precedente: 786.432 canguri, D=4 -> sovraccarico 0,265, K misurato 2,61.
# Qui: 393.216 canguri (dove il throughput satura comunque), D=2
#      -> sovraccarico 0,066, cioe' 4 volte piu' piccolo.
# Previsione: K scende a ~2,17. Se ci va, il modello e' giusto e sappiamo
# esattamente quanto vale ciascun pezzo.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
echo "chiave;posizione;K_effective;hop;secondi" > archivio/misure/sweep_K_lowov.csv
for i in $(seq 1 12); do
  read -r KEY POS PUB <<< "$(python3 - <<PY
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
  sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" \
      -e "s/^TAME_SEEDS=.*/TAME_SEEDS=131072/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=262144/" \
      -e "s/^DP_MODULUS=.*/DP_MODULUS=2/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
      -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfg_lowov.txt
  timeout 300 ./lightspeed_core /tmp/cfg_lowov.txt > /tmp/run_lowov.log 2>&1
  KE=$(strip < /tmp/run_lowov.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  H=$(strip < /tmp/run_lowov.log | grep -a "total_hops=" | tail -1 | sed 's/.*total_hops=\([0-9.e+]*\).*/\1/')
  T=$(strip < /tmp/run_lowov.log | grep -aoE "time=[0-9.]+s" | tail -1 | tr -d 'times=')
  echo "$KEY;$POS;${KE:-NONSOLTO};${H:-};${T:-}" >> archivio/misure/sweep_K_lowov.csv
  echo "  chiave $i: K=${KE:-NONSOLTO}"
done
echo LOWOV_FINITO
