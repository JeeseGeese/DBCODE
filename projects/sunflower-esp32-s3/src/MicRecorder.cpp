#include "MicRecorder.h"

#include <Arduino.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <math.h>

#include "Config.h"
#include "SharedI2S.h"
#include "SpeakerTest.h"

namespace {
constexpr uint32_t RECORD_SECONDS = 5;
constexpr size_t RECORD_SAMPLE_COUNT = (size_t)I2S_SAMPLE_RATE * RECORD_SECONDS;  // 80000 -- ~160KB at 16-bit

// rawBuffer is the pristine capture -- never modified after recordtest, so
// repeated gain A/B playback never re-records and never compounds rounding
// from a previous gain pass. scratchBuffer holds a freshly gain-scaled copy,
// rebuilt immediately before each playback. Both PSRAM-backed (first PSRAM
// use in this codebase).
int16_t *rawBuffer = nullptr;
int16_t *scratchBuffer = nullptr;
size_t recordedCount = 0;
bool haveRecording = false;
}  // namespace

bool startMicRecordTest() {
  if (!rawBuffer) {
    rawBuffer = (int16_t *)heap_caps_malloc(RECORD_SAMPLE_COUNT * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    scratchBuffer = (int16_t *)heap_caps_malloc(RECORD_SAMPLE_COUNT * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!rawBuffer || !scratchBuffer) {
      Serial.println(F("[MICREC] PSRAM allocation FAILED"));
      return false;
    }
    Serial.printf("[MICREC] PSRAM allocated: %u bytes (raw) + %u bytes (gain scratch)\n",
                  (unsigned)(RECORD_SAMPLE_COUNT * sizeof(int16_t)), (unsigned)(RECORD_SAMPLE_COUNT * sizeof(int16_t)));
  }

  Serial.println(F("[MICREC] Recording ~5s -- speak now..."));
  recordedCount = 0;
  haveRecording = false;

  // Same 256-int32-word buffer shape and MIC_I2S_SLOT_INDEX extraction as
  // AudioAnalyzer.cpp's captureSamples()/runMicQuickCheck() -- reads the
  // SAME shared I2S port, no second driver, no reconfiguration.
  int32_t sampleBuf[256];
  int32_t rawMin = 0, rawMax = 0;
  int64_t sumSquares = 0;
  uint32_t saturatedCount = 0;
  unsigned long start = millis();
  // Hard timeout slightly beyond RECORD_SECONDS so a stalled I2S read can
  // never hang this command indefinitely -- same "never block forever"
  // discipline as every other diagnostic in this codebase.
  unsigned long deadline = start + RECORD_SECONDS * 1000UL + 1000UL;

  while (recordedCount < RECORD_SAMPLE_COUNT && millis() < deadline) {
    size_t bytesRead = 0;
    esp_err_t err = i2s_read(I2S_PORT, sampleBuf, sizeof(sampleBuf), &bytesRead, pdMS_TO_TICKS(20));
    if (err != ESP_OK || bytesRead == 0) continue;
    int frames = (int)(bytesRead / sizeof(int32_t)) / 2;
    for (int i = 0; i < frames && recordedCount < RECORD_SAMPLE_COUNT; i++) {
      // INMP441 left-justifies a 24-bit sample in its 32-bit slot (same
      // extraction as captureSamples()) -- this is the RAW mic stream, with
      // no DC correction, no Mic Sensitivity gain, no AudioFeatures
      // smoothing applied; only the bit truncation needed to fit 16-bit PCM.
      int32_t s24 = sampleBuf[2 * i + MIC_I2S_SLOT_INDEX] >> 8;
      int32_t s24abs = (s24 < 0) ? -s24 : s24;
      if (s24 < rawMin) rawMin = s24;
      if (s24 > rawMax) rawMax = s24;
      if (s24abs >= MIC_SATURATION_THRESHOLD) saturatedCount++;

      int32_t s16 = s24 >> 8;  // 24-bit -> 16-bit: keep the most significant 16 bits
      if (s16 > 32767) s16 = 32767;
      if (s16 < -32768) s16 = -32768;
      int16_t sample = (int16_t)s16;
      rawBuffer[recordedCount++] = sample;
      sumSquares += (int64_t)((int32_t)sample * (int32_t)sample);
    }
  }

  haveRecording = recordedCount > 0;
  float rms = recordedCount ? sqrtf((float)sumSquares / (float)recordedCount) : 0.0f;
  int16_t peak16 = 0;
  for (size_t i = 0; i < recordedCount; i++) {
    int16_t a = (rawBuffer[i] < 0) ? (int16_t)-rawBuffer[i] : rawBuffer[i];
    if (a > peak16) peak16 = a;
  }

  Serial.printf("[MICREC] Captured %u samples (%u bytes), duration=%.2fs\n", (unsigned)recordedCount,
                (unsigned)(recordedCount * sizeof(int16_t)), (double)recordedCount / (double)I2S_SAMPLE_RATE);
  Serial.printf("[MICREC] raw peak(16-bit)=%d rms=%.1f  raw24 range=[%ld,%ld] saturated24bitSamples=%u\n", peak16,
                (double)rms, (long)rawMin, (long)rawMax, (unsigned)saturatedCount);
  if (saturatedCount > 0) {
    Serial.println(F("[MICREC] WARNING: saturation detected in raw capture -- speak more quietly or move back"));
  }
  if (!haveRecording) {
    Serial.println(F("[MICREC] WARNING: zero samples captured -- check mic wiring/init"));
  }
  return haveRecording;
}

bool startMicRecordPlayback(float gain) {
  if (!haveRecording || !rawBuffer || !scratchBuffer || recordedCount == 0) {
    Serial.println(F("[MICREC] Refused -- no recording captured yet (run 'recordtest' first)"));
    return false;
  }
  if (gain <= 0.0f) gain = 1.0f;

  // Always scales from the pristine rawBuffer, never from a previously
  // scaled version -- so repeated gain A/B calls never compound rounding
  // and never require re-recording (see this file's header comment).
  int64_t sumSquares = 0;
  int16_t peak = 0;
  for (size_t i = 0; i < recordedCount; i++) {
    int32_t v = (int32_t)((float)rawBuffer[i] * gain);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    scratchBuffer[i] = (int16_t)v;
    int16_t a = (scratchBuffer[i] < 0) ? (int16_t)-scratchBuffer[i] : scratchBuffer[i];
    if (a > peak) peak = a;
    sumSquares += (int64_t)((int32_t)scratchBuffer[i] * (int32_t)scratchBuffer[i]);
  }
  float rms = sqrtf((float)sumSquares / (float)recordedCount);
  Serial.printf("[MICREC] Playback gain=%.2fx -> peak=%d rms=%.1f\n", (double)gain, peak, (double)rms);

  char label[48];
  snprintf(label, sizeof(label), "captured recording (gain=%.2fx)", (double)gain);
  return startSpeakerPlayBuffer(scratchBuffer, recordedCount, label);
}
