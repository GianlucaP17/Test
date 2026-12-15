// Sfasatore Phantom F12 - versione 19 (parametri predefiniti gia' impostati) (ESP32, core Arduino 3.x)
//
// Dallo stesso filo arrivano:
//   - impulsi STRETTI: onde dello statore (ricarica), 6 coppie per giro -> scartati
//   - impulsi LARGHI : le due tacche del volano, a circa 34 gradi
// Uscita: un solo impulso per giro, ritardato dalla PRIMA tacca.
//
// Ingresso D32 + GND (pull-up interno), uscita GPIO 26.
// Monitor seriale 115200: scrivi l'ANTICIPO in gradi (0-34), d, oppure s (sospende/riattiva i comandi)

#include <Preferences.h>

// taratura: scrivi c seguito dai gradi (es. c3 oppure c-2) nel monitor.
// Valore positivo = scintilla piu' tardi. Resta salvato anche da spento.
Preferences memoria;

// ---- PARAMETRI PREDEFINITI (modificabili anche qui) ----
// Al primo avvio con questa versione vengono scritti nella memoria.
// Poi si possono cambiare dal monitor (a22, 18, l7500, c3): restano salvati.
// Scrivendo r tornano questi valori.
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

const float    ANGOLO_TACCHE = 34.0;
uint32_t giriMax = 4000;                 // limitatore, si cambia con l5000 ecc.
const uint32_t IMPULSO_US    = 200;
const uint32_t FERMO_US      = 1000000;

const uint32_t TREMOLIO_US = 20;   // ritorni piu' brevi di cosi' non contano
const uint32_t MINIMO_US   = 15;   // impulsi piu' brevi = disturbi

// l'interrupt annota l'istante di ogni cambio del segnale
const int Q = 64;                  // deve restare potenza di 2
volatile uint32_t qTempo[Q];
volatile bool     qAlto[Q];
volatile uint32_t qScritti = 0;
uint32_t qLetti = 0;

uint32_t ritardoDecimi = 170;            // parte con 17 gradi di anticipo
volatile uint32_t nComandi = 0;          // impulsi mandati alla bobina

uint32_t tRif = 0;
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

hw_timer_t *timerUscita = NULL;

void IRAM_ATTR scatta() {
  digitalWrite(PIN_OUT, HIGH);
  delayMicroseconds(IMPULSO_US);
  digitalWrite(PIN_OUT, LOW);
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

int32_t  anticipoAvvio = 15;    // gradi, si cambia con a0 ... a20
uint32_t tPrimaAvvio = 0;       // quando e' passata la 1a tacca
uint32_t intAvvio = 0;          // tempo 1a -> 2a tacca, ultimo passaggio
bool     programmata = false;   // scintilla in programma in questo giro
uint32_t comandiPrima = 0;

void scocca(int32_t fraUs) {
  if (fraUs < 5) fraUs = 5;
  timerWrite(timerUscita, 0);
  timerAlarm(timerUscita, fraUs, false, 0);
}

void provaAvvio() {
  avvioFatto = true;
  bool secondaTacca = (strettiDopo <= 2 && strettiPrima >= 6);
  bool primaTacca = (strettiDopo >= 6);
  strettiPrima = strettiDopo;
  strettiDopo = 0;
  if (sospeso || inRegime()) { programmata = false; return; }

  if (primaTacca) {
    // anticipa: conta dalla 1a tacca usando il tempo misurato al giro prima
    tPrimaAvvio = tInizio;
    programmata = false;
    if (intAvvio == 0 || anticipoAvvio == 0) return;
    int32_t gradiDecimi = 340 - anticipoAvvio * 10 + correzioneDecimi;
    if (gradiDecimi < 0) gradiDecimi = 0;
    int32_t attesa = (int32_t)(intAvvio * gradiDecimi / 327)
                     - (int32_t)(micros() - tInizio);
    programmata = true;
    comandiPrima = nComandi;
    nAvvio++;
    scocca(attesa);
  } else if (secondaTacca) {
    uint32_t d = tInizio - tPrimaAvvio;
    intAvvio = (d < 80000) ? d : 0;
    if (programmata) {
      // il motore ha accelerato e la scintilla non e' ancora partita: subito
      if (nComandi == comandiPrima) scocca(5);
    } else {
      nAvvio++;                    // primo passaggio: scocca al PMS
      scocca(5);
    }
    programmata = false;
  }
}
uint32_t intervalloTacche = 0;   // tempo tra le due tacche, ultimo giro
// quanto "vale" in gradi quell'intervallo (misurato senza compressione)
const float GRADI_TACCHE = 32.7;
bool secondaVista = false;   // nel giro in corso ho visto anche la 2a tacca
uint32_t sganci = 0;         // volte che ha perso il giro
uint32_t scartati = 0;       // impulsi larghi arrivati fuori finestra

uint32_t ritardoTotale() {
  int32_t r = (int32_t)ritardoDecimi + correzioneDecimi;
  return r < 0 ? 0 : r;
}

void comanda(uint32_t tInizioTacca) {
  if (periodoGiro < 60000000UL / giriMax) return;   // limitatore
  giriBuoni++;
  if (sospeso || !inRegime()) return;
  // il tempo si ricava dall'intervallo tra le tacche, non dal giro intero:
  // con la compressione il motore vicino al PMS rallenta molto
  int32_t attesa = (int32_t)(intervalloTacche * ritardoTotale() / (uint32_t)(GRADI_TACCHE * 10))
                   - (int32_t)(micros() - tInizioTacca);
  if (attesa < 5) attesa = 5;
  tRif = tInizioTacca;
  timerWrite(timerUscita, 0);
  timerAlarm(timerUscita, attesa, false, 0);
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
  if (eUnaTacca(durata)) { if (!avvioFatto) provaAvvio(); }
  else strettiDopo++;
  mDurata[indice] = durata;
  // largo = dura piu' di meta' del piu' largo visto di recente
  if (!largo && piuLargo > 0 && durata > piuLargo / 2) tacca(tInizio);
  durate[nVisti % M] = durata;
  nVisti++;
  piuLargo = 0;
  for (int i = 0; i < M; i++)
    if (durate[i] > piuLargo) piuLargo = durate[i];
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
      if (t - tInizio > FERMO_US) {      // era fermo: nuova pedalata
        strettiDopo = strettiPrima = giriBuoni = 0;
        intAvvio = 0;
        programmata = false;
        agganciato = false;
        intTaccaPrec = 0;
        tPrima = 0;
      }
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
  if (!finito && !avvioFatto && eUnaTacca(micros() - tInizio)) provaAvvio();
  if (finito) {
    if (micros() - tFine >= TREMOLIO_US) chiudiImpulso();
  } else if (!largo && piuLargo > 0 && micros() - tInizio > piuLargo / 2) {
    largo = true;                        // gia' largo: non aspetta la fine
    tacca(tInizio);
  }
}

void diagnosi() {
  Serial.printf("--- impulso piu' largo %.2f ms ---\n", piuLargo / 1000.0f);
  uint32_t quanti = nLetti < N ? nLetti : N;
  for (uint32_t i = nLetti - quanti; i < nLetti; i++) {
    int k = i % N;
    Serial.printf("dopo %.2f ms  dura %.2f ms %s\n",
                  mDopo[k] / 1000.0f, mDurata[k] / 1000.0f,
                  mTipo[k] == 'P' ? " <- PRIMA TACCA" :
                  mTipo[k] == 'L' ? " <- tacca" : "");
  }
  nLetti = 0;
  qLetti = qScritti;
  dentro = finito = false;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_OUT, OUTPUT);
  digitalWrite(PIN_OUT, LOW);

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
  int antSalvato = memoria.getInt("ant", 180);           // decimi di grado
  ritardoDecimi = (uint32_t)((ANGOLO_TACCHE * 10) - antSalvato);
  Serial.printf("Anticipo di marcia: %.1f gradi\n", antSalvato / 10.0f);
  Serial.printf("Limitatore: %u giri\n", (unsigned)giriMax);
  Serial.printf("Anticipo di avviamento: %d gradi\n", (int)anticipoAvvio);
  Serial.printf("Correzione attuale: %.1f gradi\n", correzioneDecimi / 10.0f);
  Serial.println("Scrivi l'anticipo in gradi (0-34) e premi invio");
}

void loop() {
  leggiSegnale();

  if (Serial.available()) {
    String s = Serial.readStringUntil('\n');
    s.trim();
    s.replace(',', '.');
    if (s == "d") diagnosi();
    if (s.length() > 1 && s[0] == 'l') {
      int l = (int)s.substring(1).toFloat();
      if (l >= 2000 && l <= 9000) {
        giriMax = l;
        memoria.putInt("lim", l);
        Serial.printf(">>> OK, limitatore: %d giri (salvato)\n", l);
      } else {
        Serial.println(">>> limitatore: scrivi da l2000 a l9000");
      }
    }
    if (s.length() > 1 && s[0] == 'a') {
      int a = (int)s.substring(1).toFloat();
      if (a >= 0 && a <= 30) {
        anticipoAvvio = a;
        memoria.putInt("avv", a);
        Serial.printf(">>> OK, anticipo di AVVIAMENTO: %d gradi (salvato)\n", a);
      } else {
        Serial.println(">>> avviamento: scrivi da a0 a a30");
      }
    }
    if (s.length() > 1 && s[0] == 'c') {
      float c = s.substring(1).toFloat();
      if (c >= -10 && c <= 10) {
        correzioneDecimi = (int32_t)(c * 10);
        memoria.putInt("corr", correzioneDecimi);
        Serial.printf(">>> OK, correzione: %.1f gradi (salvata)\n", c);
      }
    }
    if (s == "r") {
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
        ritardoDecimi = (uint32_t)((ANGOLO_TACCHE - g) * 10 + 0.5f);
        memoria.putInt("ant", (int)(g * 10 + 0.5f));
        Serial.printf(">>> OK, anticipo di MARCIA: %.1f gradi (salvato)\n", g);
      } else {
        Serial.println(">>> valore non valido: scrivi un numero da 0 a 34");
      }
    }
  }

  static uint32_t tStampa = 0;
  if (!dentro && millis() - tStampa > 500) {
    tStampa = millis();
    if (inRegime() && micros() - tTacca < FERMO_US) {
      Serial.printf("giri: %u  anticipo: %.1f  comandi: %u  tacche: %.1f  sganci: %u  scartati: %u\n",
                    (unsigned)(60000000UL / periodoGiro),
                    ANGOLO_TACCHE - ritardoDecimi / 10.0f, (unsigned)nComandi,
                    angoloMisurato, (unsigned)sganci, (unsigned)scartati);
    } else if (nVisti > 0 && micros() - tInizio < FERMO_US) {
      Serial.printf("AVVIAMENTO (anticipo %d)  scintille: %u  comandi totali: %u\n",
                    (int)anticipoAvvio, (unsigned)nAvvio, (unsigned)nComandi);
    }
  }
}
