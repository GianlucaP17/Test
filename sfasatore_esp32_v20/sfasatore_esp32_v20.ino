// Sfasatore Phantom F12 - versione 20 (ESP32, core Arduino 3.x)
//
// Stessi collegamenti, stessi comandi e stessi parametri salvati della v19.
// Cosa cambia rispetto alla v19 (spiegazioni e prove in REVISIONE.md):
//  1. l'impulso d'uscita non blocca piu' l'ESP32 per 200 us: lo chiude un
//     secondo timer. Nella v19, se la scintilla cadeva dentro una tacca
//     (anticipo basso agli alti giri, oppure dopo uno sgancio) la tacca
//     veniva misurata male e si perdevano scintille.
//  2. la lettura del monitor seriale non blocca piu' il programma (con
//     "Nessun fine riga" la v19 restava 1 secondo senza scintille).
//  3. la seriale ha un buffer di trasmissione e la diagnosi (d) si stampa una
//     riga alla volta: le stampe non fermano piu' le scintille.
//  4. a motore fermo si azzera la memoria degli impulsi: il riavvio con la
//     chiave accesa funziona come il primo avviamento.
//  5. se perde il giro sopra i 900 giri usa l'anticipo di MARCIA (non quello
//     di avviamento) e rispetta il limitatore; la scintilla di quel giro non
//     va persa.
//  6. il tempo tra le tacche viene corretto con la variazione di velocita'
//     dell'ultimo giro: anticipo piu' preciso in accelerazione, in rilascio e
//     con il minimo irregolare. A regime costante non cambia nulla.
//  7. curva di anticipo facoltativa (CURVA_MENO). Di serie e' tutta a zero:
//     anticipo fisso, come la v19.
//  8. riga di stato: in piu' "tagli" (limitatore) e "tardive" (scintille
//     partite in ritardo perche' il calcolo e' arrivato troppo tardi).
//  9. i valori scritti dal monitor valgono subito, ma si salvano nella
//     memoria solo sotto i 2500 giri o a motore fermo: mentre la flash
//     scrive gli interrupt sono fermi e si perderebbe una scintilla.
//
// Dallo stesso filo arrivano:
//   - impulsi STRETTI: onde dello statore (ricarica), 6 coppie per giro -> scartati
//   - impulsi LARGHI : le due tacche del volano, a circa 34 gradi
// Uscita: un solo impulso per giro, ritardato dalla PRIMA tacca.
//
// Ingresso D32 + GND (pull-up interno), uscita GPIO 26.
// Monitor seriale 115200 (qualsiasi fine riga):
//   18     anticipo di MARCIA in gradi (0-34)
//   a22    anticipo di AVVIAMENTO (a0 = scocca sulla 2a tacca)
//   l7500  limitatore
//   c3     correzione (positiva = scintilla piu' tardi)
//   d      diagnosi degli ultimi impulsi
//   s      sospende/riattiva i comandi
//   r      riporta i parametri predefiniti (poi riavvia l'ESP32)

#include <Preferences.h>

// taratura: scrivi c seguito dai gradi (es. c3 oppure c-2) nel monitor.
// Valore positivo = scintilla piu' tardi. Resta salvato anche da spento.
Preferences memoria;

// ---- PARAMETRI PREDEFINITI (modificabili anche qui) ----
// Al primo avvio con una VERSIONE_PARAMETRI diversa vengono scritti nella
// memoria. Resta 19 APPOSTA: cosi' la v20 tiene i valori che hai salvato con
// la v19 (a22, 18, l7500, c3 o quelli cambiati dopo). Scrivendo r tornano questi.
const int VERSIONE_PARAMETRI = 19;
const int DEF_AVVIO   = 22;     // gradi di anticipo in avviamento
const int DEF_MARCIA  = 180;    // decimi di grado: 180 = 18,0 (minimo e medi)
const int DEF_LIMITE  = 7500;   // giri massimi
const int DEF_CORREZ  = 30;     // decimi di grado: 30 = c3 (taratura trovata)

void parametriPredefiniti() {
  memoria.putInt("avv", DEF_AVVIO);
  memoria.putInt("ant", DEF_MARCIA);
  memoria.putInt("lim", DEF_LIMITE);
  memoria.putInt("corr", DEF_CORREZ);
  memoria.putInt("ver", VERSIONE_PARAMETRI);
}
int32_t correzioneDecimi = 0;

const int PIN_IN  = 32;
const int PIN_OUT = 26;

// Geometria delle tacche (come nella v19, i valori NON vanno cambiati senza
// rifare la taratura con la pistola stroboscopica):
//  - il ritardo dalla 1a tacca e' (ANGOLO_TACCHE - anticipo + correzione);
//    quindi ANGOLO_TACCHE + correzione = dove sta davvero la 1a tacca prima
//    del PMS (con c3: 37 gradi);
//  - GRADI_TACCHE e' la distanza vera tra le due tacche (misurata senza
//    compressione): serve a trasformare il tempo tra le tacche in gradi.
const float    ANGOLO_TACCHE = 34.0;
const int32_t  ANGOLO_TACCHE_DECIMI = 340;
const uint32_t GRADI_TACCHE_DECIMI = 327;   // 32,7 gradi
uint32_t giriMax = 4000;                 // limitatore, si cambia con l5000 ecc.
const uint32_t IMPULSO_US    = 200;
const uint32_t FERMO_US      = 1000000;
const int32_t  ATTESA_MIN_US = 5;

const uint32_t TREMOLIO_US = 20;   // ritorni piu' brevi di cosi' non contano
const uint32_t MINIMO_US   = 15;   // impulsi piu' brevi = disturbi

// ---- CURVA DI ANTICIPO (facoltativa) ----
// Quanti DECIMI di grado togliere all'anticipo di marcia, in base ai giri.
// Tra due punti si interpola; sotto il primo vale il primo valore, sopra
// l'ultimo vale l'ultimo. Tutti zero = anticipo fisso, come la v19.
// Esempio di forma (NON e' una taratura per il tuo motore): con
// { 0, 0, 10, 30 } a 8000 giri l'anticipo scende di 1 grado e a 9000 di 3.
// Se la usi: un punto alla volta, pistola stroboscopica e candela.
const int N_CURVA = 4;
const uint32_t CURVA_GIRI[N_CURVA] = { 6000, 7000, 8000, 9000 };
const int32_t  CURVA_MENO[N_CURVA] = {    0,    0,    0,    0 };

// l'interrupt annota l'istante di ogni cambio del segnale
const int Q = 64;                  // deve restare potenza di 2
volatile uint32_t qTempo[Q];
volatile bool     qAlto[Q];
volatile uint32_t qScritti = 0;
uint32_t qLetti = 0;

int32_t anticipoMarcia = 170;            // decimi di grado (comando "18")
volatile uint32_t nComandi = 0;          // impulsi mandati alla bobina

bool sospeso = false;        // true = nessun comando alla bobina

bool     dentro = false;     // sono dentro un impulso
bool     finito = false;     // e' tornato alto, aspetto che resti tale
bool     largo = false;      // l'impulso in corso e' una tacca
uint32_t tInizio = 0;
uint32_t tFine = 0;
uint32_t durata = 0;

const int M = 40;            // ultimi impulsi (in un giro sono circa 14)
uint32_t durate[M];          // quanto sono durati
uint32_t nVisti = 0;
uint32_t piuLargo = 0;       // il piu' largo tra gli ultimi 40

uint32_t tTacca = 0;         // ultima tacca vista
uint32_t intTaccaPrec = 0;
uint32_t tPrima = 0;         // ultima "prima tacca"
uint32_t periodoGiro = 0;
float    angoloMisurato = 0;

// memoria per la diagnosi
const int N = 48;
uint32_t mDopo[N], mDurata[N];
char     mTipo[N];           // ' ' stretto, 'L' tacca, 'P' prima tacca
uint32_t nLetti = 0, tPrecedente = 0;
int      indice = 0;

// copia della diagnosi, stampata una riga per volta (vedi stampaDiagnosi)
uint32_t dDopo[N], dDurata[N];
char     dTipo[N];
int      dTotale = 0;
int      dRiga = -1;         // -1 = niente da stampare, 0 = intestazione
uint32_t dPiuLargo = 0;
// byte liberi richiesti in seriale prima di stampare: senza buffer la FIFO
// ne ha solo 128, col buffer da 1024 si lascia posto alle risposte ai comandi
int      sogliaDiagnosi = 64;
int      sogliaStato = 128;

// contatori per la riga di stato
uint32_t sganci = 0;         // volte che ha perso il giro
uint32_t scartati = 0;       // impulsi larghi arrivati fuori finestra
uint32_t tagli = 0;          // giri tagliati dal limitatore
uint32_t tardive = 0;        // scintille di marcia partite in ritardo

// ---- SALVATAGGIO DIFFERITO ----
// Scrivere nella flash ferma gli interrupt per qualche millisecondo (e
// molto di piu' quando la memoria si riorganizza). A motore acceso vuol dire
// una scintilla persa o in ritardo: i valori nuovi valgono subito, ma si
// salvano solo a motore fermo o sotto GIRI_SALVA.
const uint32_t GIRI_SALVA = 2500;
bool salvaAvv = false, salvaAnt = false, salvaLim = false, salvaCorr = false;

hw_timer_t *timerUscita = NULL;   // fa partire l'impulso (la scintilla)
hw_timer_t *timerFine = NULL;     // lo chiude dopo IMPULSO_US

// L'impulso dura IMPULSO_US ma l'interrupt non aspetta: alza l'uscita e
// programma il secondo timer, che la riabbassa. Cosi' gli impulsi in
// ingresso che arrivano intanto vengono misurati giusti.
void IRAM_ATTR fineImpulso() {
  digitalWrite(PIN_OUT, LOW);
}

void IRAM_ATTR scatta() {
  digitalWrite(PIN_OUT, HIGH);
  timerWrite(timerFine, 0);
  timerAlarm(timerFine, IMPULSO_US, false, 0);
  nComandi = nComandi + 1;
}

// ---- AGGANCIO ----
// Una volta riconosciuto il giro, l'ESP32 sa QUANDO devono arrivare le tacche
// e ignora tutto quello che cade fuori da quelle due finestre.
bool agganciato = false;

// ---- AVVIAMENTO (pedivella o motorino) ----
// Sotto i 900 giri non aspetta di agganciarsi: scocca subito sulla 2a tacca
// (PMS). Riconosce la 2a tacca perche' tra 1a e 2a non ci sono (quasi) onde
// dello statore, mentre nel resto del giro ce ne sono tante.
const uint32_t LARGO_AVVIO_US = 600;    // ai bassi giri la tacca dura di piu'
const uint32_t GIRI_REGIME    = 900;    // sopra usa l'anticipo impostato
uint32_t giriBuoni = 0;                 // giri completi consecutivi
uint32_t strettiDopo = 0;               // onde viste dopo l'ultima tacca
uint32_t strettiPrima = 0;              // onde viste prima di quella
bool avvioFatto = false;                // impulso in corso gia' esaminato
uint32_t nAvvio = 0;                    // scintille date in avviamento

bool inRegime() {
  return agganciato && giriBuoni >= 3 && periodoGiro > 0 &&
         periodoGiro <= 60000000UL / GIRI_REGIME;
}

int32_t  anticipoAvvio = 15;    // gradi, si cambia con a0 ... a30
uint32_t tPrimaAvvio = 0;       // quando e' passata la 1a tacca (0 = non nota)
uint32_t intAvvio = 0;          // tempo 1a -> 2a tacca, ultimo passaggio
uint32_t periodoAvvio = 0;      // tempo 1a -> 1a tacca, ultimo giro (0 = non noto)
bool     programmata = false;   // scintilla in programma in questo giro
bool     tagliataAvvio = false; // giro tagliato dal limitatore (niente scintilla sulla 2a)
uint32_t comandiPrima = 0;

// decimi di grado da togliere all'anticipo di marcia a questi giri
int32_t riduzioneCurva(uint32_t giri) {
  if (giri <= CURVA_GIRI[0]) return CURVA_MENO[0];
  for (int i = 1; i < N_CURVA; i++) {
    if (giri <= CURVA_GIRI[i]) {
      int32_t daGiri = (int32_t)CURVA_GIRI[i - 1], aGiri = (int32_t)CURVA_GIRI[i];
      int32_t da = CURVA_MENO[i - 1], a = CURVA_MENO[i];
      return da + (a - da) * ((int32_t)giri - daGiri) / (aGiri - daGiri);
    }
  }
  return CURVA_MENO[N_CURVA - 1];
}

// anticipo di marcia a questi giri, in decimi di grado
int32_t anticipoMarciaA(uint32_t giri) {
  int32_t a = anticipoMarcia - riduzioneCurva(giri);
  return a < 0 ? 0 : a;
}

// ritardo dalla 1a tacca, in decimi di grado, per l'anticipo voluto
uint32_t ritardoDalla1a(int32_t anticipoDecimi) {
  int32_t r = ANGOLO_TACCHE_DECIMI - anticipoDecimi + correzioneDecimi;
  return r < 0 ? 0 : (uint32_t)r;
}

void scocca(int32_t fraUs) {
  if (fraUs < ATTESA_MIN_US) fraUs = ATTESA_MIN_US;
  timerWrite(timerUscita, 0);
  timerAlarm(timerUscita, fraUs, false, 0);
}

void provaAvvio() {
  avvioFatto = true;
  bool secondaTacca = (strettiDopo <= 2 && strettiPrima >= 6);
  bool primaTacca = (strettiDopo >= 6);
  strettiPrima = strettiDopo;
  strettiDopo = 0;

  // i tempi si aggiornano sempre, anche in marcia: se il giro si perde
  // la logica di avviamento ha gia' misure fresche
  if (primaTacca) {
    uint32_t p = tInizio - tPrimaAvvio;
    periodoAvvio = (tPrimaAvvio != 0 && p < FERMO_US) ? p : 0;
    tPrimaAvvio = tInizio;
  } else if (secondaTacca) {
    uint32_t d = tInizio - tPrimaAvvio;
    intAvvio = (tPrimaAvvio != 0 && d < 80000) ? d : 0;
  }

  if (sospeso || inRegime()) { programmata = false; tagliataAvvio = false; return; }

  if (primaTacca) {
    programmata = false;
    tagliataAvvio = false;
    if (periodoAvvio > 0 && periodoAvvio < 60000000UL / giriMax) {
      tagliataAvvio = true;        // limitatore anche qui
      tagli++;
      return;
    }
    int32_t anticipo;
    if (periodoAvvio > 0 && periodoAvvio <= 60000000UL / GIRI_REGIME) {
      // il motore gira gia' (ha perso il giro in marcia): anticipo di marcia
      anticipo = anticipoMarciaA(60000000UL / periodoAvvio);
    } else {
      if (anticipoAvvio == 0) return;          // scocca sulla 2a tacca
      anticipo = anticipoAvvio * 10;
    }
    // anticipa: conta dalla 1a tacca usando il tempo misurato al giro prima
    if (intAvvio == 0) return;                 // non ancora misurato: 2a tacca
    int32_t attesa = (int32_t)(intAvvio * ritardoDalla1a(anticipo) / GRADI_TACCHE_DECIMI)
                     - (int32_t)(micros() - tInizio);
    programmata = true;
    comandiPrima = nComandi;
    nAvvio++;
    scocca(attesa);
  } else if (secondaTacca) {
    if (tagliataAvvio) {
      tagliataAvvio = false;                   // giro tagliato: niente scintilla
    } else if (programmata) {
      // il motore ha accelerato e la scintilla non e' ancora partita: subito
      if (nComandi == comandiPrima) scocca(ATTESA_MIN_US);
    } else {
      nAvvio++;                    // primo passaggio: scocca al PMS
      scocca(ATTESA_MIN_US);
    }
    programmata = false;
  }
}
uint32_t intervalloTacche = 0;   // tempo tra le due tacche, ultimo giro
uint32_t lungoPrec = 0;          // 2a tacca -> 1a tacca, giro prima (0 = non noto)
bool secondaVista = false;   // nel giro in corso ho visto anche la 2a tacca

void comanda(uint32_t tInizioTacca) {
  // Il tempo si ricava dall'intervallo tra le tacche, non dal giro intero:
  // con la compressione il motore vicino al PMS rallenta molto.
  // L'intervallo e' quello del giro prima: lo correggo con quanto e' cambiata
  // la velocita' nel tratto lungo appena finito (2a tacca -> 1a tacca).
  uint32_t lungo = periodoGiro > intervalloTacche ? periodoGiro - intervalloTacche : 0;
  uint32_t stima = intervalloTacche;
  if (lungoPrec > 0 && lungo > 0) {
    uint32_t s = (uint32_t)((uint64_t)intervalloTacche * lungo / lungoPrec);
    uint32_t minimo = intervalloTacche * 3 / 4, massimo = intervalloTacche * 4 / 3;
    stima = s < minimo ? minimo : (s > massimo ? massimo : s);
  }
  lungoPrec = lungo;

  if (periodoGiro < 60000000UL / giriMax) { tagli++; return; }   // limitatore
  giriBuoni++;
  if (sospeso || !inRegime()) return;
  uint32_t giri = 60000000UL / periodoGiro;
  int32_t attesa = (int32_t)(stima * ritardoDalla1a(anticipoMarciaA(giri)) / GRADI_TACCHE_DECIMI)
                   - (int32_t)(micros() - tInizioTacca);
  if (attesa < ATTESA_MIN_US) tardive++;
  scocca(attesa);
}

// cerca due tacche vicine seguite da una pausa lunga, per due giri
void cercaGiro(uint32_t t) {
  uint32_t dt = t - tTacca;
  tTacca = t;
  if (dt > FERMO_US) { intTaccaPrec = 0; tPrima = 0; return; }

  uint32_t corto = intTaccaPrec;
  intTaccaPrec = dt;
  if (corto == 0 || dt < 3 * corto) return;   // non e' la prima tacca
  mTipo[indice] = 'P';

  uint32_t p = t - tPrima;
  bool avevoPrima = (tPrima != 0);
  tPrima = t;
  angoloMisurato = 360.0f * corto / (corto + dt);
  if (!avevoPrima || nVisti < M) return;
  if (angoloMisurato < 22 || angoloMisurato > 75) return;
  // il giro deve tornare con la somma dei due intervalli
  if (p > (corto + dt) / 10 * 11 || p < (corto + dt) / 10 * 9) return;

  periodoGiro = p;
  giriBuoni = 0;
  intervalloTacche = corto;
  lungoPrec = 0;               // la correzione riparte da questo giro
  agganciato = true;
  secondaVista = false;
  comanda(t);
}

// chiamata appena un impulso risulta largo, cioe' e' una tacca
void tacca(uint32_t t) {
  mTipo[indice] = 'L';
  if (!agganciato) { cercaGiro(t); return; }

  uint32_t passato = t - tPrima;
  uint32_t grado = periodoGiro / 360;

  // finestra della seconda tacca: larga, per via della compressione
  if (!secondaVista && passato > grado * 22 && passato < grado * 75) {
    secondaVista = true;
    intervalloTacche = passato;
    angoloMisurato = 360.0f * passato / periodoGiro;
    tTacca = t;
    return;
  }
  // finestra della prima tacca: un giro dopo. Il limite alto sta a meta'
  // strada verso dove cadrebbe la 2a tacca, per non scambiarle mai
  uint32_t limite = periodoGiro + intervalloTacche * 6 / 10;
  if (passato > periodoGiro / 10 * 7 && passato < limite) {
    mTipo[indice] = 'P';
    bool giroBuono = secondaVista;
    secondaVista = false;
    periodoGiro = passato;
    tPrima = tTacca = t;
    if (giroBuono) comanda(t);   // comanda solo se il giro prima era completo
    else { agganciato = false; sganci++; giriBuoni = 0; intTaccaPrec = 0; }
    return;
  }
  // troppo tardi: ha perso il giro, ricomincia a cercare
  if (passato >= limite) {
    agganciato = false;
    sganci++; giriBuoni = 0;
    intTaccaPrec = 0;
    tPrima = 0;
    cercaGiro(t);
    return;
  }
  scartati++;                    // disturbo fuori finestra
}

void IRAM_ATTR cambioSegnale() {
  uint32_t i = qScritti % Q;
  qTempo[i] = micros();
  qAlto[i] = digitalRead(PIN_IN);
  qScritti = qScritti + 1;
}

// larga in assoluto (bassi giri) oppure rispetto agli ultimi impulsi (giri alti)
bool eUnaTacca(uint32_t d) {
  return d >= LARGO_AVVIO_US || (nVisti >= 14 && d > piuLargo / 2);
}

void chiudiImpulso() {
  dentro = finito = false;
  durata = tFine - tInizio;
  if (durata < MINIMO_US) return;
  mDurata[indice] = durata;
  // prima la logica di marcia (puo' accorgersi che il giro e' perso),
  // poi quella di avviamento, che cosi' puo' dare la scintilla di questo giro
  // largo = dura piu' di meta' del piu' largo visto di recente
  if (!largo && piuLargo > 0 && durata > piuLargo / 2) tacca(tInizio);
  if (eUnaTacca(durata)) { if (!avvioFatto) provaAvvio(); }
  else strettiDopo++;
  durate[nVisti % M] = durata;
  nVisti++;
  piuLargo = 0;
  for (int i = 0; i < M; i++)
    if (durate[i] > piuLargo) piuLargo = durate[i];
}

// motore fermo da piu' di FERMO_US: si riparte da zero, come all'accensione
void azzeraTutto() {
  strettiDopo = strettiPrima = giriBuoni = 0;
  intAvvio = 0;
  tPrimaAvvio = 0;
  periodoAvvio = 0;
  programmata = false;
  tagliataAvvio = false;
  agganciato = false;
  secondaVista = false;
  intTaccaPrec = 0;
  tPrima = 0;
  lungoPrec = 0;
  // la memoria delle durate e' di quando il motore girava (o del lungo
  // impulso da fermo): va dimenticata, altrimenti per i primi giri le tacche
  // vengono confrontate con larghezze sbagliate
  for (int i = 0; i < M; i++) durate[i] = 0;
  nVisti = 0;
  piuLargo = 0;
}

void leggiSegnale() {
  while (qLetti != qScritti) {
    if (qScritti - qLetti > Q) qLetti = qScritti - Q;   // coda piena
    uint32_t t = qTempo[qLetti % Q];
    bool alto = qAlto[qLetti % Q];
    qLetti++;

    if (alto) {
      if (dentro) { finito = true; tFine = t; }
    } else if (dentro && finito && t - tFine < TREMOLIO_US) {
      finito = false;                    // era solo un tremolio
    } else if (!dentro || finito) {
      if (dentro) chiudiImpulso();
      dentro = true;                     // inizia un impulso
      largo = false;
      if (t - tInizio > FERMO_US) azzeraTutto();   // era fermo: nuova pedalata
      tInizio = t;
      avvioFatto = false;
      indice = nLetti % N;
      mDopo[indice] = t - tPrecedente;
      mDurata[indice] = 0;
      mTipo[indice] = ' ';
      tPrecedente = t;
      nLetti++;
    }
  }

  if (!dentro) return;
  uint32_t lungoOra = micros() - tInizio;
  if (finito) {
    if (micros() - tFine >= TREMOLIO_US) chiudiImpulso();
    return;
  }
  // stesso ordine di chiudiImpulso: prima marcia, poi avviamento
  if (!largo && piuLargo > 0 && lungoOra > piuLargo / 2) {
    largo = true;                        // gia' largo: non aspetta la fine
    tacca(tInizio);
  }
  if (!avvioFatto && eUnaTacca(lungoOra)) provaAvvio();
}

// copia gli ultimi impulsi: verranno stampati un po' alla volta
void diagnosi() {
  uint32_t quanti = nLetti < N ? nLetti : N;
  dTotale = 0;
  for (uint32_t i = nLetti - quanti; i < nLetti; i++) {
    int k = i % N;
    dDopo[dTotale] = mDopo[k];
    dDurata[dTotale] = mDurata[k];
    dTipo[dTotale] = mTipo[k];
    dTotale++;
  }
  dPiuLargo = piuLargo;
  dRiga = 0;
  nLetti = 0;
}

// una riga alla volta, solo se la seriale ha posto: il loop non si ferma mai.
// Lascia sempre sogliaDiagnosi byte liberi per le risposte ai comandi.
void stampaDiagnosi() {
  if (dRiga < 0 || Serial.availableForWrite() < sogliaDiagnosi) return;
  if (dRiga == 0) {
    Serial.printf("--- impulso piu' largo %.2f ms ---\n", dPiuLargo / 1000.0f);
  } else if (dRiga <= dTotale) {
    int k = dRiga - 1;
    Serial.printf("dopo %.2f ms  dura %.2f ms %s\n",
                  dDopo[k] / 1000.0f, dDurata[k] / 1000.0f,
                  dTipo[k] == 'P' ? " <- PRIMA TACCA" :
                  dTipo[k] == 'L' ? " <- tacca" : "");
  } else {
    dRiga = -1;
    return;
  }
  dRiga++;
}

bool motoreFermo() {
  return micros() - tInizio > FERMO_US;
}

// salva UN valore per volta (cosi' gli interrupt restano fermi il meno possibile)
void salvaSePossibile() {
  if (!(salvaAvv || salvaAnt || salvaLim || salvaCorr)) return;
  bool piano = inRegime() && 60000000UL / periodoGiro < GIRI_SALVA;
  if (!motoreFermo() && !piano) return;
  if (salvaAnt)       { memoria.putInt("ant", anticipoMarcia);    salvaAnt = false; }
  else if (salvaAvv)  { memoria.putInt("avv", anticipoAvvio);     salvaAvv = false; }
  else if (salvaLim)  { memoria.putInt("lim", (int)giriMax);      salvaLim = false; }
  else if (salvaCorr) { memoria.putInt("corr", correzioneDecimi); salvaCorr = false; }
  if (!(salvaAvv || salvaAnt || salvaLim || salvaCorr))
    Serial.println(">>> salvato in memoria");
}

// dopo un comando: salva subito se si puo', altrimenti lo dice
void daSalvare() {
  salvaSePossibile();
  if (salvaAvv || salvaAnt || salvaLim || salvaCorr)
    Serial.println(">>> in uso da subito, lo salvo sotto i 2500 giri o a motore fermo");
}

void eseguiComando(String s) {
  s.trim();
  s.replace(',', '.');
  if (s == "d") diagnosi();
  if (s.length() > 1 && s[0] == 'l') {
    int l = (int)s.substring(1).toFloat();
    if (l >= 2000 && l <= 9000) {
      giriMax = l;
      Serial.printf(">>> OK, limitatore: %d giri\n", l);
      salvaLim = true;
      daSalvare();
    } else {
      Serial.println(">>> limitatore: scrivi da l2000 a l9000");
    }
  }
  if (s.length() > 1 && s[0] == 'a') {
    int a = (int)s.substring(1).toFloat();
    if (a >= 0 && a <= 30) {
      anticipoAvvio = a;
      Serial.printf(">>> OK, anticipo di AVVIAMENTO: %d gradi\n", a);
      salvaAvv = true;
      daSalvare();
    } else {
      Serial.println(">>> avviamento: scrivi da a0 a a30");
    }
  }
  if (s.length() > 1 && s[0] == 'c') {
    float c = s.substring(1).toFloat();
    if (c >= -10 && c <= 10) {
      correzioneDecimi = (int32_t)(c * 10);
      Serial.printf(">>> OK, correzione: %.1f gradi\n", c);
      salvaCorr = true;
      daSalvare();
    } else {
      Serial.println(">>> correzione: scrivi da c-10 a c10");
    }
  }
  if (s == "r") {                     // da usare a motore fermo
    salvaAvv = salvaAnt = salvaLim = salvaCorr = false;
    parametriPredefiniti();
    Serial.println(">>> parametri predefiniti ripristinati: riavvia l'ESP32");
  }
  if (s == "s") {
    sospeso = !sospeso;
    Serial.println(sospeso ? ">>> comandi SOSPESI" : ">>> comandi RIATTIVATI");
  }
  if (s.length() > 0 && isDigit(s[0])) {
    float g = s.toFloat();
    if (g >= 0 && g <= ANGOLO_TACCHE) {
      anticipoMarcia = (int32_t)(g * 10 + 0.5f);
      Serial.printf(">>> OK, anticipo di MARCIA: %.1f gradi\n", anticipoMarcia / 10.0f);
      salvaAnt = true;
      daSalvare();
    } else {
      Serial.println(">>> valore non valido: scrivi un numero da 0 a 34");
    }
  }
}

// legge i caratteri che ci sono, senza mai aspettare; il comando parte
// al fine riga (\n oppure \r)
void leggiMonitor() {
  static char riga[32];
  static uint8_t lung = 0;
  while (Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' || c == '\r') {
      if (lung > 0) {
        riga[lung] = 0;
        lung = 0;
        eseguiComando(String(riga));
      }
    } else if (lung < sizeof(riga) - 1) {
      riga[lung++] = (char)c;
    }
  }
}

void setup() {
  // buffer di trasmissione: le stampe vengono copiate li' e il loop non
  // aspetta mai la seriale (senza, ogni riga che non entra nella FIFO da
  // 128 byte ferma il programma finche' non e' stata spedita)
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);
  if (Serial.availableForWrite() > 512) {   // buffer attivo
    sogliaDiagnosi = 256;
    sogliaStato = 160;
  }
  pinMode(PIN_OUT, OUTPUT);
  digitalWrite(PIN_OUT, LOW);

  timerFine = timerBegin(1000000);           // prima quello che chiude l'impulso
  timerAttachInterrupt(timerFine, &fineImpulso);
  timerUscita = timerBegin(1000000);
  timerAttachInterrupt(timerUscita, &scatta);

  pinMode(PIN_IN, INPUT_PULLUP);
  delay(10);
  attachInterrupt(digitalPinToInterrupt(PIN_IN), cambioSegnale, CHANGE);
  memoria.begin("sfasatore", false);
  if (memoria.getInt("ver", 0) != VERSIONE_PARAMETRI) parametriPredefiniti();
  correzioneDecimi = memoria.getInt("corr", 0);
  anticipoAvvio = memoria.getInt("avv", 15);
  giriMax = memoria.getInt("lim", 4000);
  anticipoMarcia = memoria.getInt("ant", 180);           // decimi di grado
  Serial.printf("Sfasatore v20\n");
  Serial.printf("Anticipo di marcia: %.1f gradi\n", anticipoMarcia / 10.0f);
  Serial.printf("Limitatore: %u giri\n", (unsigned)giriMax);
  Serial.printf("Anticipo di avviamento: %d gradi\n", (int)anticipoAvvio);
  Serial.printf("Correzione attuale: %.1f gradi\n", correzioneDecimi / 10.0f);
  for (int i = 0; i < N_CURVA; i++)
    if (CURVA_MENO[i] != 0) {
      Serial.printf("Curva attiva: a %u giri anticipo %.1f\n",
                    (unsigned)CURVA_GIRI[i], anticipoMarciaA(CURVA_GIRI[i]) / 10.0f);
    }
  Serial.println("Scrivi l'anticipo in gradi (0-34) e premi invio");
  // se il loop restasse bloccato per 5 secondi l'ESP32 si riavvia da solo
  enableLoopWDT();
}

void loop() {
  leggiSegnale();
  leggiMonitor();
  stampaDiagnosi();
  salvaSePossibile();

  // riga di stato ogni mezzo secondo, solo se la seriale ha posto
  static uint32_t tStampa = 0;
  if (!dentro && dRiga < 0 && millis() - tStampa > 500 &&
      Serial.availableForWrite() >= sogliaStato) {
    tStampa = millis();
    char riga[160];
    int n = 0;
    if (inRegime() && micros() - tTacca < FERMO_US) {
      uint32_t giri = 60000000UL / periodoGiro;
      n = snprintf(riga, sizeof riga,
                   "giri: %u  anticipo: %.1f  comandi: %u  tacche: %.1f  sganci: %u  scartati: %u  tagli: %u  tardive: %u\n",
                   (unsigned)giri, anticipoMarciaA(giri) / 10.0f, (unsigned)nComandi,
                   angoloMisurato, (unsigned)sganci, (unsigned)scartati,
                   (unsigned)tagli, (unsigned)tardive);
    } else if (nVisti > 0 && micros() - tInizio < FERMO_US) {
      n = snprintf(riga, sizeof riga, "AVVIAMENTO (anticipo %d)  scintille: %u  comandi totali: %u\n",
                   (int)anticipoAvvio, (unsigned)nAvvio, (unsigned)nComandi);
    }
    if (n > 0) Serial.print(riga);
  }
}
