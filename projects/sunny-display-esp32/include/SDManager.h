#pragma once

#include <Arduino.h>  // String (serial transfer API below)

// SD HARDWARE layer (V1.2.3 bring-up, user-approved SPI reallocation).
// Sole owner of the microSD card's SPI bus and filesystem mount. The card
// gets the freed hardware VSPI host on the board's own SD pins (CS 5,
// SCLK 18, MISO 19, MOSI 23 -- VSPI's native IOMUX pins; CONFIRMED against
// the official LCDWIKI schematic, see Config.h / docs/DISPLAY_HARDWARE.md).
// The panel now runs on HSPI and touch on LovyanGFX software SPI to make
// this possible -- see LGFXDevice.h. No card-detect pin exists in the
// recovered schematic documentation; mount failure is the detection.
//
// Never formats the card. Conservative bring-up frequency (10MHz, falling
// back to 4MHz) -- reliability first; benchmark tuning comes later.

// Mounts the card and logs [SD] type/capacity/used/free. Call once after
// display/touch init. Returns true if mounted.
bool initSDManager();

bool isSDReady();

// One guarded validation pass (safe to call every boot):
// - /sunny_test/hello.txt write -> reopen -> read -> verify ("Sunny SD
//   test OK"); skips the rewrite once a previous boot's file already
//   verifies, so the card isn't rewritten every boot after validation.
// - creates the future Sunny asset directory tree (/sunny/ui,
//   /sunny/animations/<state>..., /sunny/boot) -- directories only, no
//   assets are copied yet.
void runSDValidation();

// V1.2.4 additions:
// True if the file exists on the mounted card (VFS path, e.g.
// "/sunny/animations/headbang/f01.bin").
bool sdFileExists(const char *path);

// Serial file-transfer service (development provisioning): lets the host
// push asset files onto the in-device microSD over the USB serial link.
// Protocol (115200 baud):  host sends "SFX PUT <path> <size>\n", firmware
// replies "SFX READY", host streams <size> raw bytes, firmware writes
// them to <path> and replies "SFX OK <n>" (or "SFX ERR <reason>").
// The caller (main loop) reads serial lines and passes them here;
// returns true if the line was an SFX transfer request it handled.
bool handleSerialFileTransferLine(const String &line);
