// Finto ambiente Arduino-ESP32 (core 3.x) per far girare lo sketch su PC.
// Il tempo e' simulato: micros()/millis() leggono l'orologio del simulatore,
// gli interrupt (ingresso e timer) vengono chiamati dal simulatore quando
// il segnale del motore cambia o quando l'allarme del timer scade.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <cmath>
#include <string>

#define IRAM_ATTR
#define ARDUINO_ISR_ATTR
#define HIGH 1
#define LOW 0
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05
#define RISING 0x01
#define FALLING 0x02
#define CHANGE 0x03

// ---- servizi forniti dal simulatore (sim.cpp) ----
namespace sim {
uint32_t microsNow();
uint32_t millisNow();
void busyMain(double us);          // il loop resta occupato (gli interrupt girano)
void busyNoIrq(double us);         // flash/NVS: interrupt sospesi
void busyInIsr(double us);         // attesa attiva dentro un interrupt
bool inIsr();
void pinWrite(int pin, int v);
int  pinRead(int pin);
void attachGpio(int pin, void (*fn)());
void serialOut(const char* s, size_t n);
int  serialAvailable();
int  serialFreeTx();               // byte liberi nella FIFO di trasmissione
void serialTxBuffer(size_t n);     // Serial.setTxBufferSize
int  serialReadChar();              // -1 se non c'e' niente
bool serialWaitChar(double timeoutUs);  // aspetta un carattere (true = arrivato)
void criticalEnter();
void criticalExit();
}

// ---- String (sottoinsieme usato dallo sketch) ----
class String {
 public:
  std::string s;
  String() {}
  String(const char* c) : s(c ? c : "") {}
  String(const std::string& x) : s(x) {}
  unsigned int length() const { return (unsigned int)s.size(); }
  char operator[](unsigned int i) const { return i < s.size() ? s[i] : 0; }
  char charAt(unsigned int i) const { return (*this)[i]; }
  bool operator==(const char* c) const { return s == c; }
  bool operator!=(const char* c) const { return s != c; }
  bool operator==(const String& o) const { return s == o.s; }
  void trim() {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    s = s.substr(a, b - a);
  }
  void replace(char a, char b) { for (auto& ch : s) if (ch == a) ch = b; }
  String substring(unsigned int from) const { return from >= s.size() ? String() : String(s.substr(from)); }
  String substring(unsigned int from, unsigned int to) const {
    if (from >= s.size() || to <= from) return String();
    return String(s.substr(from, to - from));
  }
  float toFloat() const { return (float)atof(s.c_str()); }
  long toInt() const { return atol(s.c_str()); }
  const char* c_str() const { return s.c_str(); }
  void toLowerCase() { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); }
  bool startsWith(const char* p) const { return s.rfind(p, 0) == 0; }
  String& operator+=(char c) { s += c; return *this; }
};

inline bool isDigit(char c) { return c >= '0' && c <= '9'; }

// ---- Serial ----
struct HardwareSerialMock {
  unsigned long timeoutMs = 1000;   // come Stream di Arduino
  void begin(unsigned long) {}
  size_t setTxBufferSize(size_t n) { sim::serialTxBuffer(n); return n; }
  void setTimeout(unsigned long ms) { timeoutMs = ms; }
  int available() { return sim::serialAvailable(); }
  int availableForWrite() { return sim::serialFreeTx(); }
  int read() { return sim::serialReadChar(); }
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    sim::serialOut(buf, (size_t)n);
    return (size_t)n;
  }
  size_t println(const char* c) {
    std::string x = std::string(c) + "\r\n";
    sim::serialOut(x.c_str(), x.size());
    return x.size();
  }
  size_t println(const String& c) { return println(c.c_str()); }
  size_t print(const char* c) { sim::serialOut(c, strlen(c)); return strlen(c); }
  // Stream::readStringUntil: ogni carattere viene atteso fino a timeoutMs
  String readStringUntil(char term) {
    std::string r;
    for (;;) {
      if (sim::serialAvailable() == 0 && !sim::serialWaitChar(timeoutMs * 1000.0)) break;
      int c = sim::serialReadChar();
      if (c < 0 || c == term) break;
      r += (char)c;
    }
    return String(r);
  }
};
extern HardwareSerialMock Serial;

// ---- pin ----
inline void pinMode(int, int) {}
inline void digitalWrite(int pin, int v) { sim::pinWrite(pin, v); }
inline int digitalRead(int pin) { return sim::pinRead(pin); }
inline int digitalPinToInterrupt(int p) { return p; }
inline void attachInterrupt(int pin, void (*fn)(), int) { sim::attachGpio(pin, fn); }

// ---- tempo ----
inline uint32_t micros() { return sim::microsNow(); }
inline uint32_t millis() { return sim::millisNow(); }
inline void delay(uint32_t ms) { sim::busyMain(ms * 1000.0); }
inline void delayMicroseconds(uint32_t us) {
  if (sim::inIsr()) sim::busyInIsr(us); else sim::busyMain(us);
}
inline void yield() {}
inline void enableLoopWDT() {}

// ---- sezioni critiche ----
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) sim::criticalEnter()
#define portEXIT_CRITICAL(m) sim::criticalExit()
#define portENTER_CRITICAL_ISR(m) do {} while (0)
#define portEXIT_CRITICAL_ISR(m) do {} while (0)

// ---- timer hardware (API core 3.x) ----
struct hw_timer_t;
hw_timer_t* timerBegin(uint32_t frequency);
void timerAttachInterrupt(hw_timer_t* t, void (*fn)());
void timerWrite(hw_timer_t* t, uint64_t val);
uint64_t timerRead(hw_timer_t* t);
void timerAlarm(hw_timer_t* t, uint64_t alarm, bool autoreload, uint64_t reload_count);
void timerStop(hw_timer_t* t);
void timerStart(hw_timer_t* t);
