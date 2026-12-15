#!/bin/sh
# Prova la curva di anticipo su una COPIA della v20 (l'originale resta a zero).
# Uso: ./curva_prova.sh
set -e
cd "$(dirname "$0")"
T=$(mktemp -d)
for C in "0,    0,   10,   30:curva" "0,    0,   40,   80:curva_forte"; do
  VAL=${C%%:*}; SCEN=${C##*:}
  mkdir -p "$T/$SCEN"
  sed "s/const int32_t  CURVA_MENO\[N_CURVA\] = {    0,    0,    0,    0 };/const int32_t  CURVA_MENO[N_CURVA] = { $VAL };/" \
      ../sfasatore_esp32_v20/sfasatore_esp32_v20.ino > "$T/$SCEN/prova.ino"
  grep -q "CURVA_MENO\[N_CURVA\] = { $VAL }" "$T/$SCEN/prova.ino"
  g++ -O2 -std=gnu++17 -I mock -DSKETCH="\"$T/$SCEN/prova.ino\"" sim.cpp -o "$T/sim_$SCEN"
  "$T/sim_$SCEN" "$SCEN"; echo
done
rm -rf "$T"
