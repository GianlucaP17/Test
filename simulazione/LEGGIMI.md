# Simulatore dello sfasatore

Fa girare lo sketch **così com'è** (`#include` del file `.ino`) su un PC Linux,
collegato a un motore simulato. Per ogni giro misura a quanti gradi prima del PMS
parte davvero l'impulso d'uscita. Serve a confrontare due versioni e a trovare
difetti di logica. **Non sostituisce la prova sul motore con la pistola
stroboscopica.**

## Come si usa

Serve solo `g++` (C++17).

```sh
./esegui.sh v19                 # tutti gli scenari sulla v19
./esegui.sh v20                 # tutti gli scenari sulla v20
./esegui.sh v20 giro strappo    # solo alcuni scenari
./curva_prova.sh                # prova la curva d'anticipo su due COPIE della v20
```

`esegui.sh` compila `sim_v19` / `sim_v20` (file eseguibili, non vanno nel
repository). Il programma si può poi lanciare anche da solo:

```sh
./sim_v20 giro                  # uno scenario
./sim_v20 giro -v               # mostra anche cosa scrive sul monitor seriale
./sim_v20 sgancio -d 6.9 7.2    # elenca le scintille giro per giro tra 6,9 e 7,2 s
```

## Cosa stampa

Per ogni fase dello scenario:

| colonna | significato |
|---|---|
| giri | passaggi al PMS nella fase |
| scint. | giri con almeno una scintilla |
| manca | giri senza scintilla |
| doppie | giri con più di una scintilla |
| ant.min / med / max | anticipo misurato, gradi prima del PMS (negativo = dopo il PMS) |
| fuori1.5 | scintille a più di 1,5° dal valore atteso |

Il motore simulato dà sistematicamente circa −0,2° (17,8 invece di 18), per come
è modellato il rallentamento in compressione. Vale per tutte le versioni.

## Scenari

| scenario | cosa prova |
|---|---|
| giro | uso normale: pedivella 350 giri, minimo, 1800→7200, tenuta, rilascio |
| giro_wrap | come giro, ma `micros()` riparte da zero durante l'accelerazione |
| riavvio | si spegne fermo **sopra** una tacca, riavvio dopo 3 s con la chiave accesa |
| riavvio_normale | come riavvio, ma fermo lontano dalle tacche |
| pedivella_lenta | pedivella a 200 giri |
| motorino | motorino d'avviamento a 550 giri |
| strappo | gas spalancato 1800→7400 in 1 s, poi chiuso 7400→2000 in 1,5 s |
| seriale_con_acapo | comando `18` + a capo a 6000 giri |
| seriale_senza_acapo | comando `18` **senza** a capo ("Nessun fine riga") a 6000 giri |
| diagnosi_in_moto | comando `d` a 6000 giri |
| comando_in_diagnosi | `d`, poi `18` e `c3` a 20 ms di distanza, a 7000 giri |
| comando_in_moto | `16` e poi `c2.5` a 7000 giri, poi minimo (salvataggio in memoria) |
| anticipo12_alti | anticipo 12°, limitatore 9000, fino a 8500 giri |
| sgancio | a 7000 giri manca una volta la 2ª tacca |
| limitatore | si chiedono 8200 giri con il limitatore a 7500 |
| minimo_4 / minimo_irregolare | minimo con variazione casuale ±4% / ±8% da un giro all'altro |
| curva / curva_forte | solo con `curva_prova.sh`: CURVA_MENO {0,0,10,30} e {0,0,40,80} |

## Il modello

- **Motore**: angolo di manovella calcolato a passi di 0,25 µs. I giri medi seguono
  il profilo dello scenario. La velocità rallenta vicino al PMS:
  `giri · (1 − a·cos φ)` con `a = min(0,4; 140/giri)`. Negli scenari "minimo" la
  variazione da un giro all'altro cambia a 60° dopo il PMS (lo scoppio).
- **Segnale** (attivo basso, come con il pull-up su D32):
  - 1ª tacca a 37° prima del PMS (34 + c3), 2ª tacca 32,7° dopo, larghe 6°;
  - 12 onde dello statore larghe 1,5° (al massimo 250 µs), a 5, 17, 65, 77, …, 305, 317° dopo il PMS;
  - nessuna onda tra le due tacche.
- **Interrupt**: ingresso con 3 µs di latenza, timer con 2 µs. Non si annidano. Durante una
  scrittura in memoria (NVS, 1,5 ms nel modello) restano fermi. `loop()` a vuoto
  dura 3 µs.
- **Seriale**: 115200 baud con FIFO da 128 byte. Senza `setTxBufferSize()` chi
  scrive aspetta che ci sia posto, come nel core 3.x. Ogni riga copiata ferma gli
  interrupt per il tempo della copia. `readStringUntil` aspetta fino a 1000 ms,
  come `Stream`.

## Limiti (da tenere presenti leggendo i numeri)

- Larghezze degli impulsi, posizione delle onde dello statore e rallentamento in
  compressione sono **inventati**: plausibili, ma non misurati sul tuo motore.
  Puoi metterci i tuoi valori (`THETA1_BTDC`, `DELTA`, `W_TACCA`, `statore`
  all'inizio di `sim.cpp`), per esempio prendendoli dalla diagnosi `d`.
- Il motore **non reagisce** alle scintille: i giri seguono il profilo anche se
  manca una scintilla o se parte troppo presto.
- Gli interrupt interrompono il programma principale solo tra un giro di
  `loop()` e l'altro e durante le attese (seriale, `delay`), non a metà di
  un'istruzione come sul processore vero.
- Quando un profilo porta il motore a 0 giri in mezzo secondo (scenari
  "riavvio"), negli ultimi giri sotto i 900 la logica di avviamento anticipa più
  del valore impostato: calcola dal giro prima, che era più veloce. Per esempio
  26,7° a 630 giri e circa 35° nell'ultimo mezzo giro prima di fermarsi. Succede
  uguale nella v19 e nella v20, ed è il limite di qualsiasi calcolo fatto sul
  giro precedente. Lo scenario riavvio_normale sposta il motore avanti di un
  giro mentre è fermo, così quella scintilla non viene contata nel riavvio.
