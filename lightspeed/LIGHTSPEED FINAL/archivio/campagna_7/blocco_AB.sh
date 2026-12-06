#!/bin/bash
# BLOCCO A+B unificato - la negation map contro DIVERSE tabelle dei salti.
#
# Due domande in una matrice sola:
#   A) quanto di K dipende dalla tabella dei salti invece che dal metodo?
#   B) il -33% della negation map regge su tabelle diverse, o era un artefatto
#      del seme 12345?
#
# Schema immune agli errori di stanotte:
#   - due binari COSTRUITI PRIMA e usati per nome (bin_ON / bin_OFF), mai
#     lightspeed_core, che make puo' lasciare indietro (mv conserva la mtime);
#   - bracci INTRECCIATI: per ogni chiave, ON e subito dopo OFF;
#   - una riga scritta su disco per ogni misura -> ripartibile dopo un reset;
#   - guardia termica: la macchina si e' gia' resettata sotto carico il 30/08.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
OUT="$ROOT/archivio/campagna_7/dati/blocco_AB.csv"
[ -f "$OUT" ] || echo "seme;dim_tabella;chiave;K_on;K_off" > "$OUT"
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
guardia() { while :; do t=$(nvidia-smi --query-gpu=temperature.gpu --format=csv,noheader,nounits 2>/dev/null); [ -z "$t" ] && return; [ "$t" -lt 88 ] && return; echo "  [guardia] ${t}C, attendo" >&2; sleep 60; done; }
esegui() { # binario config -> K
  timeout 400 ./$1 "$2" > /tmp/campagna_run.log 2>&1
  strip < /tmp/campagna_run.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/'
}
for SEME in 12345 1 7 99 4242 31337 777 555 20260901 8888; do
 for DIM in 256 512; do
  fatte=$(awk -F';' -v s=$SEME -v d=$DIM 'NR>1&&$1==s&&$2==d' "$OUT" | wc -l)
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
    sed -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" \
        -e "s/^TAME_SEEDS=.*/TAME_SEEDS=131072/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=262144/" \
        -e "s/^DP_MODULUS=.*/DP_MODULUS=8/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
        -e "s/^JUMP_TABLE_SEED=.*/JUMP_TABLE_SEED=$SEME/" \
        -e "s/^JUMP_TABLE_SIZE=.*/JUMP_TABLE_SIZE=$DIM/" \
        -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" config/config_selftest_48.txt > /tmp/campagna_cfg.txt
    guardia
    KON=$(esegui archivio/binari_esperimenti/bin_ON  /tmp/campagna_cfg.txt)
    KOFF=$(esegui archivio/binari_esperimenti/bin_OFF /tmp/campagna_cfg.txt)
    echo "$SEME;$DIM;$KEY;${KON:-X};${KOFF:-X}" >> "$OUT"
  done
  echo "  seme $SEME  voci $DIM  completato  ($(date +%H:%M))"
 done
done
echo BLOCCO_AB_FINITO
