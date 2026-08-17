#!/usr/bin/env python3
"""Push asset files onto the Sunny display board's in-device microSD over
the USB serial link, using the firmware's SFX transfer protocol
(SDManager.cpp: "SFX PUT <path> <size>" -> "SFX READY" -> raw bytes ->
"SFX OK <n>").

usage: upload_sd_files.py <port> <sd_dest_dir> <file> [file...]
example:
  upload_sd_files.py /dev/ttyUSB0 /sunny/animations/headbang f*.bin
"""
import sys, time, os
import serial

port_name, dest = sys.argv[1], sys.argv[2]
files = sys.argv[3:]
port = serial.Serial(port_name, 115200, timeout=10)
time.sleep(0.3)
port.reset_input_buffer()

ok = 0
for path in files:
    name = os.path.basename(path)
    data = open(path, "rb").read()
    sd_path = f"{dest}/{name}"
    port.write(f"SFX PUT {sd_path} {len(data)}\n".encode())
    port.flush()
    # wait for READY
    deadline = time.time() + 10
    ready = False
    while time.time() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if line == "SFX READY":
            ready = True
            break
        if line.startswith("SFX ERR"):
            print(f"{name}: {line}"); break
    if not ready:
        print(f"{name}: no READY"); continue
    for i in range(0, len(data), 1024):
        port.write(data[i:i+1024])
        port.flush()
    deadline = time.time() + 30
    while time.time() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if line.startswith("SFX OK"):
            print(f"{name}: {line} ({len(data)}B)")
            ok += 1
            break
        if line.startswith("SFX ERR"):
            print(f"{name}: {line}"); break
port.close()
print(f"done: {ok}/{len(files)} uploaded")
