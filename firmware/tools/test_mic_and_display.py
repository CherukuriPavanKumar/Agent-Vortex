#!/usr/bin/env python3
"""
Vortex One — Display & INMP441 Microphone Connection Test Script

Resets the ESP32-S3 on /dev/ttyACM0 (or specified port), streams live test
diagnostics from the board (Display SPI2 init + INMP441 I2S0 3s capture),
receives the framed Base64 RIFF/WAVE stream, verifies its CRC32 checksum,
saves mic_test.wav, runs host-side PCM16 waveform verification, and prints
the final hardware verdict.

Usage:
    python3 firmware/tools/test_mic_and_display.py [--port /dev/ttyACM0] [--out mic_test.wav]
"""

import argparse
import base64
import math
import re
import struct
import sys
import time
import wave
import zlib
from pathlib import Path

try:
    import serial
except ImportError:
    print("Error: pyserial is required. Install with: pip install pyserial", file=sys.stderr)
    sys.exit(1)


def analyze_wav(wav_path: Path) -> None:
    """Verify RIFF/WAVE headers and compute host-side PCM16 signal metrics."""
    with wave.open(str(wav_path), "rb") as wf:
        ch = wf.getnchannels()
        sw = wf.getsampwidth()
        rate = wf.getframerate()
        nframes = wf.getnframes()
        raw = wf.readframes(nframes)

    samples = struct.unpack(f"<{nframes}h", raw)
    smin = min(samples)
    smax = max(samples)
    mean = sum(samples) / len(samples)
    peak = max(abs(smin), abs(smax))
    # Subtract DC offset before calculating AC RMS so any mic DC bias doesn't inflate speech energy
    ac_rms = math.sqrt(sum((s - mean) ** 2 for s in samples) / len(samples))
    ac_dbfs = 20.0 * math.log10(ac_rms / 32768.0) if ac_rms > 0 else -96.0

    print("\n[HOST] WAV Independent Verification:")
    print(f"  Format     : {rate} Hz, {sw * 8}-bit PCM, {ch} ch, {nframes} frames ({nframes / rate:.2f} s)")
    print(f"  Min / Max  : {smin} / {smax} (DC offset: {mean:+.1f} counts)")
    print(f"  AC RMS     : {ac_rms:.2f} counts ({ac_dbfs:.1f} dBFS) | Peak: {peak}")

    if smin == 0 and smax == 0:
        print("  Diagnosis  : FAIL — All zeros (check INMP441 VDD=3V3, GND, SCK=5, WS=6, SD=7)")
    elif smin == -1 and smax == -1:
        print("  Diagnosis  : FAIL — Stuck at -1 (0xFFFFFFFF / SD line pulled HIGH or floating)")
    elif ac_rms < 1.5 and peak < 8:
        print("  Diagnosis  : WARN — Flat signal (check L/R -> GND and SD wiring)")
    else:
        print("  Diagnosis  : PASS — Live dynamic INMP441 audio waveform captured!")


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture & verify Vortex One display + mic test")
    parser.add_argument("--port", default="/dev/ttyACM0", help="Serial port (default: /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument(
        "--out",
        default=str(Path(__file__).resolve().parent / "mic_test.wav"),
        help="Output WAV file path",
    )
    parser.add_argument("--timeout", type=float, default=60.0, help="Overall timeout in seconds (default: 60)")
    parser.add_argument(
        "--no-reset",
        action="store_true",
        help="Attach without resetting ESP32-S3 (useful when waiting to press BTN_TALK on already-booted firmware)",
    )
    args = parser.parse_args()

    print(f"[HOST] Opening {args.port} @ {args.baud} baud ...")
    try:
        ser = serial.Serial(args.port, args.baud, timeout=0.5)
    except serial.SerialException as exc:
        print(f"[HOST] Failed to open {args.port}: {exc}", file=sys.stderr)
        return 1

    if not args.no_reset:
        # Hardware reset via RTS so capture begins deterministically from boot
        ser.dtr = False
        ser.rts = True
        time.sleep(0.1)
        ser.rts = False
    else:
        ser.dtr = False
        ser.rts = False
        print("[HOST] Listening (no reset) — hold & release BTN_TALK to capture 1 WAV ...")

    in_wav = False
    expected_size = 0
    expected_crc = ""
    b64_lines: list[str] = []
    wav_done = False

    begin_re = re.compile(
        r"<<<VORTEX_WAV_BEGIN\s+size=(\d+)\s+rate=\d+\s+bits=\d+\s+ch=\d+\s+crc32=([0-9A-Fa-f]+)>>>"
    )
    end_re = re.compile(r"<<<VORTEX_WAV_END\s+crc32=([0-9A-Fa-f]+)>>>")

    deadline = time.time() + args.timeout
    try:
        while time.time() < deadline:
            raw = ser.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", errors="replace").rstrip("\r\n")

            if not in_wav:
                m_begin = begin_re.search(line)
                if m_begin:
                    expected_size = int(m_begin.group(1))
                    expected_crc = m_begin.group(2).upper()
                    in_wav = True
                    print(f"\n[HOST] Receiving WAV stream ({expected_size} bytes, CRC32={expected_crc}) ...")
                    continue
                print(line)
            else:
                m_end = end_re.search(line)
                if m_end:
                    in_wav = False
                    wav_done = True
                    print("[HOST] WAV stream finished.\n")
                    break
                if line.startswith("I (") or line.startswith("W (") or line.startswith("E ("):
                    print(line)
                elif line.strip():
                    b64_lines.append(line.strip())
    finally:
        ser.close()

    if not wav_done:
        print("[HOST] Timed out waiting for complete WAV test stream.", file=sys.stderr)
        return 2

    wav_bytes = base64.b64decode("".join(b64_lines))
    actual_crc = f"{zlib.crc32(wav_bytes) & 0xFFFFFFFF:08X}"

    print(f"[HOST] Decoded WAV size : {len(wav_bytes)} bytes (expected {expected_size})")
    print(f"[HOST] CRC32 verify     : {actual_crc} (expected {expected_crc})")

    if len(wav_bytes) != expected_size or actual_crc != expected_crc:
        print("[HOST] ERROR: Transfer checksum or size mismatch!", file=sys.stderr)
        return 3

    out_path = Path(args.out)
    out_path.write_bytes(wav_bytes)
    print(f"[HOST] Saved recording  : {out_path}")
    analyze_wav(out_path)
    print(f"\n[HOST] Listen locally   : aplay {out_path}   (or ffplay -autoexit {out_path})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
