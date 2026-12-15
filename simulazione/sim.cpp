// Simulatore a tempo discreto per lo sfasatore (ESP32) del Phantom F12.
//
// - Modello motore: angolo di manovella integrato a passi di 0,25 us, con
//   rallentamento al PMS dovuto alla compressione (velocita' * (1 - a*cos)).
// - Segnale d'ingresso (attivo basso, come con il pull-up su D32):
//     2 tacche larghe (1a a THETA1 gradi prima del PMS, 2a DELTA gradi dopo)
//     12 onde strette dello statore (6 coppie), nessuna tra le due tacche.
// - Interrupt: GPIO (CHANGE) con latenza, timer hardware one-shot con latenza.
//   Gli interrupt non si annidano; durante una scrittura NVS sono sospesi.
// - Seriale: FIFO TX da 128 byte a 115200 baud; senza setTxBufferSize() non
//   c'e' buffer software e chi scrive aspetta (come HardwareSerial del core
//   3.x); ogni riga ferma gli interrupt per il tempo di copia nella FIFO.
//   Timeout di Stream = 1000 ms.
//
// Lo sketch viene incluso TALE E QUALE (#include SKETCH).
//
// Compilazione:  vedi simulazione/esegui.sh
#include "arduino_mock.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

HardwareSerialMock Serial;

namespace sim {

// ------------------------------------------------------------------ tempo
double T = 0;                  // us dall'inizio della simulazione
uint64_t T0 = 0;               // spostamento di micros() (per provare il giro a 2^32)
const double DT = 0.25;        // passo d'integrazione, us
double LOOP_US = 3.0;          // durata di un giro di loop() a vuoto
double GPIO_LAT_US = 3.0;      // latenza interrupt ingresso
double TIMER_LAT_US = 2.0;     // latenza interrupt timer
double nvsWriteUs = 1500;      // una scrittura NVS (flash): interrupt sospesi
std::map<std::string, int> nvs;

int isrDepth = 0, irqOff = 0, critical = 0;

// ------------------------------------------------------------------ motore
struct Punto { double t_s, rpm; };
std::vector<Punto> profilo;    // giri medi in funzione del tempo
double phi = 0;                // angolo di manovella cumulato (gradi), PMS = multipli di 360
double ampFissa = -1;          // ampiezza del rallentamento in compressione (se >= 0)
double jitterRel = 0;          // variazione casuale giro-giro (es. 0.05 = +-5%)
std::mt19937 rng(12345);
double fattoreGiro = 1.0;
long giroFattore = -1000;

double THETA1_BTDC = 37.0;     // inizio 1a tacca, gradi prima del PMS
double DELTA = 32.7;           // distanza tra le tacche
double W_TACCA = 6.0;          // larghezza impulso tacca, gradi
double W_STATORE = 1.5;        // larghezza onda statore, gradi ...
double W_STATORE_MAX_US = 250; // ... ma al massimo questi us
std::vector<double> statore = {5, 17, 65, 77, 125, 137, 185, 197, 245, 257, 305, 317};
std::set<long> giriSenzaTacca2;
struct Disturbo { double t_us, dur_us; };
std::vector<Disturbo> disturbi;

bool livello = true;           // livello attuale dell'ingresso (true = alto = riposo)

double rpmMedio(double t_us) {
  double t = t_us / 1e6;
  if (profilo.empty()) return 0;
  if (t <= profilo.front().t_s) return profilo.front().rpm;
  for (size_t i = 1; i < profilo.size(); i++) {
    if (t <= profilo[i].t_s) {
      const Punto &a = profilo[i - 1], &b = profilo[i];
      double f = (t - a.t_s) / (b.t_s - a.t_s);
      return a.rpm + f * (b.rpm - a.rpm);
    }
  }
  return profilo.back().rpm;
}

double ampiezza(double rpm) {
  if (ampFissa >= 0) return ampFissa;
  if (rpm <= 0) return 0;
  return std::min(0.4, 140.0 / rpm);
}

static bool inFinestra(double x, double inizio, double w) {
  double d = std::fmod(x - inizio + 720.0, 360.0);
  return d < w;
}

double rpmUltimo = 0;
bool calcolaLivello() {
  for (auto& d : disturbi)
    if (T >= d.t_us && T < d.t_us + d.dur_us) return false;
  double x = std::fmod(phi, 360.0);
  if (x < 0) x += 360;
  long giro = (long)std::floor(phi / 360.0);
  double n1 = 360.0 - THETA1_BTDC;
  if (inFinestra(x, n1, W_TACCA)) return false;
  for (long g = giro - 1; g <= giro; g++) {
    double inizio = 360.0 * g + n1 + DELTA;
    if (phi >= inizio && phi < inizio + W_TACCA && !giriSenzaTacca2.count(g)) return false;
  }
  double ws = W_STATORE;
  if (rpmUltimo > 0) ws = std::min(ws, W_STATORE_MAX_US * rpmUltimo * 6e-6);
  for (double s : statore)
    if (inFinestra(x, s, ws)) return false;
  return true;
}

// ------------------------------------------------------------------ registrazioni
struct Pms { double t; long k; double rpm; };
std::vector<Pms> pmsVisti;
struct Uscita { double t, phi; int v; };
std::vector<Uscita> uscite;
std::vector<std::pair<double, std::string>> logSeriale;

// ------------------------------------------------------------------ interrupt
void (*gpioFn)() = nullptr;
int gpioPin = -1;
bool gpioPendente = false;
double gpioDa = 0;

}  // namespace sim

struct hw_timer_t {
  bool armato = false;
  double baseT = 0;
  uint64_t baseCount = 0;
  uint64_t allarme = 0;
  double scattaA = 0;
  void (*fn)() = nullptr;
};

namespace sim {
std::vector<hw_timer_t*> timers;

void eseguiIsr(void (*fn)()) {
  isrDepth++;
  fn();
  isrDepth--;
}

void dispatch() {
  if (isrDepth > 0 || irqOff > 0 || critical > 0) return;
  for (;;) {
    // sceglie l'interrupt dovuto piu' vecchio
    double best = 1e300;
    int quale = -2;
    if (gpioPendente && T >= gpioDa + GPIO_LAT_US && gpioDa < best) { best = gpioDa; quale = -1; }
    for (size_t i = 0; i < timers.size(); i++) {
      hw_timer_t* h = timers[i];
      if (h->armato && T >= h->scattaA + TIMER_LAT_US && h->scattaA < best) { best = h->scattaA; quale = (int)i; }
    }
    if (quale == -2) return;
    if (quale == -1) {
      gpioPendente = false;            // ANYEDGE: stato azzerato all'ingresso
      if (gpioFn) eseguiIsr(gpioFn);
    } else {
      hw_timer_t* h = timers[quale];
      h->armato = false;               // allarme one-shot: disattivato dall'hardware
      if (h->fn) eseguiIsr(h->fn);
    }
  }
}

void passoMotore() {
  double rpm = rpmMedio(T);
  rpmUltimo = rpm;
  if (rpm > 0) {
    long g = (long)std::floor((phi - 60.0) / 360.0);    // cambia a 60 gradi dopo il PMS (scoppio)
    if (g != giroFattore) {
      giroFattore = g;
      std::uniform_real_distribution<double> u(-1, 1);
      fattoreGiro = 1.0 + jitterRel * u(rng);
    }
    double a = ampiezza(rpm);
    double w = rpm * 6e-6 * fattoreGiro * (1.0 - a * std::cos(phi * M_PI / 180.0));
    long prima = (long)std::floor(phi / 360.0);
    phi += w * DT;
    long dopo = (long)std::floor(phi / 360.0);
    T += DT;
    if (dopo != prima) pmsVisti.push_back({T, dopo, rpm});
  } else {
    T += DT;
  }
  bool nuovo = calcolaLivello();
  if (nuovo != livello) {
    livello = nuovo;
    if (!gpioPendente) { gpioPendente = true; gpioDa = T; }
  }
}

void avanza(double us) {
  double fine = T + us;
  while (T < fine) {
    passoMotore();
    dispatch();
  }
}

uint32_t microsNow() { return (uint32_t)(T0 + (uint64_t)T); }
uint32_t millisNow() { return (uint32_t)((T0 + (uint64_t)T) / 1000ULL); }
void busyMain(double us) { avanza(us); }
void busyInIsr(double us) { avanza(us); }   // isrDepth>0: niente annidamento
void busyNoIrq(double us) {
  irqOff++;
  avanza(us);
  irqOff--;
  dispatch();
}
bool inIsr() { return isrDepth > 0; }
void criticalEnter() { critical++; }
void criticalExit() { critical--; dispatch(); }

const int PIN_USCITA = 26;
void pinWrite(int pin, int v) {
  if (pin == PIN_USCITA) uscite.push_back({T, phi, v});
}
int pinRead(int pin) { return pin == gpioPin ? (livello ? 1 : 0) : 0; }
void attachGpio(int pin, void (*fn)()) { gpioPin = pin; gpioFn = fn; }

// ------------------------------------------------------------------ seriale
std::deque<std::pair<double, char>> ingresso;   // (istante di arrivo, carattere)
double fifo = 0, fifoT = 0;
const double US_PER_BYTE = 1e6 / 11520.0;       // 115200 baud, 10 bit per byte
bool ecoSeriale = false;

double capienzaTx = 128;                        // FIFO hardware; con setTxBufferSize: buffer software
void serialTxBuffer(size_t n) { if (n > 128) capienzaTx = (double)n; }
double US_PER_BYTE_FIFO = 0.08;                 // copia nella FIFO, a interrupt fermi
void serialOut(const char* s, size_t n) {
  logSeriale.push_back({T, std::string(s, n)});
  if (ecoSeriale) printf("[%9.3f s] %.*s", T / 1e6, (int)n, s);
  avanza(25);                                   // formattazione
  busyNoIrq((double)std::min<size_t>(n, 128) * US_PER_BYTE_FIFO);
  fifo = std::max(0.0, fifo - (T - fifoT) / US_PER_BYTE);
  fifoT = T;
  double libero = capienzaTx - fifo;
  if ((double)n > libero) {
    avanza(((double)n - libero) * US_PER_BYTE);  // aspetta che si liberi posto
    fifo = capienzaTx;
  } else {
    fifo += (double)n;
  }
  fifoT = T;
}
int serialFreeTx() {
  double livello = std::max(0.0, fifo - (T - fifoT) / US_PER_BYTE);
  return (int)(capienzaTx - std::ceil(livello));
}
int serialAvailable() {
  int n = 0;
  for (auto& c : ingresso) if (c.first <= T) n++;
  return n;
}
int serialReadChar() {
  if (ingresso.empty() || ingresso.front().first > T) return -1;
  int c = (unsigned char)ingresso.front().second;
  ingresso.pop_front();
  return c;
}
bool serialWaitChar(double timeoutUs) {
  double limite = T + timeoutUs;
  while (T < limite) {
    if (serialAvailable() > 0) return true;
    double prossimo = ingresso.empty() ? limite : std::min(limite, ingresso.front().first);
    avanza(std::max(DT, std::min(prossimo - T, 50.0)));
  }
  return serialAvailable() > 0;
}
void invia(double t_s, const std::string& testo) {
  double t = t_s * 1e6;
  for (char c : testo) { t += US_PER_BYTE; ingresso.push_back({t, c}); }
}

// ------------------------------------------------------------------ azioni programmate
std::vector<std::pair<double, std::function<void()>>> azioni;
void quando(double t_s, std::function<void()> f) { azioni.push_back({t_s * 1e6, f}); }

}  // namespace sim

// ---- timer (API core 3.x) ----
hw_timer_t* timerBegin(uint32_t) {
  hw_timer_t* h = new hw_timer_t();
  h->baseT = sim::T;
  sim::timers.push_back(h);
  return h;
}
void timerAttachInterrupt(hw_timer_t* h, void (*fn)()) { h->fn = fn; }
uint64_t timerRead(hw_timer_t* h) { return h->baseCount + (uint64_t)(sim::T - h->baseT); }
static void ricalcola(hw_timer_t* h) {
  uint64_t ora = timerRead(h);
  h->scattaA = (h->allarme > ora) ? sim::T + (double)(h->allarme - ora) : sim::T;
}
void timerWrite(hw_timer_t* h, uint64_t v) {
  h->baseT = sim::T;
  h->baseCount = v;
  if (h->armato) ricalcola(h);
}
void timerAlarm(hw_timer_t* h, uint64_t a, bool, uint64_t) {
  h->allarme = a;
  h->armato = true;
  ricalcola(h);
}
void timerStop(hw_timer_t*) {}
void timerStart(hw_timer_t*) {}

// =================================================================== SKETCH
#include SKETCH
// =================================================================== SKETCH

namespace sim {

// ------------------------------------------------------------------ analisi
struct Fase { double t0, t1; std::string nome; double atteso; };

struct Esito {
  int pms = 0, conScintilla = 0, mancanti = 0, doppie = 0;
  double minA = 1e9, maxA = -1e9, somma = 0;
  int n = 0;
  int fuoriTolleranza = 0;   // scarto dall'atteso > 1,5 gradi
};

void analizza(const std::vector<Fase>& fasi) {
  // scintille = fronti di salita dell'uscita
  std::map<long, std::vector<double>> perPms;   // k -> anticipi
  for (auto& u : uscite) {
    if (u.v != 1) continue;
    long k = (long)std::llround(u.phi / 360.0);
    double anticipo = 360.0 * k - u.phi;        // positivo = prima del PMS
    perPms[k].push_back(anticipo);
  }
  printf("  %-34s %5s %6s %6s %6s %7s %7s %7s %8s\n", "fase", "giri", "scint.", "manca", "doppie",
         "ant.min", "ant.med", "ant.max", "fuori1.5");
  for (auto& f : fasi) {
    Esito e;
    for (auto& p : pmsVisti) {
      if (p.t < f.t0 * 1e6 || p.t >= f.t1 * 1e6) continue;
      e.pms++;
      auto it = perPms.find(p.k);
      size_t q = (it == perPms.end()) ? 0 : it->second.size();
      if (q == 0) { e.mancanti++; continue; }
      e.conScintilla++;
      if (q > 1) e.doppie++;
      for (double a : it->second) {
        e.minA = std::min(e.minA, a);
        e.maxA = std::max(e.maxA, a);
        e.somma += a;
        e.n++;
        if (f.atteso > -900 && std::fabs(a - f.atteso) > 1.5) e.fuoriTolleranza++;
      }
    }
    if (e.n)
      printf("  %-34s %5d %6d %6d %6d %7.1f %7.1f %7.1f %8d\n", f.nome.c_str(), e.pms, e.conScintilla,
             e.mancanti, e.doppie, e.minA, e.somma / e.n, e.maxA, e.fuoriTolleranza);
    else
      printf("  %-34s %5d %6d %6d %6d %7s %7s %7s %8s\n", f.nome.c_str(), e.pms, 0, e.mancanti, 0, "-", "-",
             "-", "-");
  }
}

// durata massima dell'impulso d'uscita e quante volte il loop e' rimasto bloccato
void statisticheUscita() {
  double maxLargo = 0, minLargo = 1e9;
  for (size_t i = 1; i < uscite.size(); i++)
    if (uscite[i - 1].v == 1 && uscite[i].v == 0) {
      double d = uscite[i].t - uscite[i - 1].t;
      maxLargo = std::max(maxLargo, d);
      minLargo = std::min(minLargo, d);
    }
  if (maxLargo > 0) printf("  impulso d'uscita: da %.0f a %.0f us\n", minLargo, maxLargo);
}

// elenco scintilla per scintilla in un intervallo di tempo (per capire i casi strani)
double dettaglioDa = -1, dettaglioA = -1;
void dettaglio() {
  if (dettaglioDa < 0) return;
  printf("  --- dettaglio %.3f-%.3f s ---\n", dettaglioDa, dettaglioA);
  size_t u = 0;
  for (auto& p : pmsVisti) {
    if (p.t < dettaglioDa * 1e6 || p.t > dettaglioA * 1e6) continue;
    std::string s;
    for (u = 0; u < uscite.size(); u++) {
      if (uscite[u].v != 1) continue;
      long k = (long)std::llround(uscite[u].phi / 360.0);
      if (k != p.k) continue;
      char b[64];
      snprintf(b, sizeof b, " %.1f", 360.0 * k - uscite[u].phi);
      s += b;
    }
    printf("  PMS %ld a %.4f s  %5.0f giri  anticipo:%s\n", p.k, p.t / 1e6, p.rpm, s.empty() ? " NESSUNA" : s.c_str());
  }
}

void ultimaRiga(const char* filtro) {
  for (auto it = logSeriale.rbegin(); it != logSeriale.rend(); ++it)
    if (it->second.find(filtro) != std::string::npos) {
      printf("  ultima riga \"%s\" (a %.2f s): %s", filtro, it->first / 1e6, it->second.c_str());
      return;
    }
}

void esegui(double fine_s) {
  std::sort(azioni.begin(), azioni.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  size_t prossima = 0;
  setup();
  while (T < fine_s * 1e6) {
    while (prossima < azioni.size() && azioni[prossima].first <= T) azioni[prossima++].second();
    loop();
    avanza(LOOP_US);
  }
}

}  // namespace sim

using namespace sim;

// =================================================================== SCENARI
// Profilo tipico: fermo, pedivella, si avvia, minimo, accelera, scala, si ferma.
static void profiloGiro(double giriMax) {
  profilo = {{0.0, 0},    {0.5, 0},    {0.6, 350},  {1.4, 350},     {1.8, 1800},
             {3.8, 1800}, {6.8, giriMax}, {8.8, giriMax}, {10.8, 1800}, {11.8, 1800},
             {12.3, 0}};
}

int main(int argc, char** argv) {
  std::string scen = argc > 1 ? argv[1] : "giro";
  for (int i = 2; i < argc; i++) {
    std::string a = argv[i];
    if (a == "-v") ecoSeriale = true;
    if (a == "-d" && i + 2 < argc) { dettaglioDa = atof(argv[i + 1]); dettaglioA = atof(argv[i + 2]); i += 2; }
  }
  printf("=== scenario: %s ===\n", scen.c_str());

  if (scen == "giro") {
    // uso normale: avviamento, minimo, 7200 giri, rilascio
    profiloGiro(7200);
    esegui(12.4);
    analizza({{0.6, 1.4, "pedivella 350 giri (avv. 22)", 22},
              {1.4, 1.8, "si avvia 350->1800", -999},
              {2.3, 3.8, "minimo 1800 (marcia 18)", 18},
              {3.8, 6.8, "accelera 1800->7200", 18},
              {6.8, 8.8, "tiene 7200", 18},
              {8.8, 10.8, "rilascia 7200->1800", 18},
              {10.8, 11.8, "minimo 1800", 18}});
    statisticheUscita();
    ultimaRiga("giri:");
  } else if (scen == "giro_wrap") {
    // come "giro" ma micros() passa da 2^32 a 0 durante la prova
    T0 = 4294967296ULL - 5000000ULL;
    profiloGiro(7200);
    esegui(12.4);
    analizza({{0.6, 1.4, "pedivella 350 giri (avv. 22)", 22},
              {2.3, 3.8, "minimo 1800", 18},
              {3.8, 6.8, "accelera 1800->7200 (wrap a 5s)", 18},
              {6.8, 8.8, "tiene 7200", 18}});
  } else if (scen == "riavvio") {
    // il motore si spegne fermandosi SOPRA una tacca (ingresso basso),
    // poi dopo 3 s si riavvia con la chiave sempre accesa
    profilo = {{0.0, 0},    {0.5, 0},    {0.6, 350},  {1.4, 350},  {1.8, 1800}, {3.8, 1800},
               {4.3, 0},    {7.3, 0},    {7.4, 350},  {8.2, 350},  {8.6, 1800}, {10.0, 1800}};
    quando(4.31, [] { phi = std::floor(phi / 360.0) * 360.0 + (360.0 - THETA1_BTDC) + 2.0; });
    esegui(10.0);
    analizza({{0.6, 1.4, "1a pedivella (avv. 22)", 22},
              {2.3, 3.8, "minimo", 18},
              {7.4, 8.2, "2a pedivella (avv. 22)", 22},
              {8.6, 10.0, "minimo dopo riavvio", 18}});
  } else if (scen == "riavvio_normale") {
    // come "riavvio" ma il motore si ferma lontano dalle tacche (ingresso alto).
    // Lo spostamento va AVANTI di un giro: cosi' la scintilla data mentre il
    // motore si spegneva non viene attribuita al primo PMS dopo il riavvio.
    profilo = {{0.0, 0},    {0.5, 0},    {0.6, 350},  {1.4, 350},  {1.8, 1800}, {3.8, 1800},
               {4.3, 0},    {7.3, 0},    {7.4, 350},  {8.2, 350},  {8.6, 1800}, {10.0, 1800}};
    quando(4.31, [] { phi = (std::floor(phi / 360.0) + 1.0) * 360.0 + 100.0; });
    esegui(10.0);
    analizza({{0.6, 1.4, "1a pedivella (avv. 22)", 22},
              {2.3, 3.8, "minimo", 18},
              {7.4, 8.2, "2a pedivella (avv. 22)", 22},
              {8.6, 10.0, "minimo dopo riavvio", 18}});
  } else if (scen == "seriale_senza_acapo") {
    // a 6000 giri si scrive "18" con il monitor impostato su "Nessun fine riga"
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {5.0, 6000}, {12.0, 6000}};
    invia(7.0, "18");
    esegui(10.0);
    analizza({{5.0, 7.0, "6000 giri", 18},
              {7.0, 8.2, "6000 giri, comando senza a capo", 18},
              {8.2, 10.0, "6000 giri, dopo", 18}});
  } else if (scen == "seriale_con_acapo") {
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {5.0, 6000}, {12.0, 6000}};
    invia(7.0, "18\n");
    esegui(10.0);
    analizza({{5.0, 7.0, "6000 giri", 18},
              {7.0, 8.2, "6000 giri, comando \"18\\n\"", 18},
              {8.2, 10.0, "6000 giri, dopo", 18}});
  } else if (scen == "diagnosi_in_moto") {
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {5.0, 6000}, {12.0, 6000}};
    invia(7.0, "d\n");
    esegui(10.0);
    analizza({{5.0, 7.0, "6000 giri", 18},
              {7.0, 7.5, "6000 giri, comando d", 18},
              {7.5, 10.0, "6000 giri, dopo", 18}});
  } else if (scen == "anticipo12_alti") {
    // anticipo ridotto a 12 gradi e limitatore a 9000: la scintilla cade
    // vicino alla 2a tacca (4,3 gradi prima del PMS)
    invia(0.1, "12\n");
    invia(0.2, "l9000\n");
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {6.0, 8500}, {9.0, 8500}};
    esegui(9.0);
    analizza({{2.3, 3.0, "minimo (12)", 12},
              {3.0, 6.0, "accelera 1800->8500", 12},
              {6.0, 9.0, "tiene 8500", 12}});
    ultimaRiga("giri:");
  } else if (scen == "sgancio") {
    // a 7000 giri manca una volta la 2a tacca (disturbo/filo): il programma
    // perde il giro e per qualche giro usa la logica di avviamento
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {6.0, 7000}, {9.0, 7000}};
    quando(7.0, [] { giriSenzaTacca2.insert((long)std::floor(phi / 360.0) + 2); });
    esegui(9.0);
    analizza({{6.0, 7.0, "7000 giri", 18},
              {7.0, 7.1, "7000 giri, manca 1 tacca", 18},
              {7.1, 9.0, "7000 giri, dopo", 18}});
    ultimaRiga("giri:");
  } else if (scen == "limitatore") {
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {6.0, 8200}, {9.0, 8200}};
    esegui(9.0);
    analizza({{3.0, 5.4, "accelera fino a ~7300", 18},
              {6.0, 9.0, "8200 richiesti (lim. 7500)", -999}});
    ultimaRiga("giri:");
  } else if (scen == "minimo_irregolare") {
    // minimo con variazione giro-giro di +-8% (2T che "quattrotempeggia")
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {12.0, 1800}};
    quando(2.5, [] { jitterRel = 0.08; });
    esegui(12.0);
    analizza({{2.5, 12.0, "minimo 1800 +-8% giro-giro", 18}});
    ultimaRiga("giri:");
  } else if (scen == "minimo_4") {
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {12.0, 1800}};
    quando(2.5, [] { jitterRel = 0.04; });
    esegui(12.0);
    analizza({{2.5, 12.0, "minimo 1800 +-4% giro-giro", 18}});
    ultimaRiga("giri:");
  } else if (scen == "strappo") {
    // gas spalancato 1800->7400 in 1 s, poi chiuso 7400->2000 in 1,5 s
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800},
               {4.0, 7400}, {5.0, 7400}, {6.5, 2000}, {8.0, 2000}};
    esegui(8.0);
    analizza({{3.0, 4.0, "strappo 1800->7400 in 1 s", 18},
              {4.0, 5.0, "7400", 18},
              {5.0, 6.5, "chiude 7400->2000 in 1,5 s", 18},
              {6.5, 8.0, "2000", 18}});
    ultimaRiga("giri:");
  } else if (scen == "pedivella_lenta") {
    profilo = {{0, 0}, {0.5, 0}, {0.6, 200}, {1.8, 200}, {2.3, 1800}, {5.0, 1800}};
    esegui(5.0);
    analizza({{0.6, 1.8, "pedivella 200 giri (avv. 22)", 22},
              {1.8, 2.3, "si avvia 200->1800", -999},
              {2.8, 5.0, "minimo", 18}});
  } else if (scen == "motorino") {
    profilo = {{0, 0}, {0.5, 0}, {0.55, 550}, {1.6, 550}, {1.9, 1800}, {5.0, 1800}};
    esegui(5.0);
    analizza({{0.55, 1.6, "motorino 550 giri (avv. 22)", 22},
              {1.6, 1.9, "si avvia 550->1800", -999},
              {2.4, 5.0, "minimo", 18}});
  } else if (scen == "comando_in_moto") {
    // a 7000 giri si cambia l'anticipo (16) e la correzione (c2.5), poi si torna al minimo
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {5.0, 7000},
               {8.0, 7000}, {9.5, 1800}, {11.0, 1800}};
    invia(6.0, "16\n");
    invia(6.5, "c2.5\n");
    esegui(11.0);
    analizza({{5.0, 6.0, "7000 giri (18)", 18},
              {6.0, 6.5, "7000, scrive 16", 16},
              {6.5, 8.0, "7000, scrive c2.5 (+0,5 gradi)", 16.5},
              {9.5, 11.0, "minimo", 16.5}});
    printf("  memoria (NVS): ant=%d corr=%d\n", nvs.count("ant") ? nvs["ant"] : -1,
           nvs.count("corr") ? nvs["corr"] : -1);
    for (auto& r : logSeriale)
      if (r.second.find(">>>") != std::string::npos) printf("  [%6.3f s] %s", r.first / 1e6, r.second.c_str());
  } else if (scen == "curva") {
    // da usare con una copia dello sketch in cui CURVA_MENO = {0, 0, 10, 30}
    // (curva_prova.sh): limitatore a 9000, salita lenta fino a 8800
    invia(0.1, "l9000\n");
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800},
               {4.0, 6000}, {5.0, 6000}, {5.5, 7000}, {6.5, 7000}, {7.0, 7500}, {8.0, 7500},
               {8.5, 8000}, {9.5, 8000}, {10.0, 8800}, {11.0, 8800}};
    esegui(11.0);
    analizza({{4.0, 5.0, "6000 (curva: 18)", 18},
              {5.5, 6.5, "7000 (curva: 18)", 18},
              {7.0, 8.0, "7500 (curva: 17,5)", 17.5},
              {8.5, 9.5, "8000 (curva: 17)", 17},
              {10.0, 11.0, "8800 (curva: 15,4)", 15.4}});
    ultimaRiga("giri:");
  } else if (scen == "curva_forte") {
    // copia con CURVA_MENO = {0, 0, 40, 80}: a 8800 l'anticipo scende a 10,8
    invia(0.1, "l9000\n");
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800},
               {4.0, 6000}, {5.0, 6000}, {5.5, 7000}, {6.5, 7000}, {7.0, 7500}, {8.0, 7500},
               {8.5, 8000}, {9.5, 8000}, {10.0, 8800}, {11.0, 8800}};
    esegui(11.0);
    analizza({{4.0, 5.0, "6000 (curva: 18)", 18},
              {5.5, 6.5, "7000 (curva: 18)", 18},
              {7.0, 8.0, "7500 (curva: 16)", 16},
              {8.5, 9.5, "8000 (curva: 14)", 14},
              {10.0, 11.0, "8800 (curva: 10,8)", 10.8}});
    ultimaRiga("giri:");
  } else if (scen == "comando_in_diagnosi") {
    // diagnosi e, 20 ms dopo, un comando: la risposta deve aspettare la FIFO?
    profilo = {{0, 0}, {0.5, 0}, {0.6, 350}, {1.4, 350}, {1.8, 1800}, {3.0, 1800}, {5.0, 7000}, {12.0, 7000}};
    invia(7.0, "d\n");
    invia(7.02, "18\n");
    invia(7.04, "c3\n");
    esegui(9.0);
    analizza({{5.0, 7.0, "7000 giri", 18},
              {7.0, 7.6, "7000, d + 18 + c3", 18},
              {7.6, 9.0, "7000 giri, dopo", 18}});
  } else {
    printf("scenario sconosciuto\n");
    return 1;
  }
  dettaglio();
  return 0;
}
