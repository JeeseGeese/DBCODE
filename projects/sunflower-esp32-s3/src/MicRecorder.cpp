#include "MicRecorder.h"

#include <Arduino.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>

#include "Config.h"
#include "SharedI2S.h"
#include "SpeakerTest.h"

namespace {
constexpr size_t RECORD_CAPACITY_SAMPLES = (size_t)I2S_SAMPLE_RATE * MIC_RECORD_MAX_SECONDS;
// Legacy blocking 'recordtest' keeps its original fixed length; it now simply
// fills the first 5s of the shared buffer rather than owning one of its own.
constexpr uint32_t LEGACY_RECORD_SECONDS = 5;
constexpr size_t LEGACY_RECORD_SAMPLES = (size_t)I2S_SAMPLE_RATE * LEGACY_RECORD_SECONDS;

// rawBuffer is the pristine capture -- never modified after a capture ends, so
// repeated gain A/B playback never re-records and never compounds rounding
// from a previous gain pass. scratchBuffer holds a freshly gain-scaled copy
// and is allocated LAZILY: at gain 1.0 (the overwhelmingly common case) the
// raw buffer is played directly and this second 960KB allocation never
// happens at all.
int16_t *rawBuffer = nullptr;
int16_t *scratchBuffer = nullptr;
size_t recordedCount = 0;
bool haveRecording = false;
bool recording = false;
unsigned long recordStartMs = 0;

// Accumulated during capture rather than rescanned afterwards, because the
// 24-bit range/saturation figures are only observable BEFORE the >>8
// truncation to 16-bit -- they cannot be recovered from rawBuffer later.
struct CaptureStats {
  int32_t rawMin;
  int32_t rawMax;
  int64_t sumSquares;
  uint32_t saturatedCount;
  int16_t peak16;
};
CaptureStats stats;

void resetStats() { stats = CaptureStats{0, 0, 0, 0, 0}; }

bool ensureRawBuffer() {
  if (rawBuffer) return true;
  rawBuffer = (int16_t *)heap_caps_malloc(RECORD_CAPACITY_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  if (!rawBuffer) {
    Serial.println(F("[MICREC] PSRAM allocation FAILED"));
    return false;
  }
  Serial.printf("[MICREC] PSRAM allocated: %u bytes (%us capacity)\n",
                (unsigned)(RECORD_CAPACITY_SAMPLES * sizeof(int16_t)), (unsigned)MIC_RECORD_MAX_SECONDS);
  return true;
}

// Extracts mono 16-bit PCM from one i2s_read() burst. Identical extraction to
// AudioAnalyzer.cpp's captureSamples() -- same shared port, same slot index,
// same 24-bit left-justified INMP441 convention -- so a recording and the live
// Audio Reactive path always agree about what the microphone said.
// Returns the number of samples appended (0 once the buffer is full).
size_t appendFrames(const int32_t *sampleBuf, size_t bytesRead, size_t limitSamples) {
  size_t frames = (bytesRead / sizeof(int32_t)) / 2;
  size_t appended = 0;
  for (size_t i = 0; i < frames && recordedCount < limitSamples; i++) {
    // RAW mic stream: no DC correction, no Mic Sensitivity gain, no
    // AudioFeatures smoothing -- only the truncation needed to fit 16-bit PCM.
    int32_t s24 = sampleBuf[2 * i + MIC_I2S_SLOT_INDEX] >> 8;
    int32_t s24abs = (s24 < 0) ? -s24 : s24;
    if (s24 < stats.rawMin) stats.rawMin = s24;
    if (s24 > stats.rawMax) stats.rawMax = s24;
    if (s24abs >= MIC_SATURATION_THRESHOLD) stats.saturatedCount++;

    int32_t s16 = s24 >> 8;  // 24-bit -> 16-bit: keep the most significant 16 bits
    if (s16 > 32767) s16 = 32767;
    if (s16 < -32768) s16 = -32768;
    int16_t sample = (int16_t)s16;
    rawBuffer[recordedCount++] = sample;
    appended++;

    int16_t a = (sample < 0) ? (int16_t)(-sample) : sample;
    if (a > stats.peak16) stats.peak16 = a;
    stats.sumSquares += (int64_t)((int32_t)sample * (int32_t)sample);
  }
  return appended;
}

void printCaptureReport(const char *how) {
  float rms = recordedCount ? sqrtf((float)stats.sumSquares / (float)recordedCount) : 0.0f;
  Serial.printf("[MICREC] %s: %u samples (%u bytes), duration=%.2fs\n", how, (unsigned)recordedCount,
                (unsigned)(recordedCount * sizeof(int16_t)), (double)recordedCount / (double)I2S_SAMPLE_RATE);
  Serial.printf("[MICREC] raw peak(16-bit)=%d rms=%.1f  raw24 range=[%ld,%ld] saturated24bitSamples=%u\n",
                stats.peak16, (double)rms, (long)stats.rawMin, (long)stats.rawMax, (unsigned)stats.saturatedCount);
  if (stats.saturatedCount > 0) {
    Serial.println(F("[MICREC] WARNING: saturation detected in raw capture -- speak more quietly or move back"));
  }
  if (recordedCount == 0) {
    Serial.println(F("[MICREC] WARNING: zero samples captured -- check mic wiring/init"));
  }
}
}  // namespace

bool isMicRecordingActive() { return recording; }

uint32_t micRecordedSeconds() { return (uint32_t)(recordedCount / I2S_SAMPLE_RATE); }
bool micHaveRecording() { return haveRecording; }

bool startMicRecording() {
  if (recording) {
    Serial.println(F("[MICREC] Already recording -- 'record stop' to finish"));
    return false;
  }
  // V1 is strictly sequential. Recording while the speaker plays would put the
  // mic in front of its own output, and is deliberately out of scope until the
  // simple path is physically validated.
  if (getSpeakerPlaybackState() == SpeakerPlaybackState::PLAYING) {
    Serial.println(F("[MICREC] Refused -- speaker is playing ('speaker stop' first)"));
    return false;
  }
  if (!ensureRawBuffer()) return false;

  recordedCount = 0;
  haveRecording = false;
  resetStats();
  recordStartMs = millis();
  // Set LAST: the moment this is true, main.cpp stops servicing
  // updateAudioAnalyzer() and this module owns the mic exclusively.
  recording = true;

  Serial.printf("[MICREC] Recording -- speak now. Max %us, 'record stop' to finish.\n",
                (unsigned)MIC_RECORD_MAX_SECONDS);
  Serial.println(F("[MICREC] (Audio Reactive is suspended while recording and resumes on stop)"));
  return true;
}

bool stopMicRecording() {
  if (!recording) {
    Serial.println(F("[MICREC] Not recording"));
    return false;
  }
  recording = false;  // releases mic ownership; AudioAnalyzer resumes next loop()
  haveRecording = recordedCount > 0;
  printCaptureReport("Captured");
  if (haveRecording) Serial.println(F("[MICREC] 'record play' to hear it"));
  return haveRecording;
}

void updateMicRecorder(unsigned long nowMs) {
  (void)nowMs;
  if (!recording) return;

  int32_t sampleBuf[256];  // 1024 bytes = 128 frames (2 int32 words per frame)
  for (int read = 0; read < MIC_RECORD_MAX_READS_PER_LOOP; read++) {
    if (recordedCount >= RECORD_CAPACITY_SAMPLES) break;
    size_t bytesRead = 0;
    // Short bounded wait on the first read only, then pure polls. See
    // MIC_RECORD_FIRST_READ_TIMEOUT_MS in Config.h for why the first read
    // cannot simply use 0 ticks.
    TickType_t wait = (read == 0) ? pdMS_TO_TICKS(MIC_RECORD_FIRST_READ_TIMEOUT_MS) : 0;
    esp_err_t err = i2s_read(I2S_PORT, sampleBuf, sizeof(sampleBuf), &bytesRead, wait);
    if (err != ESP_OK || bytesRead == 0) break;  // ring drained for now
    appendFrames(sampleBuf, bytesRead, RECORD_CAPACITY_SAMPLES);
  }

  if (recordedCount >= RECORD_CAPACITY_SAMPLES) {
    Serial.printf("[MICREC] Buffer full at %us -- auto-stopping\n", (unsigned)MIC_RECORD_MAX_SECONDS);
    recording = false;
    haveRecording = recordedCount > 0;
    printCaptureReport("Captured");
    if (haveRecording) Serial.println(F("[MICREC] 'record play' to hear it"));
  }
}

void printMicRecorderStatus() {
  if (recording) {
    Serial.printf("[MICREC] state=recording  %.2fs captured (%.2fs remaining), elapsedWallClock=%.2fs\n",
                  (double)recordedCount / (double)I2S_SAMPLE_RATE,
                  (double)(RECORD_CAPACITY_SAMPLES - recordedCount) / (double)I2S_SAMPLE_RATE,
                  (double)(millis() - recordStartMs) / 1000.0);
    return;
  }
  if (haveRecording) {
    Serial.printf("[MICREC] state=idle  recorded=%.2fs (%u samples, %u bytes) peak=%d\n",
                  (double)recordedCount / (double)I2S_SAMPLE_RATE, (unsigned)recordedCount,
                  (unsigned)(recordedCount * sizeof(int16_t)), stats.peak16);
    return;
  }
  Serial.printf("[MICREC] state=idle  nothing recorded yet (capacity %us)\n", (unsigned)MIC_RECORD_MAX_SECONDS);
}

bool startMicRecordPlayback(float gain) {
  if (recording) {
    Serial.println(F("[MICREC] Refused -- still recording ('record stop' first)"));
    return false;
  }
  if (!haveRecording || !rawBuffer || recordedCount == 0) {
    Serial.println(F("[MICREC] Refused -- nothing recorded yet ('record start' first)"));
    return false;
  }
  if (gain <= 0.0f) gain = 1.0f;

  // Gain 1.0 plays the pristine buffer directly -- no copy, and the 960KB
  // scratch allocation never happens unless a different gain is asked for.
  if (gain == 1.0f) {
    float rms = sqrtf((float)stats.sumSquares / (float)recordedCount);
    Serial.printf("[MICREC] Playback gain=1.00x (raw) -> peak=%d rms=%.1f\n", stats.peak16, (double)rms);
    return startSpeakerPlayBuffer(rawBuffer, recordedCount, "captured recording");
  }

  if (!scratchBuffer) {
    scratchBuffer = (int16_t *)heap_caps_malloc(RECORD_CAPACITY_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!scratchBuffer) {
      Serial.println(F("[MICREC] PSRAM allocation FAILED for gain scratch -- playing at 1.00x instead"));
      return startSpeakerPlayBuffer(rawBuffer, recordedCount, "captured recording");
    }
    Serial.printf("[MICREC] PSRAM allocated: %u bytes (gain scratch)\n",
                  (unsigned)(RECORD_CAPACITY_SAMPLES * sizeof(int16_t)));
  }

  // Always scales from the pristine rawBuffer, never from a previously scaled
  // version -- so repeated gain A/B calls never compound rounding.
  int64_t sumSquares = 0;
  int16_t peak = 0;
  for (size_t i = 0; i < recordedCount; i++) {
    int32_t v = (int32_t)((float)rawBuffer[i] * gain);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    scratchBuffer[i] = (int16_t)v;
    int16_t a = (scratchBuffer[i] < 0) ? (int16_t)(-scratchBuffer[i]) : scratchBuffer[i];
    if (a > peak) peak = a;
    sumSquares += (int64_t)((int32_t)scratchBuffer[i] * (int32_t)scratchBuffer[i]);
  }
  float rms = sqrtf((float)sumSquares / (float)recordedCount);
  Serial.printf("[MICREC] Playback gain=%.2fx -> peak=%d rms=%.1f\n", (double)gain, peak, (double)rms);

  char label[48];
  snprintf(label, sizeof(label), "captured recording (gain=%.2fx)", (double)gain);
  return startSpeakerPlayBuffer(scratchBuffer, recordedCount, label);
}

bool startMicRecordTest() {
  if (recording) {
    Serial.println(F("[MICREC] Refused -- 'record start' capture in progress"));
    return false;
  }
  if (!ensureRawBuffer()) return false;

  Serial.println(F("[MICREC] Recording ~5s (blocking legacy path) -- speak now..."));
  recordedCount = 0;
  haveRecording = false;
  resetStats();

  int32_t sampleBuf[256];
  unsigned long start = millis();
  // Hard timeout slightly beyond the nominal length so a stalled I2S read can
  // never hang this command indefinitely -- same "never block forever"
  // discipline as every other diagnostic in this codebase.
  unsigned long deadline = start + LEGACY_RECORD_SECONDS * 1000UL + 1000UL;

  while (recordedCount < LEGACY_RECORD_SAMPLES && millis() < deadline) {
    size_t bytesRead = 0;
    esp_err_t err = i2s_read(I2S_PORT, sampleBuf, sizeof(sampleBuf), &bytesRead, pdMS_TO_TICKS(20));
    if (err != ESP_OK || bytesRead == 0) continue;
    appendFrames(sampleBuf, bytesRead, LEGACY_RECORD_SAMPLES);
  }

  haveRecording = recordedCount > 0;
  printCaptureReport("Captured");
  return haveRecording;
}
