// Controlled fatal handling for LVGL assertions.
// LVGL's default LV_ASSERT_HANDLER is `while(1);`, which left Sunny permanently
// frozen (incidents #1-#5: no watchdog, no panic, no reset -- a semaphore-free
// spin inside lv_refr_now() with the Arduino loopTask not TWDT-subscribed).
// An assertion may mean an LVGL invariant is already violated, so we do NOT
// continue or skip the draw -- we reboot deliberately.
// esp_rom_printf writes straight to the ROM UART driver, so it is safe here
// (no Arduino/C++ stack, no malloc) and this header stays valid C for lv_conf.h.
#pragma once
#include "esp_system.h"
#include "esp_rom_sys.h"

static inline void sunny_lv_assert_fatal(void) {
  esp_rom_printf("\n[FATAL] LVGL assert -- controlled restart (was: permanent while(1) wedge)\n");
  esp_rom_delay_us(150000);  // let the UART FIFO drain the message + LVGL's error line
  esp_restart();
}
