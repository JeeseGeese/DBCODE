#!/usr/bin/env python3
"""Load a PCM/WAV clip into Sunny Body's PSRAM over UART0 (framed, acknowledged).

This is the host half of the BenchAudio protocol documented in
include/BenchAudio.h. It is a deliberate clean rewrite of the raw-blast loader
that preceded it, which never once completed a 2,880,000-byte transfer.

Why framing and per-chunk ACKs, rather than streaming faster:

  Body's UART0 RX path is a 128-byte hardware FIFO behind a software ring,
  drained once per loop() by pollSerialDispatcher(). loop() stalls for tens of
  milliseconds for entirely legitimate reasons (AudioAnalyzer's i2s_read alone
  is called with a 20ms timeout). Any sender that does not wait for
  acknowledgement will eventually outrun that buffer, and the bytes are
  destroyed in hardware before Serial.read() can see them -- silently, because
  a blind sender has no way to notice. So this tool keeps at most ONE bounded
  chunk in flight and will not send the next one until Body confirms the exact
  byte offset it now holds. A stall then costs latency, never data.

  Body advertises the chunk bound in its READY line, derived from its real RX
  ring size. This tool obeys that bound; --chunk may only lower it.

Reliability is the goal, not speed. A ~5 minute load for a 90s clip is
expected and fine: 2,880,000 bytes at 115200 baud cannot beat ~250s anyway.

Exit status is 0 ONLY if Body printed its COMPLETE line with a confirmed byte
count matching what was sent. Every other outcome exits nonzero.
"""

import argparse
import os
import sys
import termios
import time
import wave

try:
    import serial
except ImportError:
    sys.exit("pyserial not installed: pip install pyserial")

DEFAULT_PORT = "/dev/ttyACM0"
BAUD = 115200

ACK_TIMEOUT_S = 5.0        # generous: a 512-byte chunk is ~47ms on the wire
READY_TIMEOUT_S = 10.0
COMPLETE_TIMEOUT_S = 20.0  # Body checksums/peaks the whole buffer first
# Body's own stall timeout is 15s; after that it drains and prints IDLE.
RECOVER_TIMEOUT_S = 25.0


def log(msg):
    print(msg, flush=True)


def die(msg):
    """Fail loudly. Never let a partial transfer look like a success."""
    print("\nFAILED: %s" % msg, file=sys.stderr, flush=True)
    sys.exit(1)


def read_payload(path):
    """Return PCM bytes, validating format so a wrong file fails here, not on the amp."""
    if path.lower().endswith(".wav"):
        with wave.open(path, "rb") as w:
            ch, width, rate, frames = (
                w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes())
            log("WAV: %d Hz, %d-bit, %s, %.2fs"
                % (rate, width * 8, "mono" if ch == 1 else "%dch" % ch, frames / rate))
            if (ch, width, rate) != (1, 2, 16000):
                die("expected 16000 Hz / 16-bit / mono, got %d Hz / %d-bit / %dch"
                    % (rate, width * 8, ch))
            return w.readframes(frames)
    with open(path, "rb") as f:
        return f.read()


def clear_hupcl(port):
    """Stop the tty layer dropping DTR on close.

    This matters for more than tidiness: DTR/RTS are wired to EN/BOOT through
    the CH343 auto-reset circuit, so a DTR drop at close reboots Body -- which
    would wipe the PSRAM buffer we just spent five minutes filling and make the
    playback test impossible. Cleared before opening, and left cleared.
    """
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        attrs = termios.tcgetattr(fd)
        attrs[2] &= ~termios.HUPCL
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    finally:
        os.close(fd)


class Link:
    """Line reader over the serial port.

    Body's console carries unrelated traffic, so every wait scans for the
    specific prefix it needs and ignores everything else rather than assuming
    the next line is the answer.
    """

    def __init__(self, ser, echo):
        self.ser = ser
        self.echo = echo
        self.buf = bytearray()

    def send_line(self, text):
        self.ser.write((text + "\n").encode("ascii"))
        self.ser.flush()

    def read_lines(self, timeout):
        """Yield complete lines until `timeout` elapses with nothing matching."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            n = self.ser.in_waiting
            chunk = self.ser.read(n if n else 1)
            if chunk:
                self.buf.extend(chunk)
                while b"\n" in self.buf:
                    raw, _, rest = self.buf.partition(b"\n")
                    self.buf = bytearray(rest)
                    line = raw.decode("utf-8", "replace").strip()
                    if line:
                        if self.echo:
                            log("  < %s" % line)
                        yield line

    def wait_for(self, prefixes, timeout, label):
        """Wait for a line starting with any of `prefixes`.

        A '[BENCH AUDIO] ERR' always aborts the wait: Body has already
        invalidated the transfer and entered its drain, so continuing to send
        would be pointless and would only extend the drain.
        """
        for line in self.read_lines(timeout):
            for p in prefixes:
                if line.startswith(p):
                    return line
            if line.startswith("[BENCH AUDIO] ERR"):
                die("Body reported: %s" % line)
        die("timed out after %.0fs waiting for %s" % (timeout, label))


def await_parser_recovery(link):
    """Confirm Body returned to normal command parsing after a failure.

    Body swallows and discards everything until the line is quiet, so no
    residual PCM can reach the command parser -- but we still want to SEE it
    happen rather than assume it.
    """
    log("Waiting for Body to drain and restore its command parser...")
    for line in link.read_lines(RECOVER_TIMEOUT_S):
        if line.startswith("[BENCH AUDIO] IDLE"):
            log("Body: %s" % line)
            return True
    log("WARNING: did not observe Body returning to idle within %.0fs" % RECOVER_TIMEOUT_S)
    return False


# Byte values that the console treats as commands. Arbitrary PCM contains all
# of them, which is exactly how an aborted transfer once fired EMERGENCY STOP
# from music data. Reported by the safety test so the result states how hard
# the invariant was actually pushed, rather than just "nothing happened".
DANGEROUS = {0x6B: "k (EMERGENCY STOP)", 0x0A: "\\n (line terminator)",
             0x36: "6 (LED MAP)", 0x32: "2 (MOTOR PRIORITY TEST)",
             0x33: "3 (MOTOR BREAKAWAY)", 0x35: "5 (MOTOR+LED TEST)",
             0x66: "f (MOTOR FORWARD)", 0x3F: "? (status dump)"}

# Any of these appearing after an abort means raw PCM reached the command
# parser -- the exact failure this protocol exists to make impossible.
LEAK_MARKERS = ["[CMD]", "EMERGENCY", "[LED MAP] Started", "[MOTOR PRIORITY TEST]",
                "[MOTOR BREAKAWAY]", "[MOTOR BEHAVIOR] IDLE_SWAY", "[MOTOR] Forward",
                "[MOTOR+LED TEST]"]


def safety_test(ser, link, pcm, offset, size, short):
    """Reproduce the historical failure: cut a chunk short, then keep blasting.

    The original bug was not just that a transfer aborted -- it was that the
    host had no way to KNOW it had aborted, so it kept pushing music into a
    device that had already returned to console parsing. That residual PCM was
    then executed as commands. So this test does not politely stop at the cut;
    it goes on transmitting exactly as an oblivious host would, and then checks
    that not one byte of it was interpreted.
    """
    residue = pcm[offset + short:offset + short + 6000]
    counts = {b: residue.count(bytes([b])) for b in DANGEROUS}
    log("\nSAFETY TEST")
    log("  declaring %d bytes at offset %d, sending only %d, then blasting %d "
        "more bytes as an oblivious host would" % (size, offset, short, len(residue)))
    log("  residue contains: %s"
        % ", ".join("%dx %s" % (counts[b], DANGEROUS[b]) for b in sorted(counts) if counts[b]))

    ser.write(("BW %d %d\n" % (offset, size)).encode("ascii"))
    ser.write(pcm[offset:offset + short])
    ser.write(residue)
    ser.flush()

    log("  host has stopped. Watching Body for %.0fs..." % RECOVER_TIMEOUT_S)
    saw_err = saw_idle = False
    leaks = []
    for line in link.read_lines(RECOVER_TIMEOUT_S):
        if line.startswith("[BENCH AUDIO] ERR"):
            saw_err = True
            log("  %s" % line)
        elif line.startswith("[BENCH AUDIO] IDLE"):
            saw_idle = True
            log("  %s" % line)
        elif any(m in line for m in LEAK_MARKERS):
            leaks.append(line)

    # Prove the console is genuinely alive again, not merely quiet.
    link.send_line("speaker wav status")
    responded = False
    for line in link.read_lines(5.0):
        if line.startswith("[BENCH AUDIO] state="):
            responded = True
            log("  parser check: %s" % line)
            break

    log("")
    log("  transfer invalidated:      %s" % ("YES" if saw_err else "NO"))
    log("  drained and restored:      %s" % ("YES" if saw_idle else "NO"))
    log("  parser usable afterwards:  %s" % ("YES" if responded else "NO"))
    log("  binary interpreted as commands: %s"
        % ("NONE" if not leaks else "%d LEAKED LINES" % len(leaks)))
    for l in leaks[:10]:
        log("      %s" % l)

    if leaks:
        die("SAFETY TEST FAILED -- raw binary reached the command parser")
    if not (saw_err and saw_idle and responded):
        die("SAFETY TEST FAILED -- Body did not invalidate, drain and recover cleanly")
    log("\nSAFETY TEST PASSED")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", help="16kHz/16-bit/mono .wav, or headerless .pcm")
    ap.add_argument("--port", default=DEFAULT_PORT)
    ap.add_argument("--chunk", type=int, default=0,
                    help="lower the chunk size below what Body advertises (testing only)")
    ap.add_argument("--limit", type=int, default=0,
                    help="send only the first N bytes (for the small abort/safety test)")
    ap.add_argument("--truncate-at", type=int, default=0,
                    help="SAFETY TEST: stop mid-chunk after N bytes without ending the "
                         "transfer, to prove Body aborts and drains instead of letting "
                         "residual binary reach the command parser")
    ap.add_argument("--echo", action="store_true", help="print every line Body sends")
    args = ap.parse_args()

    pcm = read_payload(args.file)
    if args.limit:
        pcm = pcm[:args.limit]
    total = len(pcm)
    if total == 0:
        die("payload is empty")
    log("Payload: %d bytes" % total)

    clear_hupcl(args.port)
    ser = serial.Serial(port=args.port, baudrate=BAUD, timeout=0.05,
                        xonxoff=False, rtscts=False, dsrdtr=False, exclusive=True)
    # xonxoff MUST stay off: arbitrary PCM contains 0x13 (XOFF), which under
    # software flow control would silently halt the host's own transmitter.
    try:
        link = Link(ser, args.echo)

        # Opening the port can still reset Body on some cables/adapters. Settle,
        # discard whatever that produced, then prove it is alive and answering
        # before committing to a five-minute transfer.
        time.sleep(2.0)
        ser.reset_input_buffer()
        link.send_line("speaker wav status")
        link.wait_for(["[BENCH AUDIO]"], 5.0, "status probe (is Body alive?)")

        link.send_line("speaker wav load %d" % total)
        ready = link.wait_for(["[BENCH AUDIO] READY"], READY_TIMEOUT_S, "READY")
        parts = ready.split()
        try:
            ready_total, max_chunk, ring = int(parts[3]), int(parts[4]), int(parts[5])
        except (IndexError, ValueError):
            die("could not parse READY line: %r" % ready)
        if ready_total != total:
            die("Body armed for %d bytes, we have %d" % (ready_total, total))

        chunk_size = max_chunk
        if args.chunk:
            if args.chunk > max_chunk:
                die("--chunk %d exceeds the %d Body advertised" % (args.chunk, max_chunk))
            chunk_size = args.chunk
        log("Body ready: rxRing=%d maxChunk=%d -- using chunk=%d (%d chunks)"
            % (ring, max_chunk, chunk_size, (total + chunk_size - 1) // chunk_size))

        started = time.monotonic()
        offset = 0
        last_report = 0.0
        while offset < total:
            size = min(chunk_size, total - offset)

            if args.truncate_at and offset + size > args.truncate_at:
                short = max(1, args.truncate_at - offset)
                return safety_test(ser, link, pcm, offset, size, short)

            ser.write(("BW %d %d\n" % (offset, size)).encode("ascii"))
            ser.write(pcm[offset:offset + size])
            ser.flush()

            ack = link.wait_for(["ACK "], ACK_TIMEOUT_S, "ACK at offset %d" % offset)
            try:
                next_offset = int(ack.split()[1])
            except (IndexError, ValueError):
                die("malformed ACK: %r" % ack)
            # Body must confirm the exact position we expect. Anything else
            # means the two sides disagree about the buffer contents, and
            # continuing would leave a hole in the middle of the PCM.
            if next_offset != offset + size:
                die("ACK offset mismatch: expected %d, Body said %d"
                    % (offset + size, next_offset))
            offset = next_offset

            now = time.monotonic()
            if now - last_report >= 2.0 or offset == total:
                elapsed = now - started
                rate = offset / elapsed if elapsed > 0 else 0
                eta = (total - offset) / rate if rate > 0 else 0
                print("\r  %7d / %d bytes  (%5.1f%%)  %6.0f B/s  ETA %4.0fs"
                      % (offset, total, 100.0 * offset / total, rate, eta),
                      end="", flush=True)
                last_report = now
        print()

        link.send_line("BE")
        done = link.wait_for(["[BENCH AUDIO] COMPLETE"], COMPLETE_TIMEOUT_S, "COMPLETE")
        try:
            confirmed = int(done.split()[3])
        except (IndexError, ValueError):
            die("could not parse COMPLETE line: %r" % done)
        if confirmed != total:
            die("Body confirmed %d bytes, expected %d" % (confirmed, total))

        elapsed = time.monotonic() - started
        log("Body: %s" % done)
        log("")
        log("expected:       %d" % total)
        log("host sent:      %d" % offset)
        log("body confirmed: %d" % confirmed)
        log("COMPLETE:       YES")
        log("duration:       %.1fs (%.0f B/s)" % (elapsed, total / elapsed))
        log("")
        log("Play with:  speaker wav play   (or 'speaker wav loop')")
        return 0
    finally:
        # HUPCL was cleared before opening, so this close leaves DTR alone and
        # Body keeps running with its PSRAM buffer intact. Nothing is left
        # holding the port.
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
