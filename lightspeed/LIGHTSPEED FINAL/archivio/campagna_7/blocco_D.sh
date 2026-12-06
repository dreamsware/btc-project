#!/bin/bash
# BLOCCO D - da dove viene il 27% che ci costa la negation map?
#
# Il blocco C ha escluso i cicli sterili: la fuga dal 2-ciclo vale il 5%, e il
# 2-ciclo e' di gran lunga il ciclo piu' frequente. Quindi il costo e' altrove.
# Ipotesi: le collisioni che la simmetria produce vengono in buona parte
# SCARTATE - fusioni specchio WILD+/WILD- che portano informazione zero, o
# chiavi ricostruite male dalla contabilita' del segno. Il solver ha gia' i
# contatori: [COLL_CNT] con matches, useless(mirror), false positives.
# Li raccogliamo con simmetria accesa e spenta, sulle stesse chiavi, alternati.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_D.csv"
[ -f "$OUT" ] || echo "seme;chiave;braccio;K;matches;useless;falsi;reseed" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; sleep 60; done; }
misura() { # binario etichetta seme chiave
  timeout 400 ./$1 /tmp/cfgD.txt > /tmp/runD.log 2>&1
  L=$(strip < /tmp/runD.log | grep -a "COLL_CNT" | tail -1)
  K=$(strip < /tmp/runD.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  M=$(echo "$L" | grep -oE "matches=[0-9]+" | tr -d 'matches=')
  U=$(echo "$L" | grep -oE "useless\(mirror\)=[0-9-]+" | grep -oE "[0-9-]+$")
  F=$(echo "$L" | grep -oE "false positives=[0-9-]+" | grep -oE "[0-9-]+$")
  R=$(echo "$L" | grep -oE "reseeded=[0-9-]+" | grep -oE "[0-9-]+$")
  echo "$3;$4;$2;${K:-X};${M:-0};${U:-0};${F:-0};${R:-0}" >> "$OUT"
}
for SEME in 12345 1 7; do
  fatte=$(awk -F';' -v s=$SEME 'NR>1&&$1==s' "$OUT" | wc -l)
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
        -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" -e "s/^JUMP_TABLE_SEED=.*/JUMP_TABLE_SEED=$SEME/" \
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgD.txt
    guardia
    misura archivio/binari_esperimenti/bin_ON  ON  "$SEME" "$KEY"
    misura archivio/binari_esperimenti/bin_OFF OFF "$SEME" "$KEY"
  done
  echo "  seme $SEME completato ($(date +%H:%M))"
done
echo BLOCCO_D_FINITO
