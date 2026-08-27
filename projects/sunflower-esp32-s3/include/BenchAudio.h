#pragma once
#include <stdint.h>

// Service/bench diagnostic (NOT a normal Sunny feature): loads a long PCM
// clip from the PC over Serial into PSRAM, then plays it through the
// EXISTING proven PCM_CLIP scheduler (SpeakerTest.h's
// startSpeakerPlayBuffer()) -- no second playback engine. Never runs
// automatically; explicit commands only ('speaker wav ...' in Controls.cpp).
// Does not touch Mic Sensitivity, Audio Reactive, GAIN, SD_MODE, packing,
// sample rate, or the mic recording path.
//
// ---------------------------------------------------------------------------
// WHY A FRAMED, ACKNOWLEDGED PROTOCOL (this replaced a raw byte blast)
// ---------------------------------------------------------------------------
// The original loader armed a receive mode and let the host stream all
// 2,880,000 bytes continuously. It never once completed -- it stalled at
// 0/120/240/480/600 bytes across seven attempts. The mechanism:
//
//   UART0 RX buffering = 128-byte hardware FIFO + a software ring (256 bytes
//   by default). At 115200 that is ~33ms of runway TOTAL. pollSerialDispatcher()
//   drains it once per loop(), and loop() can legitimately stall longer than
//   that -- AudioAnalyzer's i2s_read() alone is called with a pdMS_TO_TICKS(20)
//   timeout. Once the ring fills, the driver ISR cannot drain the FIFO, the
//   FIFO overflows, and bytes are destroyed before Serial.read() ever sees
//   them (measured: uartFifoOvf=111, uartBufferFull=14). An unacknowledged
//   sender cannot notice, so it keeps transmitting into a hole.
//
// Enlarging the ring alone was tried and did not help. Flow control is the
// actual fix: the host is never permitted to have more bytes in flight than
// the ring can hold, so a loop() stall of ANY duration costs latency instead
// of data. The bytes simply wait in the ring until the dispatcher gets to
// them. See benchAudioMaxChunkBytes() for how that bound is derived rather
// than guessed.
//
// ---------------------------------------------------------------------------
// PERMANENT SAFETY INVARIANT: RAW BINARY MUST NEVER BECOME SUNNY COMMANDS
// ---------------------------------------------------------------------------
// Arbitrary PCM contains every byte value, including ones the console treats
// as commands. When an aborted transfer previously let residual PCM fall
// through to the normal parser, byte 0x6B ('k') fired EMERGENCY STOP, and LED
// MAP / MOTOR PRIORITY TEST launched from data -- 7,375 [CMD] lines in one
// run, whose own print storm then saturated TX.
//
// That is now structurally impossible rather than merely unlikely. From the
// moment 'speaker wav load' is accepted until this module reports returning
// to idle, isBenchAudioReceiving() stays true and pollSerialDispatcher()
// diverts EVERY byte here -- including between chunks, and including the
// entire post-abort period. There is no window in which a stray binary byte
// can reach the command parser:
//
//   IDLE     normal console parsing; this module sees nothing
//   HEADER   owns Serial; consuming one ASCII frame header line
//   PAYLOAD  owns Serial; consuming exactly `size` declared binary bytes
//   DRAIN    owns Serial; SWALLOWING AND DISCARDING everything after a
//            failure, until the line has been quiet long enough to prove
//            the host stopped talking -- only then is IDLE restored
//
// DRAIN is the piece the old design lacked. Any abort path (timeout, bad
// offset, bad length, oversized chunk, malformed header, host disconnect,
// explicit 'speaker wav abort') routes through it, so recovery always lands
// on a clean framing boundary instead of mid-PCM.
//
// Framing never relies on newlines inside binary data. A header line is
// ASCII and newline-terminated; the payload that follows it is counted, not
// delimited -- exactly `size` bytes, then framing resumes. Binary is
// arbitrary and is never scanned for delimiters.
//
// ---------------------------------------------------------------------------
// WIRE PROTOCOL (host -> body, then body -> host)
// ---------------------------------------------------------------------------
//   HOST  speaker wav load <totalBytes>
//   BODY  [BENCH AUDIO] READY <totalBytes> <maxChunk> <ringBytes>
//
//   HOST  BW <offset> <size>\n  followed by exactly <size> raw bytes
//   BODY  ACK <nextOffset>                                    (repeat)
//
//   HOST  BE
//   BODY  [BENCH AUDIO] COMPLETE <bytes> peak=<n> rms=<n>     on success
//
//   HOST  BA                                        (voluntary abort)
//   any failure ->
//   BODY  [BENCH AUDIO] ERR <reason>   then drains, then
//   BODY  [BENCH AUDIO] IDLE -- command parser restored
//
// <offset> must equal exactly what the body has already stored, and
// <size> must be within 1..maxChunk and must not run past <totalBytes>.
// A mismatch is an error, never a seek -- the body will not silently
// resynchronise to a host that has lost track of its own position.

// 'speaker wav load <bytes>': allocates a PSRAM buffer sized to `byteCount`
// and arms the framed receiver. Prints the READY line (which carries the
// chunk bound the host MUST obey) once armed. Returns false without arming
// if byteCount is out of range or PSRAM allocation fails.
bool startBenchAudioLoad(uint32_t byteCount);

// Same loader, armed from the touchscreen over the P2 link (Serial1) instead
// of the USB console. Identical state machine, chunk bound, timeouts, DRAIN
// safety and playback handoff -- only the input source and reply sink differ.
// Replies (READY/ACK/COMPLETE/ERR) go back over Serial1, never to USB.
bool startBenchAudioLoadFromP2(uint32_t byteCount);

// True when the ACTIVE transfer was armed from P2. The Body link reader uses
// this to decide whether incoming Serial1 bytes are loader payload rather than
// command text. USB-armed transfers are unaffected.
bool benchAudioSourceIsP2();

// True whenever this module owns Serial input -- i.e. in HEADER, PAYLOAD or
// DRAIN. pollSerialDispatcher() checks this FIRST, before any reserved-byte
// interception, and hands matching bytes to feedBenchAudioByte() instead of
// the command parser. This is the enforcement point for the safety invariant
// above, so it must stay first and must remain true across the whole drain.
bool isBenchAudioReceiving();

// Called once per incoming byte while isBenchAudioReceiving() is true.
// Drives the HEADER/PAYLOAD/DRAIN state machine described above.
void feedBenchAudioByte(uint8_t b);

// Must be called every loop() iteration. Enforces the stall timeout (host
// died or bytes were dropped) and exits DRAIN once the line has gone quiet.
// No-op while IDLE.
void updateBenchAudio(unsigned long nowMs);

// 'speaker wav abort': operator escape hatch. Invalidates any partial
// transfer and enters DRAIN so residual binary still cannot reach the parser.
void abortBenchAudioLoad(const char *why);

// Largest payload the host may put in one chunk, derived from the ACTUAL
// software RX ring size reported by noteBenchAudioSerialRing() -- a quarter
// of it, so a full chunk plus its header still leaves the ring three-quarters
// empty. Never guessed, and it degrades safely to a small value if the ring
// could not be enlarged.
uint32_t benchAudioMaxChunkBytes();

// Called once from setup() with the value Serial.setRxBufferSize() actually
// returned. setRxBufferSize() is a silent no-op if called after
// Serial.begin(), so reporting the real figure (rather than the requested
// one) is what makes the derived chunk bound trustworthy.
void noteBenchAudioSerialRing(uint32_t ringBytes);

// Same idea for the P2 link (Serial1), reported separately. The chunk bound
// MUST be derived from the ring the payload actually arrives on: UART0's ring
// is 8192 B, but Serial1's default is only 256 B -- half a 512-byte chunk.
// Sending 512 B into a 256 B ring destroys bytes on any loop() stall, which is
// exactly what produced 'header-overflow at 0' and 'rx-timeout at 854399'.
void noteBenchAudioP2Ring(uint32_t ringBytes);

// 'speaker wav play' / 'speaker wav loop': plays the loaded clip through the
// existing scheduler. Both refuse (and print why) unless a transfer completed
// and verified -- a partial or aborted load is never playable.
bool startBenchAudioPlay(bool loop);

// 'speaker wav status': loaded byte count/duration, live transfer progress,
// and the negotiated chunk bound.
void printBenchAudioStatus();
