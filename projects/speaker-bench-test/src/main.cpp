// TEMPORARY standalone MAX98357A bench test -- NOT Sunny firmware.
//
// Minimal independent playback path:
//   PC (serial) -> PSRAM -> I2S TX (16-bit) -> MAX98357A -> speaker
//
// No microphone. No shared full-duplex bus. No LEDs/motor/UI/UART link.
// Nothing here is copied from Sunny's SharedI2S.cpp/SpeakerTest.cpp -- this
// is deliberately a second, independent implementation so it inherits none
// of that code's assumptions (notably: Sunny runs 32-bit slots because the
// INMP441 mic shares the bus; with no mic here, plain 16-bit slots are the
// simpler and more standard MAX98357A configuration, so that's what this
// uses).
//
// Serial commands: load <bytes> | play | loop | stop | volume <pct> | status

#include <Arduino.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>

// ---------------------------------------------------------------------------
// Pins -- match the ACTUAL physical breadboard wiring (updated to the wiring
// as built, not the originally-proposed 5/6/7). All three clear the SPI
// flash/octal-PSRAM range (26-37) this N16R8-class module reserves, USB
// (19/20), and UART0 (43/44).
//
// GPIO40/41/42 are the ESP32-S3's JTAG pins (MTDO/MTDI/MTMS) but are
// ordinary GPIOs when JTAG is unused. None is a strapping pin (0/3/45/46),
// none is USB (19/20) or UART0 (43/44). Safe for I2S TX.
// ---------------------------------------------------------------------------
constexpr int PIN_BCLK = 42;
constexpr int PIN_LRC = 41;   // WS / LRCLK
constexpr int PIN_DOUT = 40;  // -> MAX98357A DIN

constexpr int SAMPLE_RATE = 16000;
constexpr i2s_port_t PORT = I2S_NUM_0;
constexpr size_t MAX_CLIP_BYTES = 4u * 1024u * 1024u;
constexpr int CHUNK_FRAMES = 256;

int16_t *clipBuffer = nullptr;
size_t clipSampleCount = 0;
size_t targetBytes = 0;
size_t receivedBytes = 0;
bool receiving = false;
bool loaded = false;

bool playing = false;
bool looping = false;
size_t playIndex = 0;
float volume = 0.70f;  // matches Sunny's ~70% reference listening level

char lineBuf[64];
size_t lineLen = 0;

static void initI2S() {
  // Simplest datasheet-correct MAX98357A setup: standard I2S ("Philips")
  // framing, 16-bit slots, stereo frame. The amp's SD_MODE is strapped to
  // 3.3V (LEFT channel), and both slots carry the identical mono sample
  // below, so the selected channel always receives real audio.
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = SAMPLE_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 8;
  cfg.dma_buf_len = 256;
  cfg.use_apll = false;
  cfg.tx_desc_auto_clear = true;
  cfg.fixed_mclk = 0;

  esp_err_t err = i2s_driver_install(PORT, &cfg, 0, NULL);
  if (err != ESP_OK) {
    Serial.printf("[I2S] driver install FAILED err=%d\n", (int)err);
    return;
  }

  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = PIN_BCLK;
  pins.ws_io_num = PIN_LRC;
  pins.data_out_num = PIN_DOUT;
  pins.data_in_num = I2S_PIN_NO_CHANGE;  // TX only -- no microphone in this test

  err = i2s_set_pin(PORT, &pins);
  if (err != ESP_OK) {
    Serial.printf("[I2S] set_pin FAILED err=%d\n", (int)err);
    return;
  }
  i2s_zero_dma_buffer(PORT);
  Serial.printf("[I2S] ready: %dHz 16-bit stereo STAND_I2S | BCLK=%d WS=%d DOUT=%d\n", SAMPLE_RATE, PIN_BCLK, PIN_LRC,
                PIN_DOUT);
}

static void feedI2S() {
  if (!playing || !loaded) return;

  int16_t frames[CHUNK_FRAMES * 2];  // interleaved L,R
  int n = 0;
  while (n < CHUNK_FRAMES) {
    if (playIndex >= clipSampleCount) {
      if (looping) {
        playIndex = 0;
        Serial.println(F("[PLAY] loop"));
      } else {
        break;
      }
    }
    int32_t s = (int32_t)(clipBuffer[playIndex++] * volume);
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    frames[2 * n] = (int16_t)s;      // LEFT  (the slot SD_MODE=3.3V selects)
    frames[2 * n + 1] = (int16_t)s;  // RIGHT (identical -- mono duplicated)
    n++;
  }

  if (n > 0) {
    size_t written = 0;
    // Bounded wait, never portMAX_DELAY -- a stalled write must not hang
    // the command console.
    i2s_write(PORT, frames, (size_t)n * 2 * sizeof(int16_t), &written, pdMS_TO_TICKS(20));
  }

  if (playIndex >= clipSampleCount && !looping) {
    playing = false;
    i2s_zero_dma_buffer(PORT);
    Serial.println(F("[PLAY] complete"));
  }
}

static void startPlayback(bool loop) {
  if (!loaded) {
    Serial.println(F("[PLAY] refused -- nothing loaded ('load <bytes>' first)"));
    return;
  }
  playIndex = 0;
  looping = loop;
  playing = true;
  Serial.printf("[PLAY] %s (%.2fs, volume=%.0f%%)\n", loop ? "looping" : "once",
                (double)clipSampleCount / SAMPLE_RATE, (double)(volume * 100.0f));
}

static void stopPlayback() {
  playing = false;
  looping = false;
  i2s_zero_dma_buffer(PORT);
  Serial.println(F("[PLAY] stopped"));
}

static void handleCommand(const char *cmd) {
  if (strncasecmp(cmd, "load ", 5) == 0) {
    long n = strtol(cmd + 5, nullptr, 10);
    if (n <= 0 || (size_t)n > MAX_CLIP_BYTES) {
      Serial.printf("[LOAD] refused -- %ld out of range (1..%u)\n", n, (unsigned)MAX_CLIP_BYTES);
      return;
    }
    // This particular spare board reports NO PSRAM (verified at boot:
    // "PSRAM chip not found", ESP.getPsramSize()==0), so a PSRAM-only
    // allocation would always fail here. Try PSRAM first anyway (harmless,
    // and correct on a board that does have it), then fall back to internal
    // SRAM -- which is why the practical clip length on this board is
    // seconds, not the full 90s song.
    if (clipBuffer) {
      free(clipBuffer);
      clipBuffer = nullptr;
    }
    clipBuffer = (int16_t *)heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM);
    if (clipBuffer) {
      Serial.printf("[LOAD] PSRAM allocated: %ld bytes\n", n);
    } else {
      clipBuffer = (int16_t *)malloc((size_t)n);
      if (!clipBuffer) {
        Serial.printf("[LOAD] allocation FAILED for %ld bytes (largest free internal block: %u)\n", n,
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return;
      }
      Serial.printf("[LOAD] internal SRAM allocated: %ld bytes (no PSRAM on this board)\n", n);
    }
    stopPlayback();
    targetBytes = (size_t)n;
    receivedBytes = 0;
    loaded = false;
    receiving = true;
    Serial.println(F("READY"));
  } else if (strcasecmp(cmd, "play") == 0) {
    startPlayback(false);
  } else if (strcasecmp(cmd, "loop") == 0) {
    startPlayback(true);
  } else if (strcasecmp(cmd, "stop") == 0) {
    stopPlayback();
  } else if (strncasecmp(cmd, "volume ", 7) == 0) {
    long pct = strtol(cmd + 7, nullptr, 10);
    if (pct < 0 || pct > 100) {
      Serial.println(F("[VOL] refused -- use 0..100"));
      return;
    }
    volume = (float)pct / 100.0f;
    Serial.printf("[VOL] %ld%%\n", pct);
  } else if (strcasecmp(cmd, "status") == 0) {
    Serial.printf("[STATUS] loaded=%d bytes=%u (%.2fs) playing=%d looping=%d volume=%.0f%% receiving=%d\n", loaded ? 1 : 0,
                  (unsigned)(clipSampleCount * 2), (double)clipSampleCount / SAMPLE_RATE, playing ? 1 : 0,
                  looping ? 1 : 0, (double)(volume * 100.0f), receiving ? 1 : 0);
    if (receiving) Serial.printf("[STATUS] receiving %u / %u bytes\n", (unsigned)receivedBytes, (unsigned)targetBytes);
  } else if (*cmd) {
    Serial.printf("[CMD] unknown '%s' -- try: load <bytes>|play|loop|stop|volume <pct>|status\n", cmd);
  }
}

static void pollSerial() {
  while (Serial.available() > 0) {
    int c = Serial.read();

    // Binary transfer takes priority: raw PCM must never be parsed as
    // command text (a data byte equal to '\n' would otherwise split it).
    if (receiving) {
      ((uint8_t *)clipBuffer)[receivedBytes++] = (uint8_t)c;
      if (receivedBytes >= targetBytes) {
        receiving = false;
        loaded = true;
        clipSampleCount = targetBytes / 2;
        int16_t peak = 0;
        for (size_t i = 0; i < clipSampleCount; i++) {
          int16_t a = clipBuffer[i] < 0 ? (int16_t)-clipBuffer[i] : clipBuffer[i];
          if (a > peak) peak = a;
        }
        Serial.printf("[LOAD] complete: %u bytes (%.2fs) peak=%d\n", (unsigned)targetBytes,
                      (double)clipSampleCount / SAMPLE_RATE, peak);
      }
      continue;
    }

    if (c == '\r') continue;
    if (c == '\n') {
      lineBuf[lineLen] = '\0';
      if (lineLen > 0) handleCommand(lineBuf);
      lineLen = 0;
      continue;
    }
    if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = (char)c;
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println(F("[SYSTEM] Standalone MAX98357A bench test starting"));
  Serial.printf("[SYSTEM] PSRAM total=%u free=%u\n", (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreePsram());
  initI2S();
  Serial.println(F("[SYSTEM] commands: load <bytes> | play | loop | stop | volume <pct> | status"));
}

void loop() {
  pollSerial();
  feedI2S();
}
