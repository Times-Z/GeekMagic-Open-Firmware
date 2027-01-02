// The bare minimum of the ESP8266 core to compile the loader on a PC (test/loader_test.cpp): an emulated ST7789 that
// keeps the frame, a 4 MB flash that behaves like NOR (writes only clear bits) and an updater that stages like the core.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstdlib>

#define PROGMEM
#define PGM_P const char *
#define PSTR(s) (s)
#define F(s) (s)
#define FPSTR(s) (s)
#define pgm_read_byte(p) (*(const uint8_t *)(p))
#define pgm_read_word(p) (*(const uint16_t *)(p))
#define strlen_P strlen
#define memcmp_P memcmp
#define snprintf_P snprintf
#define LOW 0
#define HIGH 1
#define OUTPUT 1
#define MSBFIRST 1
#define SPI_MODE3 3
#define U_FLASH 0
typedef const char __FlashStringHelper;

inline void delay(unsigned) {}
inline void yield() {}
inline size_t strlcpy(char *d, const char *s, size_t n) {
  size_t l = strlen(s);
  if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
  return l;
}

struct String : std::string {
  String() {}
  String(const char *s) : std::string(s ? s : "") {}
  String(const std::string &s) : std::string(s) {}
  const char *c_str() const { return std::string::c_str(); }
};
inline String operator+(const String &a, const String &b) { return String(std::string(a) + std::string(b)); }

// ---- screen ----
extern uint16_t fb[240 * 240];
void fakePin(int pin, int v);
void fakeSpi(uint8_t b);
inline void pinMode(int, int) {}
inline void digitalWrite(int pin, int v) { fakePin(pin, v); }
struct SPISettings { SPISettings(uint32_t, int, int) {} };
struct FakeSpi {
  void begin() {}
  void beginTransaction(SPISettings) {}
  void write(uint8_t b) { fakeSpi(b); }
  void write16(uint16_t w) { fakeSpi(w >> 8); fakeSpi(w & 255); }
  void writePattern(const uint8_t *p, uint8_t n, uint32_t rep) { while (rep--) for (uint8_t i = 0; i < n; i++) fakeSpi(p[i]); }
};
extern FakeSpi SPI;

struct FakeSerial {
  void begin(int) {}
  template <class... A> void printf_P(const char *f, A... a) { (void)f; }
  void println(const char *) {}
  void println(const String &) {}
};
extern FakeSerial Serial;

// ---- Wi-Fi ----
enum { WL_CONNECTED = 3, WIFI_STA = 1, WIFI_AP = 2 };
struct IP { String toString() const { return "192.168.4.1"; } };
struct FakeWiFi {
  void persistent(bool) {}
  void mode(int) {}
  void hostname(const char *) {}
  void begin(const char *, const char *) {}
  int status() { return 0; }
  bool softAP(const char *) { return true; }
  IP softAPIP() { return {}; }
  IP localIP() { return {}; }
};
extern FakeWiFi WiFi;

// ---- flash and updater ----
uint32_t crc32(const void *data, size_t length, uint32_t crc = 0xffffffff);
enum { ACTION_COPY_RAW = 1 };
struct eboot_command { uint32_t magic, action, args[29], crc32; };
extern int ebootClears;
extern eboot_command ebootCommand;  // magic 0: no command
inline void eboot_command_clear() { ebootClears++; ebootCommand = {}; }
inline int eboot_command_read(eboot_command *c) { *c = ebootCommand; return ebootCommand.magic ? 0 : 1; }
extern uint8_t flash[0x400000];
extern uint32_t realSize, sketchSize, chipMode;
extern bool flashBroken;
struct FakeEsp {
  uint32_t getFlashChipRealSize() { return realSize; }
  uint32_t getFlashChipMode() { return chipMode; }
  uint32_t getFreeSketchSpace() { return 0x100000 - ((sketchSize + 4095) & ~4095u); }  // 4m3m, as in the core
  bool flashEraseSector(uint32_t n) { memset(flash + n * 4096, 0xFF, 4096); return true; }
  bool flashWrite(uint32_t at, const uint32_t *d, size_t n) {
    const uint8_t *b = (const uint8_t *)d;
    for (size_t i = 0; i < n; i++) flash[at + i] &= b[i];
    if (flashBroken) flash[at + 100] ^= 1;
    return true;
  }
  bool flashRead(uint32_t at, uint32_t *d, size_t n) { memcpy(d, flash + at, n); return true; }
  void restart();
};
extern FakeEsp ESP;
struct FakeUpdate {
  bool running = false, scheduled = false;
  size_t want = 0, got = 0, start = 0;
  size_t damageAt = 0;  // flash byte that does not keep what was written
  bool begin(size_t n, int) {
    size_t room = (n + 4095) & ~4095u;
    start = 0x100000 - room;
    if (room > 0x100000 || start < ((sketchSize + 4095) & ~4095u)) return false;
    running = true; want = n; got = 0;
    return true;
  }
  size_t write(const uint8_t *d, size_t n) {
    if (!running || got + n > want) return 0;
    memcpy(flash + start + got, d, n);
    if (got == 0) flash[start + 2] = chipMode;  // the updater sets the flash mode of the chip
    got += n;
    return n;
  }
  bool end(bool evenIfRemaining = false) {
    if (!running) return false;
    running = false;
    if (evenIfRemaining || got == want) {
      scheduled = true;
      ebootCommand = {1, ACTION_COPY_RAW, {uint32_t(start), 0, uint32_t(got)}, 0};
      if (damageAt) flash[start + damageAt] ^= 1;
    }
    return scheduled;
  }
  bool isRunning() { return running; }
};
extern FakeUpdate Update;

// ---- server ----
enum { HTTP_GET, HTTP_POST, HTTP_OPTIONS };
enum { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
struct HTTPUpload {
  int status;
  String filename;
  size_t totalSize, currentSize, contentLength;
  uint8_t buf[2048];
};
struct FakeClient { void setNoDelay(bool) {} void stop() {} };
struct ESP8266WebServer {
  typedef std::function<void()> Fn;
  struct Route { String uri; int method; Fn fn, up; };
  std::vector<Route> routes;
  HTTPUpload up;
  String crc, body;
  int code = 0;
  explicit ESP8266WebServer(int) {}
  void on(const char *u, int m, Fn f) { routes.push_back({u, m, f, nullptr}); }
  void on(const char *u, int m, Fn f, Fn g) { routes.push_back({u, m, f, g}); }
  void begin() {}
  void handleClient() {}
  void collectHeaders(const char *) {}
  String header(const char *) { return crc; }
  HTTPUpload &upload() { return up; }
  FakeClient client() { return {}; }
  void sendHeader(const char *, const char *) {}
  void send(int c, const char *, const String &b) { code = c; body = b; }
  void send_P(int c, const char *, const char *b) { code = c; body = b; }
  Route *find(const char *u, int m) { for (auto &r : routes) if (r.uri == u && r.method == m) return &r; return nullptr; }
};
