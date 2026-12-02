#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Report format and aggregate levels for a local IN2010 microphone recording."""
import argparse
import math
import struct
import sys
import wave


def measure(reader, expected_frames):
    if (reader.getcomptype(), reader.getnchannels(), reader.getsampwidth(), reader.getframerate()) != (
        "NONE", 1, 2, 48000
    ):
        raise ValueError("expected uncompressed 48 kHz mono 16-bit PCM")
    declared = reader.getnframes()
    if expected_frames is not None and declared != expected_frames:
        raise ValueError(f"expected {expected_frames} frames, header reports {declared}")
    frames = peak = squares = 0
    low, high = 32767, -32768
    while chunk := reader.readframes(4096):
        if len(chunk) % 2:
            raise ValueError("truncated 16-bit sample")
        for (sample,) in struct.iter_unpack("<h", chunk):
            low = min(low, sample)
            high = max(high, sample)
            peak = max(peak, abs(sample))
            squares += sample * sample
        frames += len(chunk) // 2
    if not frames or frames != declared:
        raise ValueError(f"incomplete recording: declared {declared}, read {frames}")
    if low == high:
        raise ValueError(f"constant capture: all {frames} samples are {low}")
    rms = math.sqrt(squares / frames)
    return frames, peak, rms


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", help="local WAVE file; only aggregate values are printed")
    parser.add_argument("--expected-frames", type=int)
    args = parser.parse_args()
    with wave.open(args.file, "rb") as reader:
        frames, peak, rms = measure(reader, args.expected_frames)
    print(f"48000 Hz mono PCM16: {frames} frames, {frames * 2} audio bytes, {frames / 48000:.3f} s")
    print(f"Peak {peak}, RMS {rms:.1f} ({20 * math.log10(rms / 32768):.1f} dBFS)")


if __name__ == "__main__":
    try:
        main()
    except (OSError, EOFError, ValueError, wave.Error) as exc:
        sys.exit(f"Capture check failed: {exc}")
