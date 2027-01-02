// SPDX-License-Identifier: GPL-3.0-or-later
// Host test: compiles the real src/main.cpp against a fake core, uploads real images and damaged copies, and checks the
// whole 4 MB flash after each one. It does not replace a test on the device.
#include "fake.h"
#include "../src/main.cpp"

uint16_t fb[240 * 240];
uint8_t flash[0x400000];
uint32_t realSize = 0x400000, sketchSize = 306672, chipMode = 2;
bool flashBroken = false;
FakeSpi SPI;
FakeSerial Serial;
FakeWiFi WiFi;
FakeEsp ESP;
FakeUpdate Update;
int ebootClears = 0, restarts = 0;
eboot_command ebootCommand = {};
void FakeEsp::restart() { restarts++; }

uint32_t crc32(const void *data, size_t length, uint32_t crc) {  // same as the core
  const uint8_t *p = (const uint8_t *)data;
  while (length--) {
    uint8_t c = *p++;
    for (uint32_t i = 0x80; i > 0; i >>= 1) {
      bool bit = crc & 0x80000000;
      if (c & i) bit = !bit;
      crc <<= 1;
      if (bit) crc ^= 0x04c11db7;
    }
  }
  return crc;
}

static int dc = 1, cmd = 0, argn = 0, x0, x1, y0, y1, cx, cy, half = -1;
static uint8_t args[4];
void fakePin(int pin, int v) { if (pin == LCD_DC) dc = v; }
void fakeSpi(uint8_t b) {
  if (!dc) { cmd = b; argn = 0; half = -1; if (cmd == 0x2C) { cx = x0; cy = y0; } return; }
  if (cmd == 0x2A || cmd == 0x2B) {
    if (argn < 4) args[argn++] = b;
    if (argn == 4) {
      int a = args[0] << 8 | args[1], z = args[2] << 8 | args[3];
      if (cmd == 0x2A) { x0 = a; x1 = z; } else { y0 = a; y1 = z; }
    }
  } else if (cmd == 0x2C) {
    if (half < 0) { half = b; return; }
    uint16_t c = half << 8 | b;
    half = -1;
    if (cx < 240 && cy < 240) fb[cy * 240 + cx] = c;
    if (++cx > x1) { cx = x0; cy++; }
  }
}

static void shot(const char *dir, const char *name) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
  FILE *f = fopen(path, "wb");
  fprintf(f, "P6 240 240 255\n");
  for (int i = 0; i < 240 * 240; i++) {
    uint16_t c = fb[i];
    uint8_t rgb[3] = {uint8_t((c >> 11) * 255 / 31), uint8_t(((c >> 5) & 63) * 255 / 63), uint8_t((c & 31) * 255 / 31)};
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

typedef std::vector<uint8_t> Bytes;
static int failures = 0;
static void check(bool ok, const char *name) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", name);
  if (!ok) failures++;
}

static Bytes load(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  Bytes b;
  uint8_t buf[4096];
  for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) b.insert(b.end(), buf, buf + n);
  fclose(f);
  return b;
}

static const char *shotDir;
// Like the core: 2 KB chunks, contentLength covers the whole form
static void send(const char *url, const Bytes &img, long cut = -1, const char *crc = "", const char *name = nullptr) {
  auto *route = server.find(url, HTTP_POST);
  HTTPUpload &u = server.up;
  u = HTTPUpload{};
  server.crc = crc;
  server.code = 0;
  Update.scheduled = false;
  ebootCommand = {};
  u.contentLength = img.size() + 200;
  u.status = UPLOAD_FILE_START;
  route->up();
  for (size_t o = 0; o < img.size(); o += u.currentSize) {
    if (cut >= 0 && (long)o >= cut) { u.status = UPLOAD_FILE_ABORTED; route->up(); return; }
    u.currentSize = std::min<size_t>(2048, img.size() - o);
    memcpy(u.buf, img.data() + o, u.currentSize);
    u.status = UPLOAD_FILE_WRITE;
    route->up();
    u.totalSize += u.currentSize;
    if (name && o < img.size() / 2 && o + u.currentSize >= img.size() / 2) shot(shotDir, name);
  }
  u.status = UPLOAD_FILE_END;
  route->up();
  route->fn();
}

static Bytes before;
static void fill() { for (size_t i = 0; i < sizeof flash; i++) flash[i] = i * 7 + i / 4096; before.assign(flash, flash + sizeof flash); }
static bool same(size_t a, size_t b) { return !memcmp(flash + a, before.data() + a, b - a); }
static std::string hexCrc(const Bytes &b) { char t[12]; snprintf(t, sizeof t, "%x", crc32(b.data(), b.size(), 0xFFFFFFFF)); return t; }

int main(int argc, char **argv) {
  if (argc < 4 || argc % 2) { fprintf(stderr, "usage: loader_test screens-folder firmware.bin littlefs.bin [firmware littlefs ...]\n"); return 2; }
  shotDir = argv[1];
  setup();
  shot(shotDir, "1_home");
  Bytes app, fs;
  for (int i = 2; i < argc; i += 2) {
    app = load(argv[i]); fs = load(argv[i + 1]);
    printf("-- %s (%zu) + %s (%zu)\n", argv[i], app.size(), argv[i + 1], fs.size());
    fill();
    const size_t start = 0x3FA000 - fs.size();
    send("/fs", fs, -1, hexCrc(fs).c_str(), i == 2 ? "2_filesystem" : nullptr);
    check(server.code == 200 && !memcmp(flash + start, fs.data(), fs.size()), "filesystem written where its superblock says");
    check(same(0, start) && same(0x3FA000, 0x400000), "nothing else touched (loader, EEPROM, WiFi calibration)");
    if (i == 2) shot(shotDir, "3_filesystem_ok");
    before.assign(flash, flash + sizeof flash);
    int r = restarts;
    send("/update", app, -1, "", i == 2 ? "4_firmware" : nullptr);
    check(server.code == 200 && ebootCommand.magic && restarts == r + 1 && flash[Update.start + 2] == chipMode && !memcmp(flash + Update.start + 3, app.data() + 3, app.size() - 3), "firmware staged and scheduled");
    check(same(0, (sketchSize + 4095) & ~4095u) && same(0x100000, 0x400000), "staging stays between the loader and 0x100000");
    const bool overlaps = app.size() > Update.start;
    check(overlaps == (app.size() > 0x80000), overlaps ? "larger than 512 KB: the copy overwrites its source" : "the copy never reaches its source, a reset can redo it");
    if (i == 2) shot(shotDir, "5_installing");
  }

  puts("-- refused filesystems, nothing may change");
  auto refusedFs = [&](Bytes b, const char *name) { fill(); send("/fs", b); check(server.code == 400 && same(0, 0x400000), name); };
  Bytes x = fs; x.resize(fs.size() - 4096); refusedFs(x, "truncated file");
  x = fs; x.insert(x.end(), 4096, 0); refusedFs(x, "file too long");
  x = fs; x[25] ^= 0x10; refusedFs(x, "other block size");
  x = fs; x[28] -= 1; refusedFs(x, "size that fits no layout");
  x = fs; x[28] = x[29] = x[30] = x[31] = 0xFF; refusedFs(x, "absurd block count");
  refusedFs(app, "firmware sent as filesystem");
  refusedFs({}, "empty upload");
  refusedFs(Bytes(fs.begin(), fs.begin() + 20), "20 byte file");
  realSize = 0x200000; refusedFs(fs, "2 MB chip"); realSize = 0x400000;

  puts("-- filesystem failures after writing started");
  const size_t start = 0x3FA000 - fs.size();
  auto brokenFs = [&](const char *name, int code) { check(server.code == code && !strcmp(FS_INCOMPLETE, "filesystem incomplete, send it again") && same(0, start) && same(0x3FA000, 0x400000) && restarts == (argc - 2) / 2, name); };
  fill(); send("/fs", fs, fs.size() / 2); brokenFs("interrupted: loader untouched", 0);
  shot(shotDir, "6_filesystem_failed");
  fill(); flashBroken = true; send("/fs", fs); flashBroken = false; brokenFs("flash that reads back wrong", 400);
  fill(); send("/fs", fs, -1, "12345678"); brokenFs("CRC different from the browser", 400);
  send("/fs", fs, -1, hexCrc(fs).c_str());
  check(server.code == 200 && !memcmp(flash + start, fs.data(), fs.size()), "second try works without a restart");

  puts("-- refused firmware, nothing scheduled");
  auto refusedApp = [&](Bytes b, const char *name, long cut = -1) {
    fill(); int r = restarts, e = ebootClears; bool wrote;
    send("/update", b, cut);
    wrote = !same(0x4B000, 0x100000);
    check((cut >= 0 || server.code == 400) && !ebootCommand.magic && restarts == r && same(0, 0x4B000) && same(0x100000, 0x400000) && (!wrote || ebootClears > e), name);
  };
  x = app; x[0] = 0x1F; x[1] = 0x8B; refusedApp(x, ".bin.gz");
  x = app; x.resize(app.size() - 1000); refusedApp(x, "truncated");
  x = app; x[app.size() / 2] ^= 0x10; refusedApp(x, "one flipped bit");
  x = app; x.push_back(0); refusedApp(x, "one extra byte");
  x = app; x[6] = 0x08; refusedApp(x, "image for another chip");
  x = app; x[4096] = 0; refusedApp(x, "no app after the boot loader");
  refusedApp(fs, "filesystem sent as firmware");
  refusedApp({}, "empty upload");
  refusedApp(app, "interrupted", app.size() / 2);
  shot(shotDir, "7_firmware_failed");
  for (size_t at : {size_t(1), size_t(2), size_t(4112), size_t(4116), app.size() / 2, app.size() - 1}) {
    Update.damageAt = at;
    refusedApp(app, ("flash damaged at byte " + std::to_string(at)).c_str());
  }
  Update.damageAt = 0;
  int r = restarts;
  send("/update", app);
  check(server.code == 200 && ebootCommand.magic && restarts == r + 1, "second try works without a restart");
  chipMode = 3;
  send("/update", app);
  check(server.code == 200 && ebootCommand.magic && flash[Update.start + 2] == 3, "flash mode changed by the updater is accepted");

  printf("%s\n", failures ? "loader_test: FAILED" : "loader_test: ok");
  return failures != 0;
}
