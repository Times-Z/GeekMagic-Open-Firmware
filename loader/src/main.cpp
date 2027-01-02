// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GeekMagic Loader
 * Copyright (C) 2026 Davi Mattos (davicorrea0)
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * Small firmware used to switch between firmwares without opening the device. It is small enough for the stock updater,
 * then its own page takes a filesystem image, a firmware image or both.
 *
 * Adapted from the SmallTV Pomo Desk loader (https://github.com/davicorrea0/smalltv-pomodoro/tree/main/loader).
 * Its minimal upload server started from smalltv-mod (https://github.com/giovi321/smalltv-mod), WTFPL v2.
 *
 * Flash map (4 MB):
 *   0x000000  this loader, the new firmware is staged above it and never crosses 0x100000
 *   0x100000  first possible filesystem start (4m3m), then 0x200000 (4m2m) and 0x300000 (4m1m)
 *   0x3FA000  end of every filesystem. The EEPROM and WiFi calibration sectors above are never written
 */

#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <SPI.h>
#include <Updater.h>
#include <coredecls.h>
#include <eboot_command.h>

#include "font.h"

static constexpr const char* AP_SSID = "GeekMagic-Loader";

// Same wiring as include/config/ConfigManager.h
static constexpr uint8_t LCD_DC = 0;
static constexpr uint8_t LCD_RST = 2;
static constexpr uint8_t LCD_BACKLIGHT = 5;  // active low
static constexpr uint8_t LCD_CS = 15;
static constexpr int LCD_SIZE = 240;
static constexpr uint32_t LCD_SPI_HZ = 40000000;

static constexpr uint32_t SECTOR = 4096;
static constexpr uint32_t FLASH_4MB = 0x400000;
static constexpr uint32_t FS_END = 0x3FA000;
static constexpr uint32_t FS_BLOCK = 8192;

static constexpr uint32_t APP_MODE = 2;              // flash mode, the updater sets the one of the chip
static constexpr uint32_t APP_OFFSET = 4096;         // the app image follows the boot loader sector
static constexpr uint32_t APP_FIELDS = 4112;         // image size and CRC written by elf2bin
static constexpr uint32_t APP_FIELDS_END = 4120;
static constexpr uint8_t ESP_MAGIC = 0xE9;
static constexpr uint8_t GZIP_MAGIC = 0x1F;

static ESP8266WebServer server(80);

// ---------- screen: a few raw ST7789 commands, no graphics library ----------

static constexpr auto rgb(uint8_t red, uint8_t green, uint8_t blue) -> uint16_t {
    return ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3);
}

static constexpr uint16_t BLACK = rgb(0, 0, 0);
static constexpr uint16_t WHITE = rgb(242, 242, 242);
static constexpr uint16_t GREY = rgb(125, 125, 135);
static constexpr uint16_t DARK = rgb(44, 44, 50);
static constexpr uint16_t BLUE = rgb(1, 170, 255);
static constexpr uint16_t RED = rgb(255, 90, 71);
static constexpr uint16_t GREEN = rgb(62, 207, 122);
static constexpr uint16_t YELLOW = rgb(255, 196, 40);

static void lcdCommand(uint8_t command) {
    digitalWrite(LCD_DC, LOW);
    SPI.write(command);
    digitalWrite(LCD_DC, HIGH);
}

static void lcdWindow(int x, int y, int width, int height) {
    lcdCommand(0x2A);
    SPI.write16(x);
    SPI.write16(x + width - 1);
    lcdCommand(0x2B);
    SPI.write16(y);
    SPI.write16(y + height - 1);
    lcdCommand(0x2C);
}

static void lcdFill(int x, int y, int width, int height, uint16_t color) {
    if (width <= 0 || height <= 0) {
        return;
    }

    const uint8_t pixel[2] = {static_cast<uint8_t>(color >> 8), static_cast<uint8_t>(color)};
    lcdWindow(x, y, width, height);
    SPI.writePattern(pixel, sizeof(pixel), static_cast<uint32_t>(width) * height);
}

static void lcdChar(int x, int y, char character, int scale, uint16_t color) {
    if (character < 32 || character > 126) {
        character = '?';
    }

    const uint8_t* glyph = kFont5x7 + ((character - 32) * 5);
    lcdWindow(x, y, 6 * scale, 8 * scale);

    for (int row = 0; row < 8 * scale; row++) {
        for (int column = 0; column < 6 * scale; column++) {
            const bool lit = column < 5 * scale && ((pgm_read_byte(glyph + (column / scale)) >> (row / scale)) & 1) != 0;
            SPI.write16(lit ? color : BLACK);
        }
    }
}

/**
 * @brief Draw a centered line, text may be in flash or RAM
 */
static void lcdText(int y, int scale, uint16_t color, const char* text) {
    const int length = strlen_P(text);
    int x = (LCD_SIZE - (length * 6 * scale) + scale) / 2;

    for (int i = 0; i < length; i++, x += 6 * scale) {
        if (x >= 0 && x + (6 * scale) <= LCD_SIZE) {
            lcdChar(x, y, pgm_read_byte(text + i), scale, color);
        }
    }
}

static void lcdBegin() {
    pinMode(LCD_BACKLIGHT, OUTPUT);
    digitalWrite(LCD_BACKLIGHT, HIGH);
    pinMode(LCD_CS, OUTPUT);
    digitalWrite(LCD_CS, LOW);
    pinMode(LCD_DC, OUTPUT);
    digitalWrite(LCD_DC, HIGH);
    pinMode(LCD_RST, OUTPUT);
    digitalWrite(LCD_RST, LOW);
    delay(20);
    digitalWrite(LCD_RST, HIGH);
    delay(150);
    SPI.begin();
    SPI.beginTransaction(SPISettings(LCD_SPI_HZ, MSBFIRST, SPI_MODE3));
    lcdCommand(0x01);  // software reset
    delay(150);
    lcdCommand(0x11);  // sleep out
    delay(120);
    lcdCommand(0x3A);  // 16 bits per pixel
    SPI.write(0x55);
    lcdCommand(0x36);  // orientation
    SPI.write(0x00);
    lcdCommand(0x21);  // inverted colors, IPS panel
    lcdCommand(0x13);  // normal display
    lcdFill(0, 0, LCD_SIZE, LCD_SIZE, BLACK);
    lcdCommand(0x29);  // display on
    digitalWrite(LCD_BACKLIGHT, LOW);
}

static void showWhere(int y) {
    lcdText(y, 1, GREY, PSTR("1. Join this Wi-Fi network"));
    lcdText(y + 14, 2, YELLOW, AP_SSID);
    lcdText(y + 44, 1, GREY, PSTR("2. Open in the browser"));
    lcdText(y + 58, 2, YELLOW, PSTR("192.168.4.1"));
}

static void showHome() {
    lcdFill(0, 0, LCD_SIZE, LCD_SIZE, BLACK);
    lcdText(30, 2, BLUE, PSTR("GeekMagic Loader"));
    showWhere(80);
    lcdText(190, 1, GREY, PSTR("then choose the files to install"));
}

/**
 * @brief Show why an upload failed and where to retry
 */
static void showFailure(const char* reason, const char* state) {
    lcdFill(0, 0, LCD_SIZE, LCD_SIZE, BLACK);
    lcdText(22, 2, RED, PSTR("Update failed"));
    lcdText(48, 1, WHITE, reason);
    lcdText(64, 1, GREY, state);
    showWhere(96);
    lcdText(200, 1, GREY, PSTR("this loader is still running"));
}

static int shownPercent = -1;

static void showProgress(int percent) {
    constexpr int BAR_X = 20;
    constexpr int BAR_Y = 106;
    constexpr int BAR_WIDTH = 200;
    constexpr int BAR_HEIGHT = 12;

    if (percent == shownPercent) {
        return;
    }

    const int lit = BAR_WIDTH * percent / 100;
    lcdFill(BAR_X, BAR_Y, lit, BAR_HEIGHT, BLUE);
    lcdFill(BAR_X + lit, BAR_Y, BAR_WIDTH - lit, BAR_HEIGHT, DARK);
    lcdFill(60, 134, 120, 24, BLACK);

    char text[8];
    snprintf_P(text, sizeof(text), PSTR("%d%%"), percent);
    lcdText(134, 3, WHITE, text);
    shownPercent = percent;
}

static void showBusy(const char* what) {
    lcdFill(0, 0, LCD_SIZE, LCD_SIZE, BLACK);
    lcdText(44, 2, WHITE, what);
    lcdText(186, 2, YELLOW, PSTR("Do not unplug"));
    shownPercent = -1;
    showProgress(0);
}

// ---------- uploads ----------

static const char* error = nullptr;  // why the current upload was refused, in flash
static bool firstChunk = false;
static bool uploadOk = false;

static const char NOT_ESP8266[] PROGMEM = "not an ESP8266 firmware image";
static const char BAD_IMAGE[] PROGMEM = "image size or CRC check failed";
static const char ABORTED[] PROGMEM = "upload interrupted";
static const char NO_FILE[] PROGMEM = "no file received";

static const char NOTHING_CHANGED[] PROGMEM = "nothing changed";
static const char FS_INCOMPLETE[] PROGMEM = "filesystem incomplete, send it again";

static auto readLe32(const uint8_t* data) -> uint32_t {
    return data[0] | (data[1] << 8) | (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

static void uploadProgress(const HTTPUpload& upload) {
    if (upload.contentLength > 0) {
        const uint64_t done = upload.totalSize + upload.currentSize;
        showProgress(std::min<int>(99, done * 100 / upload.contentLength));
    }
}

static void sendResult(const char* failure) {
    if (failure != nullptr) {
        server.send_P(400, PSTR("text/plain"), failure);
    } else {
        server.send(200, F("text/plain"), F("ok"));
    }
}

// ----- filesystem: written in place, the loader does not use it and can always retry -----

static uint32_t fsStart = 0;  // 0 until an image is accepted
static uint32_t fsSize = 0;
static uint32_t fsReceived = 0;
static uint32_t fsCrc = 0;
static uint8_t sector[SECTOR] __attribute__((aligned(4)));

/**
 * @brief Read the layout from the LittleFS superblock, so an image can only go where its firmware expects it
 *
 * @return Error text, or nullptr when fsStart and fsSize are set
 */
static auto checkFilesystem(const HTTPUpload& upload) -> const char* {
    constexpr size_t MAGIC_AT = 8;
    constexpr size_t BLOCK_SIZE_AT = 24;
    constexpr size_t BLOCK_COUNT_AT = 28;
    constexpr size_t HEADER_SIZE = 32;
    constexpr size_t MAX_FORM_OVERHEAD = 1024;

    if (upload.currentSize < HEADER_SIZE || memcmp_P(upload.buf + MAGIC_AT, PSTR("littlefs"), 8) != 0) {
        return PSTR("not a LittleFS image");
    }

    const uint32_t blocks = readLe32(upload.buf + BLOCK_COUNT_AT);

    if (readLe32(upload.buf + BLOCK_SIZE_AT) != FS_BLOCK || blocks > FS_END / FS_BLOCK) {
        return PSTR("unsupported filesystem layout");
    }

    const uint32_t size = blocks * FS_BLOCK;
    const uint32_t start = FS_END - size;

    if (start != 0x100000 && start != 0x200000 && start != 0x300000) {
        return PSTR("unsupported filesystem layout");
    }

    if (ESP.getFlashChipRealSize() < FLASH_4MB) {
        return PSTR("4 MB flash required");
    }

    // The request is a little bigger than the file. Refuse a wrong size here, before anything is erased
    if (upload.contentLength < size || upload.contentLength > size + MAX_FORM_OVERHEAD) {
        return PSTR("file size does not match its layout");
    }

    fsStart = start;
    fsSize = size;

    return nullptr;
}

/**
 * @brief Erase, write and read back one sector
 */
static auto writeSector(uint32_t address) -> bool {
    uint32_t check[64];

    if (!ESP.flashEraseSector(address / SECTOR) ||
        !ESP.flashWrite(address, reinterpret_cast<uint32_t*>(sector), SECTOR)) {
        return false;
    }

    for (uint32_t offset = 0; offset < SECTOR; offset += sizeof(check)) {
        if (!ESP.flashRead(address + offset, check, sizeof(check)) ||
            memcmp(check, sector + offset, sizeof(check)) != 0) {
            return false;
        }
    }

    return true;
}

static void writeFilesystem(const uint8_t* data, size_t length) {
    fsCrc = crc32(data, length, fsCrc);

    while (length > 0) {
        if (fsReceived >= fsSize) {
            error = PSTR("file size does not match its layout");
            return;
        }

        const uint32_t offset = fsReceived % SECTOR;
        const size_t part = std::min<size_t>(length, SECTOR - offset);
        memcpy(sector + offset, data, part);
        fsReceived += part;
        data += part;
        length -= part;

        if (fsReceived % SECTOR == 0 && !writeSector(fsStart + fsReceived - SECTOR)) {
            error = PSTR("flash write failed");
            return;
        }
    }
}

static void failFilesystem() { showFailure(error, fsStart != 0 ? FS_INCOMPLETE : NOTHING_CHANGED); }

static void handleFilesystemUpload() {
    HTTPUpload& upload = server.upload();

    if (upload.status == UPLOAD_FILE_START) {
        error = nullptr;
        uploadOk = false;
        firstChunk = true;
        fsStart = fsSize = fsReceived = 0;
        fsCrc = 0xFFFFFFFF;
        showBusy(PSTR("Filesystem"));
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (firstChunk) {
            firstChunk = false;
            error = checkFilesystem(upload);
        }

        if (error == nullptr) {
            writeFilesystem(upload.buf, upload.currentSize);
            uploadProgress(upload);
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        const String expected = server.header("X-CRC32");

        if (error == nullptr && firstChunk) {
            error = NO_FILE;
        } else if (error == nullptr && fsReceived != fsSize) {
            error = PSTR("file is truncated");
        } else if (error == nullptr && expected.length() > 0 &&
                   strtoul(expected.c_str(), nullptr, 16) != fsCrc) {
            error = PSTR("CRC does not match the file");
        }

        uploadOk = error == nullptr;
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        error = ABORTED;
        uploadOk = false;
        failFilesystem();
    }
}

static void handleFilesystemDone() {
    if (!uploadOk) {
        error = error != nullptr ? error : NO_FILE;
        failFilesystem();
        sendResult(error);
        return;
    }

    uploadOk = false;
    showProgress(100);
    lcdFill(0, 40, LCD_SIZE, 24, BLACK);
    lcdText(44, 2, GREEN, PSTR("Filesystem ok"));
    lcdFill(0, 180, LCD_SIZE, 24, BLACK);
    lcdText(186, 1, GREY, PSTR("now send the firmware"));
    sendResult(nullptr);
}

// ----- firmware: staged in free flash, checked, then copied over the loader by the boot loader -----

static uint32_t appReceived = 0;
static uint32_t appSize = 0;
static uint32_t appCrc = 0;
static uint32_t appRoom = 0;
static uint8_t appFields[APP_FIELDS_END - APP_FIELDS];
static uint8_t appMode = 0;

/**
 * @brief Close the updater and make sure that no copy is scheduled
 */
static void cancelFirmware() {
    Update.end();
    eboot_command_clear();
}

/**
 * @brief Check the first bytes, before anything is written
 *
 * A .bin.gz is refused: the updater does not verify it and the boot loader would unpack a damaged file over the loader
 */
static auto checkFirmwareStart(const uint8_t* data, size_t length) -> const char* {
    constexpr uint32_t ENTRY_MASK = 0xFFFF0000;
    constexpr uint32_t ENTRY_ESP8266 = 0x40100000;

    if (length > 0 && data[0] == GZIP_MAGIC) {
        return PSTR(".gz not accepted, send the .bin");
    }

    if (length < 8 || data[0] != ESP_MAGIC || (readLe32(data + 4) & ENTRY_MASK) != ENTRY_ESP8266) {
        return NOT_ESP8266;
    }

    return nullptr;
}

/**
 * @brief Follow the image size and CRC that elf2bin stores in every image
 */
static auto checkFirmware(const uint8_t* data, size_t length) -> const char* {
    for (size_t i = 0; i < length; i++, appReceived++) {
        uint8_t value = data[i];

        if (appReceived == APP_MODE) {
            appMode = value;
        }

        if (appReceived == APP_OFFSET && value != ESP_MAGIC) {
            return NOT_ESP8266;
        }

        if (appReceived >= APP_FIELDS && appReceived < APP_FIELDS_END) {
            appFields[appReceived - APP_FIELDS] = value;
            value = 0;  // the CRC is computed with these bytes cleared
        }

        appCrc = crc32(&value, 1, appCrc);

        if (appReceived == APP_FIELDS_END - 1) {
            appSize = readLe32(appFields);

            if (appSize < APP_FIELDS_END || appSize > appRoom) {
                return BAD_IMAGE;
            }
        }

        if (appSize != 0 && appReceived >= appSize) {
            return BAD_IMAGE;
        }
    }

    return nullptr;
}

/**
 * @brief Read the staged image back from the flash and check its CRC again
 *
 * Neither the updater nor the boot loader does it, and a bad copy over the loader needs UART
 */
static auto checkStaged() -> bool {
    eboot_command command;

    if (eboot_command_read(&command) != 0 || command.action != ACTION_COPY_RAW || command.args[2] != appSize) {
        return false;
    }

    uint32_t crc = 0xFFFFFFFF;

    for (uint32_t offset = 0; offset < appSize; offset += SECTOR) {
        if (!ESP.flashRead(command.args[0] + offset, reinterpret_cast<uint32_t*>(sector), SECTOR)) {
            return false;
        }

        if (offset == 0) {
            if (sector[APP_MODE] != static_cast<uint8_t>(ESP.getFlashChipMode())) {
                return false;
            }

            sector[APP_MODE] = appMode;
        } else if (offset == APP_OFFSET) {
            if (memcmp(sector + APP_FIELDS - APP_OFFSET, appFields, sizeof(appFields)) != 0) {
                return false;
            }

            memset(sector + APP_FIELDS - APP_OFFSET, 0, sizeof(appFields));
        }

        crc = crc32(sector, std::min(SECTOR, appSize - offset), crc);
        yield();
    }

    return crc == readLe32(appFields + 4);
}

static void handleFirmwareUpload() {
    HTTPUpload& upload = server.upload();

    if (upload.status == UPLOAD_FILE_START) {
        error = nullptr;
        uploadOk = false;
        firstChunk = true;
        appReceived = appSize = 0;
        appCrc = 0xFFFFFFFF;

        if (Update.isRunning()) {
            cancelFirmware();
        }

        showBusy(PSTR("Firmware"));
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (firstChunk) {
            firstChunk = false;
            error = checkFirmwareStart(upload.buf, upload.currentSize);

            if (error == nullptr) {
                // The updater stages at the end of the room, so ask only for what the request needs. The boot loader
                // restarts an unfinished copy after a reset, which is safe while the copy does not reach its source
                appRoom = std::min<uint32_t>(ESP.getFreeSketchSpace(), upload.contentLength);

                if (!Update.begin(appRoom, U_FLASH)) {
                    error = PSTR("updater could not start");
                }
            }
        }

        if (error != nullptr) {
            return;
        }

        error = checkFirmware(upload.buf, upload.currentSize);

        if (error == nullptr && Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            error = PSTR("flash write failed");
        }

        if (error != nullptr) {
            cancelFirmware();
            return;
        }

        uploadProgress(upload);
    } else if (upload.status == UPLOAD_FILE_END) {
        if (error != nullptr || firstChunk) {
            return;
        }

        if (appReceived < APP_FIELDS_END || appReceived < appSize) {
            error = PSTR("file is truncated");
        } else if (appCrc != readLe32(appFields + 4)) {
            error = BAD_IMAGE;
        }

        if (error != nullptr) {
            cancelFirmware();
        } else if (!Update.end(true)) {
            eboot_command_clear();
            error = PSTR("updater refused the image");
        } else if (!checkStaged()) {
            eboot_command_clear();
            error = PSTR("flash read back failed");
        } else {
            uploadOk = true;
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        cancelFirmware();
        error = ABORTED;
        uploadOk = false;
        showFailure(error, NOTHING_CHANGED);
    }
}

static void handleFirmwareDone() {
    if (!uploadOk) {
        error = error != nullptr ? error : NO_FILE;
        showFailure(error, NOTHING_CHANGED);
        sendResult(error);
        return;
    }

    showProgress(100);
    lcdFill(0, 40, LCD_SIZE, 24, BLACK);
    lcdText(44, 2, GREEN, PSTR("Installing"));
    lcdText(212, 1, GREY, PSTR("until the new firmware starts"));
    server.client().setNoDelay(true);
    sendResult(nullptr);
    delay(100);
    server.client().stop();
    ESP.restart();
}

// ---------- page ----------

static const char PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>GeekMagic Loader</title><style>
body{font:16px system-ui,sans-serif;background:#13171f;color:#e0e3e7;max-width:440px;margin:auto;padding:20px}
input,button{width:100%;box-sizing:border-box;padding:12px;margin:6px 0 18px;border-radius:6px;border:1px solid #3a4150;
background:#1c212c;color:inherit;font:inherit}button{background:#0172ad;border:0;font-weight:700}
button:disabled{opacity:.5}progress{width:100%;accent-color:#01aaff}small{color:#9aa3b2}
</style></head><body><h1>GeekMagic Loader</h1>
<form><label>Firmware (.bin)<input type="file" name="fw" accept=".bin"></label>
<label>Filesystem (LittleFS .bin)<input type="file" name="fs" accept=".bin"></label>
<button>Install</button></form><progress max="100" value="0" hidden></progress><p role="status"></p>
<small>Send both when switching to a firmware that needs its own filesystem. It is written first and replaces the files
on the device. Do not unplug the device until the new firmware starts.</small>
<script>
const $=s=>document.querySelector(s),f=$("form"),b=$("button"),p=$("progress"),m=$("p"),table=[];
for(let i=0;i<256;i++){let c=i<<24;for(let k=0;k<8;k++)c=c&0x80000000?c<<1^0x04c11db7:c<<1;table[i]=c}
const crc=d=>{let c=-1;for(const v of d)c=c<<8^table[(c>>>24^v)&255];return(c>>>0).toString(16)};
const send=(url,file,sum)=>new Promise((ok,fail)=>{const x=new XMLHttpRequest(),d=new FormData();d.append("file",file);
x.upload.onprogress=e=>p.value=e.loaded*100/e.total;x.onload=()=>x.status==200?ok():fail(x.responseText);
x.onerror=()=>fail("connection lost");x.open("POST",url);if(sum)x.setRequestHeader("X-CRC32",sum);x.send(d)});
f.onsubmit=async e=>{e.preventDefault();const fw=f.fw.files[0],fs=f.fs.files[0];
if(!fw&&!fs){m.textContent="Choose at least one file.";return}
b.disabled=true;p.hidden=false;try{
if(fs){m.textContent="Writing the filesystem...";await send("/fs",fs,crc(new Uint8Array(await fs.arrayBuffer())))}
if(fw){m.textContent="Sending the firmware...";await send("/update",fw)}
m.textContent=fw?"Done. The device is installing the new firmware, do not unplug it.":"Filesystem written. Now send the firmware."
}catch(r){m.textContent="Failed: "+r}b.disabled=false}
</script></body></html>)HTML";

static void sendPage() { server.send_P(200, PSTR("text/html"), PAGE); }

void setup() {
    Serial.begin(115200);
    Serial.println(F("\nGeekMagic Loader"));
    lcdBegin();

    WiFi.persistent(false);  // keep the WiFi settings of the installed firmwares
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID);
    showHome();

    server.collectHeaders("X-CRC32");
    server.on(F("/"), HTTP_GET, sendPage);
    server.on(F("/fs"), HTTP_POST, handleFilesystemDone, handleFilesystemUpload);
    server.on(F("/update"), HTTP_POST, handleFirmwareDone, handleFirmwareUpload);
    server.begin();
}

void loop() {
    server.handleClient();
    yield();
}
