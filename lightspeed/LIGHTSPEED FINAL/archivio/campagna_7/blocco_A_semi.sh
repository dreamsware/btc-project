#!/bin/bash
# BLOCCO A - quanto di K dipende dalla TABELLA DEI SALTI?
#
# Tutte le misure del 31/08 hanno usato JUMP_TABLE_SEED=12345 e 256 voci: una
# sola tabella. Se K dipende sensibilmente dalla tabella, allora non stavamo
# misurando il metodo ma quell'istanza, e ogni confronto fatto finora va riletto.
#
# Variabili: seme (10 valori) x dimensione tabella (256, 512) x 40 chiavi.
# Ripartibile: salta le combinazioni gia' presenti nel CSV.
# Guardia termica: sopra 88 gradi aspetta, perche' questa macchina si e' gia'
# resettata a freddo sotto carico il 30/08.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_A.csv"
[ -f "$OUT" ] || echo "seme;dim_tabella;chiave;K" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() {
  while :; do
    t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null)
    [ -z "$t" ] && return
    [ "$t" -lt 88 ] && return
    echo "  [guardia] GPU a ${t}C, attendo 60s" >&2; sleep 60
  done
}
for SEME in 12345 1 7 99 4242 31337 777 555 20260901 8888; do
 for DIM in 256 512; do
  for i in $(seq 1 40); do
    grep -q "^$SEME;$DIM;" <(awk -F';' -v s=$SEME -v d=$DIM '$1==s&&$2==d{print $0}' "$OUT") 2>/dev/null
    n=$(awk -F';' -v s=$SEME -v d=$DIM 'NR>1&&$1==s&&$2==d' "$OUT" | wc -l)
    [ "$n" -ge "$i" ] && continue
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
    sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" \
        -e "s/^TAME_SEEDS=.*/TAME_SEEDS=131072/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=262144/" \
        -e "s/^DP_MODULUS=.*/DP_MODULUS=8/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
        -e "s/^JUMP_TABLE_SEED=.*/JUMP_TABLE_SEED=$SEME/" \
        -e "s/^JUMP_TABLE_SIZE=.*/JUMP_TABLE_SIZE=$DIM/" \
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgA_$$.txt
    guardia
    timeout 400 ./lightspeed_core /tmp/cfgA_$$.txt > /tmp/runA_$$.log 2>&1
    K=$(strip < /tmp/runA_$$.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
    echo "$SEME;$DIM;$KEY;${K:-X}" >> "$OUT"
  done
  echo "  seme $SEME dim $DIM: fatto ($(date +%H:%M))"
 done
done
rm -f /tmp/cfgA_$$.txt /tmp/runA_$$.log
echo BLOCCO_A_FINITO
