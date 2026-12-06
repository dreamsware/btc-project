#!/bin/bash
# BLOCCO F - se wild+ e wild- collassano in una famiglia sola sotto la negation
# map, allora con la simmetria ACCESA il rapporto ottimale tame:wild deve
# cambiare: non piu' 1:2 (che ha senso con tre branchi indipendenti) ma verso
# 1:1 (due branchi effettivi). Previsione secca, facile da falsificare.
#
# Totale canguri costante a 393.216 per non confondere l'effetto del rapporto
# con quello della dimensione del branco.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_F.csv"
[ -f "$OUT" ] || echo "rapporto;tame;wild;braccio;chiave;K" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; sleep 60; done; }
# rapporti a totale costante 393216: tame:wild = 1:1, 1:2, 1:3, 2:1
for SPEC in "1a1 196608 196608" "1a2 131072 262144" "1a3 98304 294912" "2a1 262144 131072"; do
 set -- $SPEC; RAP=$1; T=$2; W=$3
 fatte=$(awk -F';' -v r=$RAP 'NR>1&&$1==r' "$OUT" | wc -l)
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
  sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" -e "s/^TAME_SEEDS=.*/TAME_SEEDS=$T/" \
      -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=$W/" -e "s/^DP_MODULUS=.*/DP_MODULUS=8/" \
      -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
      -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgF.txt
  guardia
  for B in ON OFF; do
    timeout 400 ./bin_$B /tmp/cfgF.txt > /tmp/runF.log 2>&1
    K=$(strip < /tmp/runF.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
    echo "$RAP;$T;$W;$B;$KEY;${K:-X}" >> "$OUT"
  done
 done
 echo "  rapporto $RAP completato ($(date +%H:%M))"
done
echo BLOCCO_F_FINITO
