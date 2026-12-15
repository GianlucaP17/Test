# Revisione dello sfasatore v19 (Phantom F12, ESP32)

## In breve

**Non va rifatto da capo.** L'impostazione è giusta e ben pensata:
- l'interrupt annota solo l'istante di ogni fronte e il `loop` elabora con calma;
- la scintilla parte da un timer hardware, con il tempo di elaborazione già sottratto;
- il ritardo si calcola dal tempo **tra le due tacche** e non dal giro intero, così si tiene conto del rallentamento in compressione;
- in avviamento la 2ª tacca si riconosce dall'assenza di onde dello statore tra le due tacche.

Con i tuoi valori attuali (18° fissi, limitatore 7500) la v19 fa il suo lavoro, e il simulatore lo conferma: a regime costante dà 17,7–17,9° dal minimo a 7200 giri. In accelerazione e in rilascio si sposta fino a 17,3° e 18,8°.

Ci sono però **tre difetti veri**. Nell'uso di tutti i giorni si notano poco, ma basta cambiare l'anticipo, impostare il monitor seriale in un altro modo o perdere una tacca per avere scintille perse o fuori posto. Ci sono poi alcune migliorie utili.

Ho messo tutto in **`sfasatore_esp32_v20/sfasatore_esp32_v20.ino`**: stessi collegamenti, stessi comandi, e tiene i parametri che hai già salvato. La v19 originale è in `sfasatore_esp32_v19/`, non modificata.

## Come l'ho verificato

1. **Compilazione reale.** v19 e v20 compilano con il core ESP32 Arduino **3.3.13** (scheda "ESP32 Dev Module") con tutti gli avvisi attivi: zero errori, zero avvisi.
2. **Sorgenti del core.** Le cose da cui dipendono i difetti le ho controllate nel codice del core, non a memoria:
   - `readStringUntil` aspetta fino a 1000 ms;
   - di serie la seriale non ha buffer di trasmissione, quindi chi stampa aspetta che la FIFO da 128 byte si svuoti;
   - gli interrupt non sono in IRAM (`CONFIG_ARDUINO_ISR_IRAM` non attivo), quindi restano fermi mentre si scrive nella flash;
   - `digitalWrite` prima di `pinMode` non fa nulla;
   - `timerWrite`/`timerAlarm` si possono chiamare dentro un interrupt;
   - il watchdog del loop, se scatta, riavvia l'ESP32.
3. **Simulatore** (cartella `simulazione/`, istruzioni in `simulazione/LEGGIMI.md`). Fa girare il tuo `.ino` **così com'è** su PC, collegato a un motore simulato:
   - 12 onde dello statore e 2 tacche larghe;
   - 1ª tacca a 37° prima del PMS (34 + c3), 2ª a 32,7° dopo;
   - rallentamento in compressione;
   - interrupt con la loro latenza, non annidabili e fermi durante le scritture in flash;
   - seriale a 115200 con la sua FIFO.

   Per ogni giro misura a quanti gradi prima del PMS parte davvero la scintilla. Ci sono 19 scenari, dalla pedivella a 200 giri fino a 8800 giri.

   **Limiti**: la forma del segnale è un modello (larghezze degli impulsi, posizione delle onde, rallentamento) e il motore simulato non reagisce alle scintille. Il simulatore serve a confrontare v19 e v20 e a trovare difetti di logica: **non sostituisce la prova con la pistola stroboscopica.**

## I tre difetti veri della v19

### 1. L'interrupt della scintilla blocca l'ESP32 per 200 µs (righe 87–92)

```cpp
void IRAM_ATTR scatta() {
  digitalWrite(PIN_OUT, HIGH);
  delayMicroseconds(IMPULSO_US);   // <-- 200 us fermo dentro l'interrupt
  ...
```

Per quei 200 µs non può partire nessun altro interrupt sullo stesso core, compreso quello dell'ingresso. Se intanto una tacca inizia o finisce, il suo istante viene annotato in ritardo: la tacca risulta più corta o più lunga del vero, e la 2ª tacca sembra arrivare più tardi.

Da lì parte una catena:
1. la larghezza sbagliata entra in `piuLargo`, il riferimento degli ultimi 40 impulsi (circa 3 giri);
2. le tacche vere rischiano di non superare la soglia `piuLargo/2`, e il giro si perde (sgancio);
3. comanda la logica di avviamento (vedi punto 4), la cui scintilla "di soccorso" cade proprio dentro la 2ª tacca;
4. e si ricomincia.

**Quando succede.** Con la tua taratura (c3) la 2ª tacca inizia a circa 4,3° prima del PMS (37 − 32,7). In 200 µs il volano gira di 9° a 7500 giri, 10,2° a 8500 e 10,8° a 9000. Il blocco copre l'inizio della 2ª tacca quando l'anticipo scende sotto circa **13° a 7500 giri, 14,5° a 8500, 15° a 9000**. Con 18° servirebbero oltre 11.000 giri: ecco perché a te funziona. Dopo una tacca persa, invece, la catena può partire a qualunque anticipo.

| Simulazione | v19 | v20 |
|---|---|---|
| anticipo 12° (limitatore a 9000), a regime a 8500 giri: 425 giri | **150 scintille mancanti**, alcune 11° *dopo* il PMS, 18 sganci | 0 mancanti, 11,7–11,9° |
| 7000 giri, manca una volta la 2ª tacca | 2 mancanti, una a 10,9° dopo il PMS, poi alcuni giri a 21,8° | 0 mancanti, sempre 17,7–17,8° |

Ho controllato che la causa sia proprio questa: nella v19 ho cambiato **solo** l'impulso, rendendolo non bloccante, e le 150 mancanti diventano 0.

**Correzione v20**: l'interrupt alza l'uscita e programma un **secondo timer** che la riabbassa dopo 200 µs. L'impulso è identico, ma l'ESP32 non resta fermo.

### 2. Il monitor seriale può fermare tutto per 1 secondo (riga 373)

`Serial.readStringUntil('\n')` aspetta l'a capo fino a 1000 ms. Se il monitor seriale è impostato su **"Nessun fine riga"** (o solo CR), ogni comando ferma il `loop` per 1 secondo, e senza `loop` non partono scintille.

Anche la diagnosi `d` (righe 329–342) blocca. Stampa una cinquantina di righe tutte insieme, ma la FIFO della seriale contiene solo 128 byte: il loop resta fermo finché quasi tutto non è spedito, più di un decimo di secondo. Inoltre butta via la coda degli impulsi (`qLetti = qScritti`). Un comando scritto subito dopo peggiora le cose.

| Simulazione | v19 | v20 |
|---|---|---|
| `18` senza a capo, a 6000 giri | **102 giri senza scintilla su 120**, più una a 166° prima del PMS | 0 |
| `d` a 6000 giri | 12 mancanti su 50, scintille a 0,8° e 21,8° | 0 |
| `d`, poi `18` e `c3` a 7000 giri | 14 mancanti su 70, 1 doppia, scintille fino a **69° prima** e 107° dopo il PMS | 0, sempre 17,7–17,8° |

**Correzione v20**:
- i caratteri si leggono man mano e il comando parte al fine riga (`\n` **oppure** `\r`), senza mai aspettare;
- la seriale ha un buffer di trasmissione da 1 KB (`Serial.setTxBufferSize`);
- la diagnosi si stampa una riga alla volta, solo quando c'è posto.

### 3. Alla ripartenza resta la memoria degli impulsi vecchi (righe 300–307)

Se il motore riparte dopo più di 1 s fermo, la v19 azzera lo stato del giro, ma **non** la memoria delle larghezze (`durate[]`, `nVisti`, `piuLargo`). Succede quando il motore riparte senza che l'ESP32 si sia spento, per esempio se si è spento da solo e lo riavvii con la chiave sempre accesa. Per i primi giri le tacche vengono confrontate con le larghezze di prima.

Se poi a motore fermo il segnale resta basso (pick-up fermo davanti a una tacca), l'ultimo impulso risulta lungo secondi e il riferimento diventa enorme.

| Simulazione: motore spento, riavvio dopo 3 s | v19 | v20 |
|---|---|---|
| fermo lontano dalle tacche, poi minimo | 11 giri su 42 a ~22° (logica di avviamento) invece di 18° | 0 fuori posto (17,9–18,6°) |
| fermo davanti a una tacca, poi minimo | 24 giri su 42 a ~22° | 0 fuori posto (17,9–18,4°) |

**Correzione v20**: a motore fermo si azzera anche la memoria delle larghezze, e si riparte esattamente come alla prima accensione.

## Altre cose sistemate

**4. Ripiego dopo uno sgancio (righe 128–161).** Se il giro si perde in marcia, per qualche giro lavora la logica di avviamento. Nella v19 vuol dire:
- **anticipo di avviamento (22°) anche a 7000 giri**;
- tempi `intAvvio` fermi a quando hai avviato, perché in marcia non si aggiornano (riga 134);
- nessun limitatore.

Nella v20:
- quei tempi si aggiornano sempre;
- sopra i 900 giri si usa l'**anticipo di marcia** e si rispetta il limitatore, come dice già il tuo commento alla riga 104 ("sopra usa l'anticipo impostato");
- la tacca viene esaminata prima dalla logica di marcia e poi da quella di avviamento, così anche il giro in cui si accorge dello sgancio ha la sua scintilla.

Nell'uso normale l'unico effetto è nei primi giri dopo l'avviamento, prima dell'aggancio: se il motore è già sopra i 900 giri si punta all'anticipo di marcia invece che a quello di avviamento. Nel simulatore, mentre il motore sale da 350 a 1800 giri, si ottiene 9,3–16,2° (v19: 9,3–20,6°). È più basso del valore impostato perché il calcolo usa il giro prima, che era più lento.

**5. Scritture in memoria a motore acceso (righe 381, 391, 401, 417).** Mentre la flash scrive, gli interrupt sono fermi: di solito per una frazione di millisecondo o qualche millisecondo, ma molto di più se la memoria deve cancellare un settore. Nel simulatore, scrivere `16` a 7000 giri costa alla v19 una scintilla persa e due fuori posto (0,8° e 21,8°).

Nella v20 il valore nuovo **vale subito**, ma viene **salvato** solo sotto i 2500 giri o a motore fermo. Il monitor lo dice:
- `>>> in uso da subito, lo salvo sotto i 2500 giri o a motore fermo`
- e poi `>>> salvato in memoria`.

Il comando `r` scrive subito, come prima: usalo a motore fermo.

**6. Previsione più precisa quando i giri cambiano.** Il ritardo usa il tempo tra le tacche del giro *prima*. La v20 lo corregge con quanto è cambiata la velocità nel tratto lungo appena finito (dalla 2ª tacca alla 1ª), entro un margine di sicurezza (fra ×0,75 e ×1,33). A regime costante il risultato è identico, quindi la tua taratura c3 resta valida.

| Simulazione | v19 | v20 |
|---|---|---|
| gas spalancato 1800→7400 in 1 s | 16,0–17,7° | 17,3–17,9° |
| chiusura 7400→2000 in 1,5 s | 17,8–18,8° | 17,8–18,0° |
| minimo irregolare ±4% da un giro all'altro | 16,6–19,2° | 17,3–18,4° |
| minimo molto irregolare ±8% | 0,7–23,5° (123 giri fuori di ±1,5°) | 15,1–20,5° (34 fuori) |

**7. Curva di anticipo facoltativa** (`CURVA_MENO`: decimi di grado da togliere in base ai giri, con interpolazione). **Di serie è tutta a zero**, cioè anticipo fisso come adesso. L'ho provata nel simulatore con due curve d'esempio: l'anticipo segue i giri entro 0,2°, senza scintille perse, anche quando scende a 10,6° a 8800 giri. Con la v19 non si poteva fare (vedi punto 1).

**8. Riga di stato più utile.** In più ci sono `tagli` (giri tagliati dal limitatore) e `tardive` (scintille partite in ritardo perché il calcolo è arrivato tardi; deve restare 0).

**9. Piccolezze**:
- watchdog del `loop`: se restasse bloccato per 5 s, l'ESP32 si riavvia da solo invece di lasciarti a piedi;
- messaggio d'errore per `c` fuori campo;
- tolta la variabile `tRif`, che non si usava;
- l'anticipo si memorizza in un modo solo: nella v19 il valore in uso e quello riletto all'accensione potevano differire di 0,1°.

## Cose che ho controllato e lasciato come sono (apposta)

- **Le finestre di tempo per riconoscere la 1ª tacca** (riga 234, "a metà strada verso la 2ª tacca, per non scambiarle mai"). Con un minimo molto irregolare (±8% da un giro all'altro) danno qualche sgancio. Ho valutato di riconoscere la 1ª tacca contando le onde dello statore, ma una 1ª tacca *persa* e un giro *più lento* del 6–10% danno la stessa sequenza (12 onde, poi una tacca): non si distinguono. La tua scelta è la più sicura. Con la v20 uno sgancio costa qualche giro all'anticipo di marcia, senza scintille perse. **Guarda il contatore `sganci`**: se al minimo sale di continuo, se ne può riparlare.
- **34 e 32,7.** Sembrano incoerenti ma non lo sono. 32,7 è la distanza vera tra le tacche e serve a trasformare il tempo in gradi. 34 + correzione è la posizione della 1ª tacca: con c3 fa 37° prima del PMS, quindi la 2ª tacca sta a ~4,3°, non esattamente al PMS. Va bene così **se c3 l'hai trovato con la pistola stroboscopica**. Non toccare uno dei due valori senza rifare la taratura.
- **La soglia di 600 µs** per riconoscere una tacca in avviamento e **l'anticipo di avviamento a 22°** li hai tarati tu sul motore vero: non li ho cambiati.
- **La logica di avviamento quando il motore rallenta molto.** Sotto i 900 giri il ritardo si calcola dal giro prima. Se il motore sta rallentando forte, cioè si sta spegnendo da solo, la scintilla arriva prima del valore impostato. Nel simulatore, con il motore che si spegne da 1800 a 0 giri in mezzo secondo, si vede 26,7° a 630 giri e un'ultima scintilla a circa 35° mentre si ferma. Succede uguale nella v19 e nella v20. Non l'ho toccata perché l'avviamento è la parte più delicata e va provata sul motore. Se noti un contraccolpo proprio quando il motore si spegne da solo, la causa è questa e si può correggere.
- **L'ordine `pinMode` poi `digitalWrite(LOW)`** nel `setup` è giusto: nel core 3.x `digitalWrite` prima di `pinMode` non scrive niente.
- **Il ritorno a zero di `micros()` ogni 71,6 minuti** è gestito bene, grazie alle sottrazioni senza segno: l'ho provato nel simulatore facendolo capitare durante un'accelerazione.

## Da verificare sul motore (il codice non può saperlo)

1. **Pistola stroboscopica a due regimi.** Controlla al minimo e anche a 5000–6000 giri, sul cavalletto e in sicurezza. Se lo stadio che comanda la bobina (CDI o transistor) ha un ritardo proprio, è un **tempo fisso**, e agli alti giri vale più gradi: una correzione trovata al minimo può non bastare sopra.
2. **Il limitatore a 7500.** Con marmitta, carburatore e variatore cambiati, il motore può voler girare più in alto. Se in pieno, a fondo scala, il motore "strappa" o borbotta, è il limitatore che taglia. Per esserne sicuro, registra la riga di stato durante una prova, per esempio con un telefono e un'app di terminale seriale via USB-OTG. **Se `tagli` sale in pieno carico, il limitatore ti sta togliendo potenza.** Attenzione: su alcune schede aprire il monitor seriale riavvia l'ESP32 e azzera i contatori, quindi collegarsi dopo la prova può non bastare.
3. **Curva.** Su un 2 tempi raffreddato ad aria, troppo anticipo agli alti giri vuol dire detonazione e rischio di bucare il pistone. Se vuoi provare a togliere anticipo in alto (molte accensioni per 2 tempi lo fanno), procedi un punto alla volta con stroboscopica e lettura della candela. Non ti do numeri: dipendono dal tuo motore.
4. **Avviamento.** 22° in avviamento è parecchio. Se senti **contraccolpi alla pedivella**, prova `a15`, oppure `a0` (scintilla sulla 2ª tacca, circa 4° prima del PMS).
5. **Hardware.**
   - Se non c'è già, metti una **resistenza di pull-down** (es. 10 kΩ verso GND) sull'uscita GPIO 26: durante il reset e l'avvio dell'ESP32 quel pin non è pilotato (flottante) e lo stadio d'uscita potrebbe ricevere impulsi spuri.
   - L'alimentazione dell'ESP32 deve essere ben filtrata: un calo di tensione lo riavvia, e per qualche decimo di secondo l'accensione si ferma.
   - L'ingresso va protetto dai picchi.

## Come passare alla v20

1. Carica `sfasatore_esp32_v20.ino` come sempre (core ESP32 **3.x**). I parametri salvati con la v19 restano, perché `VERSIONE_PARAMETRI` è rimasta 19 apposta.
2. All'accensione il monitor deve mostrare `Sfasatore v20` e i tuoi parametri. Al minimo, nella riga di stato, `anticipo: 18.0` e `tardive: 0`.
3. Controlla con la stroboscopica che il segno sia dove era con la v19: a regime costante il calcolo è lo stesso.
4. Tieni a portata di mano la v19, nel caso.

## Tutti i risultati

Anticipo misurato nel simulatore, in gradi prima del PMS. Il motore simulato dà sistematicamente circa −0,2° (17,8 invece di 18) per come è modellata la compressione: vale per tutte e due le versioni. "Fuori" vuol dire a più di 1,5° dal valore atteso.

| Scenario | Fase | v19 | v20 |
|---|---|---|---|
| uso normale | pedivella 350 giri (a22) | 3,5–21,5 | uguale |
| | si avvia 350→1800 | 9,3–20,6 | 9,3–16,2 |
| | minimo, 1800→7200, tenuta, rilascio | 17,3–18,8, 0 mancanti | 17,5–18,0, 0 mancanti |
| pedivella 200 giri / motorino 550 giri | trascinamento | uguale | uguale |
| riavvio con l'ESP32 acceso | minimo dopo il riavvio | 11 o 24 giri a ~22° | 0 fuori |
| comando senza a capo | 6000 giri | 102 mancanti | 0 |
| diagnosi `d` | 6000 giri | 12 mancanti | 0 |
| `d` + 2 comandi | 7000 giri | 14 mancanti, 69° prima e 107° dopo il PMS | 0 |
| scrivo `16`, poi `c2.5` | 7000 giri | 1 mancante, 0,8° e 21,8° | 0, subito 15,8° |
| anticipo 12° | 8500 giri | 150 mancanti | 0 |
| una tacca persa | 7000 giri | 2 mancanti, −10,9° e 21,8° | 0, 17,7–17,8° |
| limitatore 7500 | 8200 richiesti | taglia | taglia, e conta i `tagli` |
| curva d'esempio | 6000→8800 | non si può fare | segue la curva entro 0,2° |

Per rifare le prove: `simulazione/esegui.sh v19` e `simulazione/esegui.sh v20` (vedi `simulazione/LEGGIMI.md`).
