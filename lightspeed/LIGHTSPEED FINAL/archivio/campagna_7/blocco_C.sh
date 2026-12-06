#!/bin/bash
# BLOCCO C - la fuga dal 2-ciclo serve a qualcosa?
#
# Tre varianti della stessa riga, tutte con la negation map ACCESA (senza
# simmetria i 2-cicli non esistono e la fuga e' irrilevante):
#   C1  j+1 dalla stessa tabella   <- quello che abbiamo sempre avuto
#   C2  NESSUNA fuga               <- mai provato: e se non servisse?
#   C3  j + meta' tabella          <- fuga "lontana" nello spazio degli indici
# Binari costruiti PRIMA, poi alternati chiave per chiave.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
SRC=kernels/kangaroo_kernels.cu
cp $SRC $SRC.campagnaC

costruisci() { # nome sostituzione1 sostituzione2
  cp $SRC.campagnaC $SRC
  python3 "$ROOT/archivio/campagna_7/patch_fuga.py" "$2" "$3"
  touch $SRC
  make 2>&1 | grep -aE "Compilazione completata|error" | head -1
  cp lightspeed_core "bin_$1"
  echo "  costruito bin_$1 ($(stat -c%s bin_$1) byte)"
}
costruisci C1 '        if (j == kprev_arr[k]) j = (j + 1) & jts_mask;' \
              '                if (j_next == kprev_arr[k]) j_next = (j_next + 1) & jts_mask;'
costruisci C2 '        // C2: nessuna fuga dal 2-ciclo' \
              '                // C2: nessuna fuga dal 2-ciclo'
costruisci C3 '        if (j == kprev_arr[k]) j = (j + ((jts_mask+1)>>1)) & jts_mask;' \
              '                if (j_next == kprev_arr[k]) j_next = (j_next + ((jts_mask+1)>>1)) & jts_mask;'
cp $SRC.campagnaC $SRC; touch $SRC; make 2>&1 | grep -aE "Compilazione completata" | head -1
rm -f $SRC.campagnaC

OUT="$ROOT/archivio/campagna_7/dati/blocco_C.csv"
[ -f "$OUT" ] || echo "seme;chiave;K_C1;K_C2;K_C3" > "$OUT"
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; sleep 60; done; }
esegui() { timeout 400 ./$1 /tmp/cfgC.txt > /tmp/runC.log 2>&1; strip < /tmp/runC.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/'; }
for SEME in 12345 1 7 99 4242; do
  fatte=$(awk -F';' -v s=$SEME 'NR>1&&$1==s' "$OUT" | wc -l)
  for i in $(seq 1 40); do
    [ "$i" -le "$fatte" ] && continue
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
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgC.txt
    guardia
    A=$(esegui archivio/binari_esperimenti/bin_C1); B=$(esegui archivio/binari_esperimenti/bin_C2); C=$(esegui archivio/binari_esperimenti/bin_C3)
    echo "$SEME;$KEY;${A:-X};${B:-X};${C:-X}" >> "$OUT"
  done
  echo "  seme $SEME completato ($(date +%H:%M))"
done
echo BLOCCO_C_FINITO
