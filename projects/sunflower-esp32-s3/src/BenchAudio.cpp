#include "BenchAudio.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Config.h"
#include "SpeakerTest.h"

namespace {
// 4MB ceiling: well under the 8MB total, leaves headroom for MicRecorder's
// ~320KB and normal firmware use. A 90s/16kHz/16-bit/mono clip is 2,880,000
// bytes, comfortably inside this.
// ---------------------------------------------------------------------------
// TRANSPORT SOURCE. The loader was originally driven only from UART0 (the USB
// console). The touchscreen now drives the SAME framed protocol over the P2
// link (Body Serial1), so replies must go back to whichever transport ARMED
// the transfer -- never broadcast to both, which would inject loader protocol
// text into the other link's command stream.
// The state machine, chunk bound, timeouts, DRAIN safety and playback handoff
// are entirely unchanged; only the input source and the reply sink move.
enum class BenchSource : uint8_t { USB, P2 };
BenchSource benchSource = BenchSource::USB;

// USB-ONLY human telemetry for P2-origin loads. The touchscreen's link IS its
// UART0, so it must stay silent during a binary transfer -- but the Body's USB
// console is a DIFFERENT UART from Serial1, so printing here is free and lets
// the operator watch a preload they otherwise could not see.
// These lines are diagnostics, NOT protocol: they go to Serial and never to
// Serial1, and they never touch ACK timing, chunk state, DRAIN or playback.
int8_t p2ProgressBucket = -1;  // last reported 10% step, -1 = none yet
uint32_t p2RingBytes = 0;      // Serial1's ACTUAL ring; never assume UART0's

Print &benchOut() { return benchSource == BenchSource::P2 ? (Print &)Serial1 : (Print &)Serial; }

constexpr uint32_t MAX_BENCH_AUDIO_BYTES = 4u * 1024u * 1024u;

// No byte at all for this long while a transfer is armed means the host is
// gone (crashed, unplugged, killed). Abort rather than sitting armed forever.
// With ACK flow control the host answers every chunk immediately, so a real
// transfer never approaches this; it only fires on genuine host death.
constexpr uint32_t BENCH_RX_TIMEOUT_MS = 15000;

// How long the line must stay completely silent before DRAIN is allowed to
// hand Serial back to the command parser. This is the whole point of DRAIN:
// after a failure the host may still be pushing megabytes of PCM, and not one
// byte of it may be parsed as a command. Only proven silence ends the drain.
constexpr uint32_t BENCH_DRAIN_QUIET_MS = 400;

// Bounded header accumulator. A header is "BW <offset> <size>" at most, so
// this is generous; anything longer is malformed by definition and is treated
// as a framing failure rather than being allowed to grow.
constexpr size_t BENCH_HEADER_MAX = 48;

// Fallback when the RX ring could not be enlarged (setRxBufferSize() refused,
// e.g. it was called too late). 64 bytes still fits inside even the stock
// 256-byte ring alongside a header, so the loader stays correct -- just slow.
constexpr uint32_t BENCH_MIN_CHUNK_BYTES = 64;
// Above this, chunk size stops buying throughput (the transfer is already
// baud-limited) and only erodes the ring headroom that makes stalls harmless.
constexpr uint32_t BENCH_MAX_CHUNK_BYTES = 512;

// Elapsed-time comparison that tolerates nowMs being marginally BEHIND the
// stamp it is compared against.
//
// This is not defensive padding -- it is the fix for the bug that made every
// previous binary load fail. loop() samples `now = millis()` at its very top,
// BEFORE pollSerialDispatcher() runs, then passes that same value down to
// updateBenchAudio() near the end of the iteration. A byte consumed by the
// dispatcher stamps lastByteMs with a FRESH millis(), so whenever a
// millisecond boundary happens to fall in that window, lastByteMs ends up 1ms
// ahead of nowMs. Plain unsigned subtraction then underflows to ~4.29 billion,
// which sails past any threshold and fired the stall timeout instantly.
//
// That is why the old loader died at 0/120/240/480/600 bytes with no pattern:
// the stall point was decided by a race against the millisecond tick, not by
// anything on the wire. Bytes were arriving correctly the whole time -- the
// device was aborting itself, and the resulting abort is what dumped residual
// PCM into the command parser. (An earlier audit concluded this bookkeeping
// was sound because it only checked for millis() ROLLOVER safety, which the
// unsigned form does handle; the stale-caller case is the one it missed.)
//
// Casting the unsigned difference to signed handles both: a small negative
// value (stamp slightly ahead of now) reads as "no time has passed", while a
// genuine 49-day millis() rollover still yields a correct small positive
// difference.
inline bool elapsedAtLeast(unsigned long nowMs, unsigned long sinceMs, unsigned long thresholdMs) {
  return (long)(nowMs - sinceMs) >= (long)thresholdMs;
}

enum class RxState : uint8_t {
  IDLE,     // not our bytes -- normal command parsing
  HEADER,   // consuming one ASCII frame header line
  PAYLOAD,  // consuming exactly `expectedChunkBytes` raw binary bytes
  DRAIN,    // discarding everything until the line goes quiet
};

int16_t *benchBuffer = nullptr;
uint32_t benchBufferBytes = 0;   // capacity actually allocated
uint32_t targetByteCount = 0;    // total the host declared
uint32_t receivedByteCount = 0;  // bytes stored so far this transfer
uint32_t serialRingBytes = 0;    // real RX ring size, from setup()

RxState rxState = RxState::IDLE;
unsigned long lastByteMs = 0;

char headerBuf[BENCH_HEADER_MAX];
size_t headerLen = 0;

uint32_t expectedChunkBytes = 0;  // declared size of the chunk in flight
uint32_t chunkBytesSoFar = 0;
uint32_t chunksReceived = 0;

bool loaded = false;      // a transfer completed AND verified
bool loopArmed = false;

// Every failure path funnels through here. Entering DRAIN (never IDLE) is
// what keeps residual PCM away from the command parser -- see BenchAudio.h.
void failTransfer(const char *why) {
  if (benchSource == BenchSource::P2)
    Serial.printf("[AUDIO P2] load error %s (at %lu bytes)\n", why, (unsigned long)receivedByteCount);
  benchOut().printf("[BENCH AUDIO] ERR %s (at %lu / %lu bytes) -- discarding partial buffer, draining line\n", why,
                (unsigned long)receivedByteCount, (unsigned long)targetByteCount);
  loaded = false;
  receivedByteCount = 0;
  targetByteCount = 0;
  expectedChunkBytes = 0;
  chunkBytesSoFar = 0;
  headerLen = 0;
  rxState = RxState::DRAIN;
  lastByteMs = millis();
}

void finishTransfer() {
  size_t sampleCount = receivedByteCount / 2;
  int64_t sumSquares = 0;
  int16_t peak = 0;
  for (size_t i = 0; i < sampleCount; i++) {
    int16_t v = benchBuffer[i];
    int16_t a = (v < 0) ? (int16_t)(-v) : v;
    if (a > peak) peak = a;
    sumSquares += (int64_t)((int32_t)v * (int32_t)v);
  }
  float rms = sampleCount ? sqrtf((float)sumSquares / (float)sampleCount) : 0.0f;

  loaded = true;
  targetByteCount = receivedByteCount;
  rxState = RxState::IDLE;
  headerLen = 0;

  // The host treats this exact line as the ONLY proof of a complete load --
  // it must carry the confirmed byte count so the host can verify it matches
  // what it declared and sent. A host that never sees this must exit nonzero.
  if (benchSource == BenchSource::P2)
    Serial.printf("[AUDIO P2] load complete bytes=%lu\n", (unsigned long)receivedByteCount);
  benchOut().printf("[BENCH AUDIO] COMPLETE %lu bytes (%.2fs) chunks=%lu peak=%d rms=%.1f\n",
                (unsigned long)receivedByteCount, (double)sampleCount / (double)I2S_SAMPLE_RATE,
                (unsigned long)chunksReceived, peak, (double)rms);
}

// Parses one completed header line. Returns false (after reporting) if the
// frame is anything other than exactly what we expect at this position --
// a wrong offset is a hard error, never a seek, because a host that has lost
// track of its own position must not be allowed to silently resynchronise
// and leave a hole in the middle of the PCM.
void handleHeaderLine() {
  if (headerLen == 0) return;  // tolerate stray blank lines / CR-LF noise
  headerBuf[headerLen] = '\0';

  if (strcmp(headerBuf, "BE") == 0) {
    if (receivedByteCount != targetByteCount) {
      failTransfer("short-transfer");
      return;
    }
    finishTransfer();
    return;
  }

  if (strcmp(headerBuf, "BA") == 0) {
    failTransfer("host-abort");
    return;
  }

  if (headerBuf[0] == 'B' && headerBuf[1] == 'W' && headerBuf[2] == ' ') {
    char *endPtr = nullptr;
    unsigned long offset = strtoul(headerBuf + 3, &endPtr, 10);
    if (endPtr == headerBuf + 3 || *endPtr != ' ') {
      failTransfer("bad-header");
      return;
    }
    const char *sizeStart = endPtr + 1;
    unsigned long size = strtoul(sizeStart, &endPtr, 10);
    if (endPtr == sizeStart || *endPtr != '\0') {
      failTransfer("bad-header");
      return;
    }
    if (offset != receivedByteCount) {
      benchOut().printf("[BENCH AUDIO] offset mismatch: host says %lu, body has %lu\n", offset,
                    (unsigned long)receivedByteCount);
      failTransfer("offset-mismatch");
      return;
    }
    if (size == 0 || size > benchAudioMaxChunkBytes()) {
      failTransfer("bad-chunk-size");
      return;
    }
    if (offset + size > targetByteCount || offset + size > benchBufferBytes) {
      failTransfer("overrun");
      return;
    }
    expectedChunkBytes = (uint32_t)size;
    chunkBytesSoFar = 0;
    rxState = RxState::PAYLOAD;
    return;
  }

  failTransfer("bad-header");
}
}  // namespace

void noteBenchAudioSerialRing(uint32_t ringBytes) { serialRingBytes = ringBytes; }
void noteBenchAudioP2Ring(uint32_t ringBytes) { p2RingBytes = ringBytes; }

uint32_t benchAudioMaxChunkBytes() {
  // A quarter of the real ring: one full chunk plus its ~24-byte header still
  // leaves the ring roughly three-quarters empty, so even a long loop() stall
  // (AudioAnalyzer's i2s_read alone may block 20ms) cannot overflow it while
  // a chunk is in flight. Derived from the measured ring, not assumed.
  // Derive from the ring the ACTIVE transport actually receives on. Using
  // UART0's 8192 B figure for a P2 transfer is what allowed 512-byte chunks
  // into a 256-byte Serial1 ring.
  uint32_t ring = (benchSource == BenchSource::P2) ? p2RingBytes : serialRingBytes;
  uint32_t quarter = ring / 4;
  if (quarter < BENCH_MIN_CHUNK_BYTES) return BENCH_MIN_CHUNK_BYTES;
  if (quarter > BENCH_MAX_CHUNK_BYTES) return BENCH_MAX_CHUNK_BYTES;
  return quarter;
}

bool benchAudioSourceIsP2() { return benchSource == BenchSource::P2; }

// Both public entry points set the sink FIRST, then run the identical arming
// core -- so a USB load after a P2 load can never keep replying over P2.
bool armBenchAudioLoad(uint32_t byteCount);

bool startBenchAudioLoad(uint32_t byteCount) {
  if (rxState != RxState::IDLE) {  // refuse before retargeting the sink
    Serial.println(F("[BENCH AUDIO] ERR busy -- a transfer is already active"));
    return false;
  }
  benchSource = BenchSource::USB;
  return armBenchAudioLoad(byteCount);
}

bool startBenchAudioLoadFromP2(uint32_t byteCount) {
  if (rxState != RxState::IDLE) {  // an active USB load is never hijacked
    Serial1.println(F("[BENCH AUDIO] ERR busy -- a transfer is already active"));
    return false;
  }
  benchSource = BenchSource::P2;
  bool ok = armBenchAudioLoad(byteCount);
  if (!ok) benchSource = BenchSource::USB;
  return ok;
}

bool armBenchAudioLoad(uint32_t byteCount) {
  if (rxState != RxState::IDLE) {
    benchOut().println(F("[BENCH AUDIO] ERR busy -- a transfer is already active ('speaker wav abort' to clear)"));
    return false;
  }
  if (byteCount == 0 || byteCount > MAX_BENCH_AUDIO_BYTES) {
    benchOut().printf("[BENCH AUDIO] ERR range -- byteCount %lu out of range (1..%lu)\n", (unsigned long)byteCount,
                  (unsigned long)MAX_BENCH_AUDIO_BYTES);
    return false;
  }
  if (benchBuffer && benchBufferBytes < byteCount) {
    heap_caps_free(benchBuffer);
    benchBuffer = nullptr;
    benchBufferBytes = 0;
  }
  if (!benchBuffer) {
    benchBuffer = (int16_t *)heap_caps_malloc(byteCount, MALLOC_CAP_SPIRAM);
    if (!benchBuffer) {
      benchOut().println(F("[BENCH AUDIO] ERR psram-alloc-failed"));
      return false;
    }
    benchBufferBytes = byteCount;
    benchOut().printf("[BENCH AUDIO] PSRAM allocated: %lu bytes\n", (unsigned long)byteCount);
  }
  targetByteCount = byteCount;
  receivedByteCount = 0;
  expectedChunkBytes = 0;
  chunkBytesSoFar = 0;
  chunksReceived = 0;
  headerLen = 0;
  loaded = false;
  loopArmed = false;
  lastByteMs = millis();
  rxState = RxState::HEADER;

  // Carries the chunk bound the host MUST obey, plus the real ring size it
  // was derived from, so a transfer can never be tuned by guesswork on the
  // host side alone.
  if (benchSource == BenchSource::P2) {
    p2ProgressBucket = -1;
    Serial.printf("[AUDIO P2] load start bytes=%lu\n", (unsigned long)targetByteCount);
  }
  benchOut().printf("[BENCH AUDIO] READY %lu %lu %lu\n", (unsigned long)targetByteCount,
                (unsigned long)benchAudioMaxChunkBytes(), (unsigned long)serialRingBytes);
  return true;
}

bool isBenchAudioReceiving() { return rxState != RxState::IDLE; }

void abortBenchAudioLoad(const char *why) {
  if (rxState == RxState::IDLE) {
    benchOut().println(F("[BENCH AUDIO] No transfer active"));
    return;
  }
  failTransfer(why ? why : "operator-abort");
}

void feedBenchAudioByte(uint8_t b) {
  lastByteMs = millis();

  switch (rxState) {
    case RxState::IDLE:
      return;  // unreachable: the dispatcher only calls us while we own Serial

    case RxState::DRAIN:
      return;  // deliberately swallowed -- never parsed, never stored

    case RxState::PAYLOAD: {
      // Counted framing: exactly expectedChunkBytes, no delimiter scanning.
      // The bounds re-check is defensive -- handleHeaderLine() already proved
      // this chunk fits -- but a buffer overrun here would corrupt unrelated
      // PSRAM, so it is worth the single comparison.
      if (receivedByteCount < benchBufferBytes) {
        ((uint8_t *)benchBuffer)[receivedByteCount] = b;
      }
      receivedByteCount++;
      chunkBytesSoFar++;
      if (chunkBytesSoFar >= expectedChunkBytes) {
        chunksReceived++;
        expectedChunkBytes = 0;
        chunkBytesSoFar = 0;
        headerLen = 0;
        rxState = RxState::HEADER;
        // Flow control: the host sends nothing until it sees this, so at no
        // point are more bytes in flight than the RX ring can absorb.
        benchOut().printf("ACK %lu\n", (unsigned long)receivedByteCount);
        if (benchSource == BenchSource::P2 && targetByteCount) {
          int8_t bucket = (int8_t)((uint64_t)receivedByteCount * 10 / targetByteCount);
          if (bucket > p2ProgressBucket) {  // at most 10 lines per transfer
            p2ProgressBucket = bucket;
            Serial.printf("[AUDIO P2] %d%%\n", (int)bucket * 10);
          }
        }
      }
      return;
    }

    case RxState::HEADER: {
      if (b == '\r') return;
      if (b == '\n') {
        handleHeaderLine();
        headerLen = 0;
        return;
      }
      if (headerLen >= BENCH_HEADER_MAX - 1) {
        // Unbounded garbage where a header belongs -- almost certainly PCM
        // that lost framing. Fail rather than letting the accumulator grow.
        failTransfer("header-overflow");
        return;
      }
      headerBuf[headerLen++] = (char)b;
      return;
    }
  }
}

void updateBenchAudio(unsigned long nowMs) {
  if (rxState == RxState::IDLE) return;

  if (rxState == RxState::DRAIN) {
    // Only proven silence ends the drain. Any byte arriving resets the clock
    // (feedBenchAudioByte updates lastByteMs), so a host still pushing PCM
    // simply extends the drain instead of ever reaching the parser.
    if (elapsedAtLeast(nowMs, lastByteMs, BENCH_DRAIN_QUIET_MS)) {
      rxState = RxState::IDLE;
      headerLen = 0;
      benchOut().println(F("[BENCH AUDIO] IDLE -- command parser restored"));
      benchSource = BenchSource::USB;  // back to the default sink once the line is clean
    }
    return;
  }

  if (elapsedAtLeast(nowMs, lastByteMs, BENCH_RX_TIMEOUT_MS)) {
    failTransfer("rx-timeout");
  }
}

bool startBenchAudioPlay(bool loop) {
  if (rxState != RxState::IDLE) {
    benchOut().println(F("[BENCH AUDIO] Refused -- a transfer is still active"));
    return false;
  }
  // A partial or aborted load is never playable: loaded is set only by
  // finishTransfer(), which runs only after the byte count was verified.
  if (!loaded || !benchBuffer || targetByteCount == 0) {
    benchOut().println(F("[BENCH AUDIO] Refused -- nothing loaded yet ('speaker wav load <bytes>' first)"));
    return false;
  }
  size_t sampleCount = targetByteCount / 2;
  // startSpeakerPlayBuffer() resets loop=false at its own entry (a clean
  // default for every normal caller) -- so the loop flag must be set AFTER
  // it returns, not before, or it would be immediately clobbered.
  bool ok = startSpeakerPlayBuffer(benchBuffer, sampleCount, loop ? "bench audio (looping)" : "bench audio");
  loopArmed = ok && loop;
  if (ok) setSpeakerPcmLoop(loop);
  return ok;
}

void printBenchAudioStatus() {
  const char *stateName = (rxState == RxState::IDLE)      ? "idle"
                          : (rxState == RxState::HEADER)  ? "awaiting-header"
                          : (rxState == RxState::PAYLOAD) ? "receiving-chunk"
                                                          : "draining";
  benchOut().printf("[BENCH AUDIO] state=%s ring=%lu maxChunk=%lu\n", stateName, (unsigned long)serialRingBytes,
                (unsigned long)benchAudioMaxChunkBytes());
  if (rxState == RxState::HEADER || rxState == RxState::PAYLOAD) {
    benchOut().printf("[BENCH AUDIO] Receiving: %lu / %lu bytes (%lu chunks)\n", (unsigned long)receivedByteCount,
                  (unsigned long)targetByteCount, (unsigned long)chunksReceived);
  } else if (loaded) {
    benchOut().printf("[BENCH AUDIO] Loaded: %lu bytes (%.2fs), loopArmed=%d\n", (unsigned long)targetByteCount,
                  (double)(targetByteCount / 2) / (double)I2S_SAMPLE_RATE, loopArmed ? 1 : 0);
  } else {
    benchOut().println(F("[BENCH AUDIO] Nothing loaded yet"));
  }
}
