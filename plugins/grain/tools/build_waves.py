#!/usr/bin/env python3
"""Builds Waves.bin: the recorded and drawn wavetables of taw Grain.

The waves are single cycles from AKWF-FREE by Kristoffer Ekstrand (CC0 1.0), named in waves.txt with
the commit they're from. Only their spectra are kept (each harmonic's level, no phase): the plugin
gives every frame the same phases, so blending two frames never cancels. A byte a harmonic.

    python3 tools/build_waves.py [folder]    the folder keeps the downloads (default: a temporary one)

Python 3 with numpy. Same input, same output.

Waves.bin: the number of tables, then each table's number of frames (a byte each); then every frame
in order, 255 bytes: harmonics 1 to 255, 0 for silent, else 0.375 dB steps with 255 the loudest.
"""
import io
import pathlib
import sys
import tempfile
import urllib.request
import wave

import numpy as np

HARMONICS = 255
STEP_DB = 0.375

here = pathlib.Path(__file__).resolve().parent


def read(path):
    with wave.open(io.BytesIO(path.read_bytes())) as w:
        if w.getnchannels() != 1 or w.getsampwidth() != 2 or w.getnframes() != 600:
            raise SystemExit(f"{path}: expected 600 samples of 16-bit mono")
        return np.frombuffer(w.readframes(600), "<i2").astype(float)


def levels(samples):
    m = np.abs(np.fft.rfft(samples))[1 : HARMONICS + 1]
    db = 20.0 * np.log10(np.maximum(m / m.max(), 1e-9))
    b = np.round(255.0 + db / STEP_DB)
    return np.where(b < 1.0, 0.0, b).astype(np.uint8)


def main():
    keep = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp())
    base, tables = None, []

    for line in (here / "waves.txt").read_text().splitlines():
        line = line.split("#")[0].strip()
        if line.startswith("from "):
            base = line[5:].strip()
        elif line.startswith("table "):
            tables.append([])
        elif line:
            folder, numbers = line.split(":")
            for n in numbers.split():
                name = f"{folder}/{folder}_{n}.wav"
                file = keep / name
                if not file.exists():
                    file.parent.mkdir(parents=True, exist_ok=True)
                    with urllib.request.urlopen(f"{base}/{name}") as r:
                        file.write_bytes(r.read())
                tables[-1].append(levels(read(file)))

    out = bytes([len(tables)] + [len(t) for t in tables]) + b"".join(f.tobytes() for t in tables for f in t)
    (here.parent / "Waves.bin").write_bytes(out)
    print(f"{len(tables)} tables, {sum(len(t) for t in tables)} frames, {len(out)} bytes")


main()
