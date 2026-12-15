#!/bin/sh
# Compila il simulatore per una versione dello sketch ed esegue tutti gli scenari.
# Uso: ./esegui.sh v19   oppure   ./esegui.sh v20
set -e
cd "$(dirname "$0")"
V=${1:-v19}
g++ -O2 -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -I mock \
    -DSKETCH="\"../sfasatore_esp32_$V/sfasatore_esp32_$V.ino\"" sim.cpp -o "sim_$V"
shift || true
SCENARI=${*:-"giro giro_wrap riavvio riavvio_normale pedivella_lenta motorino strappo seriale_con_acapo seriale_senza_acapo diagnosi_in_moto comando_in_diagnosi comando_in_moto anticipo12_alti sgancio limitatore minimo_4 minimo_irregolare"}
for s in $SCENARI; do "./sim_$V" "$s"; echo; done
