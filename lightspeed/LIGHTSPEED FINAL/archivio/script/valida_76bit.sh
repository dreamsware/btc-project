#!/bin/bash
# VALIDAZIONE A 76 BIT — chiave nota, generata a caso al momento.
#
# Rispetto al self-test a 48 bit cambia UNA cosa sola: l'intervallo.
# Dimensionamento calcolato, non tentato:
#   sqrt(N) = 2^37.5 = 1,944e11
#   DP = 2^17  -> a K=3 genera 4,45M DP su 8,39M di capacita' (53%): non trabocca
#   n  = 393.216 canguri -> sovraccarico n*DP/sqrt(N) = 0,265, identico ai 48 bit
#   STEPS_PER_CYCLE=1024 -> ogni lancio dura ~0,3 s: il desktop non si blocca
#
# La validazione vera non e' "trova qualcosa": e' che la chiave trovata sia
# ESATTAMENTE quella generata. Il confronto e' automatico qui sotto.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # LIGHTSPEED root, wherever the folder lives
PUZZLE_DIR="${PUZZLE_DIR:-$ROOT/../PUZZLE_DATASET}"
cd "$ROOT" || exit 1
strip() { sed 's/\x1b\[[0-9;]*m//g'; }
N=${1:-3}
echo "chiave_vera;chiave_trovata;esito;K_effective;hop;secondi" > archivio/misure/valida76.csv
for i in $(seq 1 $N); do
  read -r KEY PUB <<< "$(python3 - <<PY
import random, sys
sys.path.insert(0,"$PUZZLE_DIR/script")
from verifica_chiavi import mul
random.seed(760000+$i)
k = random.randrange(2**75, 2**76)
x, y = mul(k)
print(f"{k:064x}", ("02" if y%2==0 else "03")+f"{x:064x}")
PY
)"
  echo "  --- chiave $i/$N: 0x${KEY:44} ---"
  sed -e "s|^START_RANGE=.*|START_RANGE=0000000000000000000000000000000000000000000008000000000000000000|" \
      -e "s|^END_RANGE=.*|END_RANGE=000000000000000000000000000000000000000000000fffffffffffffffffff|" \
      -e "s|^PUBLIC_KEY=.*|PUBLIC_KEY=$PUB|" \
      -e "s/^KANGAROOS_PER_THREAD=.*/KANGAROOS_PER_THREAD=8/" \
      -e "s/^TAME_SEEDS=.*/TAME_SEEDS=131072/" -e "s/^WILD_KANGAROOS=.*/WILD_KANGAROOS=262144/" \
      -e "s/^DP_MODULUS=.*/DP_MODULUS=131072/" -e "s/^MAX_HOPS=.*/MAX_HOPS=65536/" \
      -e "s/^STEPS_PER_CYCLE=.*/STEPS_PER_CYCLE=1024/" \
      config/config_selftest_48.txt > /tmp/cfg76_$i.txt
  T0=$(date +%s)
  timeout 2400 ./lightspeed_core /tmp/cfg76_$i.txt > /tmp/run76_$i.log 2>&1
  T1=$(date +%s)
  TROV=$(strip < /tmp/run76_$i.log | grep -a "Private Key Found" | tail -1 | grep -oE "0x[0-9a-f]+" | tr -d '0x' | tail -c 65)
  TROV=$(strip < /tmp/run76_$i.log | grep -aoE "Private Key Found: 0x[0-9a-f]{64}" | tail -1 | sed 's/.*0x//')
  KE=$(strip < /tmp/run76_$i.log | grep -a "K_effective =" | tail -1 | sed 's/.*K_effective = *\([0-9.]*\).*/\1/')
  H=$(strip < /tmp/run76_$i.log | grep -a "total_hops=" | tail -1 | sed 's/.*total_hops=\([0-9.e+]*\).*/\1/')
  if [ "$TROV" = "$KEY" ]; then ES="CORRETTA"; else ES="${TROV:-NON_TROVATA}"; fi
  echo "  esito: $ES   K=${KE:-?}   $((T1-T0)) s"
  echo "$KEY;${TROV:-};$ES;${KE:-};${H:-};$((T1-T0))" >> archivio/misure/valida76.csv
done
echo VALIDA76_FINITO
