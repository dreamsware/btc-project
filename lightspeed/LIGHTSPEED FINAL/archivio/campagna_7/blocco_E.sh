#!/bin/bash
# BLOCCO E - CHE TIPO di collisione troviamo, con e senza simmetria?
#
# Il blocco C ha escluso i cicli (max 5%), il D ha escluso le collisioni
# scartate (contatori a zero). Resta il cammino. L'indizio: con la simmetria
# accesa 12 run su 55 risolvono senza incrementare il contatore cross-type.
# Ipotesi: con la negation map troviamo piu' spesso collisioni che NON sono
# tame/wild - cioe' che portano poca o nessuna informazione e costringono a
# proseguire. Il solver stampa gia' il tipo: "[COLLISION] Type: X-Y (inv_xor=Z)".
# Nessuna modifica al codice, solo cattura e conteggio.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_E.csv"
[ -f "$OUT" ] || echo "seme;chiave;braccio;K;n_collisioni;tipi" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; sleep 60; done; }
misura() { # binario etichetta seme chiave
  timeout 400 ./$1 /tmp/cfgE.txt > /tmp/runE.log 2>&1
  K=$(strip < /tmp/runE.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  T=$(strip < /tmp/runE.log | grep -aoE "\[COLLISION\] Type: [A-Z+-]+ \(inv_xor=[01]\)" | sed 's/.*Type: //; s/ (inv_xor=/_x/; s/)//' | paste -sd, -)
  N=$(strip < /tmp/runE.log | grep -ac "\[COLLISION\] Type:")
  echo "$3;$4;$2;${K:-X};${N:-0};${T:-nessuna}" >> "$OUT"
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
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/cfgE.txt
    guardia
    misura archivio/binari_esperimenti/bin_ON  ON  "$SEME" "$KEY"
    misura archivio/binari_esperimenti/bin_OFF OFF "$SEME" "$KEY"
  done
  echo "  seme $SEME completato ($(date +%H:%M))"
done
echo BLOCCO_E_FINITO
