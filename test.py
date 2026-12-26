"""Round-trip and corruption checks. Requires Python 3 and the flac CLI."""
import math
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile

tool = Path(sys.argv[1]).resolve()
raw_flags = ["--force-raw-format", "--endian=little", "--sign=signed"]


def run(*args, fail=False, env=None):
    result = subprocess.run(args, capture_output=True, env=env)
    expected = 1 if fail else 0
    if result.returncode != expected or b"Sanitizer" in result.stderr:
        raise RuntimeError(f"{args} returned {result.returncode}: {result.stderr!r}")
    return result


def metadata(flac):
    pos = 4
    blocks = []
    while True:
        kind = flac[pos]
        size = int.from_bytes(flac[pos + 1:pos + 4], "big")
        pos += 4
        blocks.append((kind & 127, flac[pos:pos + size]))
        pos += size
        if kind & 128:
            return blocks, flac[pos:]


def add_tags(flac):
    blocks, audio = metadata(flac)
    tags = ["TITLE=Звук 🎵", "ARTIST=One", "ARTIST=Two", "X-MY-TAG=001"]
    comment = struct.pack("<I", 4) + b"test" + struct.pack("<I", len(tags))
    for tag in tags:
        value = tag.encode()
        comment += struct.pack("<I", len(value)) + value
    items = [blocks[0], (4, comment), (2, b"TEST\x00\x01")]
    for kind in (3, 4):
        image = b"\xff\xd8" + bytes([kind]) + b"\xff\xd9"
        pic = struct.pack(">II", kind, 10) + b"image/jpeg"
        description = "Обложка".encode() if kind == 3 else b""
        pic += struct.pack(">I", len(description)) + description
        pic += struct.pack(">IIIII", 1, 1, 24, 0, len(image)) + image
        items.append((6, pic))
    output = bytearray(b"fLaC")
    for i, (kind, data) in enumerate(items):
        output.append(kind | (128 if i == len(items) - 1 else 0))
        output.extend(len(data).to_bytes(3, "big") + data)
    return bytes(output + audio)


def payloads(flac):
    blocks, _ = metadata(flac)
    result = []
    for kind, data in blocks:
        if kind == 4:
            data = data[4 + int.from_bytes(data[:4], "little"):]  # encoder vendor
        if kind in (2, 4, 5, 6):
            result.append((kind, data))
    return result


def fixture(d, bits, rate, frames, channels=2):
    raw = d / "input.raw"
    source = d / "исходный трек.flac"
    raw.write_bytes(frames)
    run("flac", "-s", "-f", "--no-padding", "--no-seektable", *raw_flags,
        f"--channels={channels}", f"--bps={bits}", f"--sample-rate={rate}", "-o", source, raw)
    return source


def roundtrip(d, bits, rate, samples, *, expect_cross=False):
    raw = b"".join(v.to_bytes(bits // 8, "little", signed=True) for pair in samples for v in pair)
    source = fixture(d, bits, rate, raw)
    original = add_tags(source.read_bytes())
    source.write_bytes(original)
    packed, restored = d / "track.zvell", d / "restored.flac"
    run(tool, "encode", source, packed)
    if expect_cross:
        data = packed.read_bytes()
        header = 28 + int.from_bytes(data[20:24], "little")
        assert data[4] == 6 and data[header + 4] >> 2 in (1, 2)
    run(tool, "decode", packed, restored)
    run("flac", "-s", "-t", restored)
    assert run("flac", "-s", "-d", "-c", *raw_flags, restored).stdout == raw
    result = restored.read_bytes()
    blocks, _ = metadata(result)
    assert [data for kind, data in blocks if kind == 1] == [bytes(8192)]
    assert [len(data) for kind, data in blocks if kind == 3] == [18]
    assert original[18:26] == result[18:26]  # rate, channels, depth, sample count
    assert payloads(original) == payloads(result)
    assert source.read_bytes() == original
    if len(sys.argv) > 2:
        bench = Path(sys.argv[2]).resolve()
        expected = b"".join(int.from_bytes(raw[i:i + bits // 8], "little", signed=True)
                            .to_bytes(4, sys.byteorder, signed=True)
                            for i in range(0, len(raw), bits // 8))
        assert run(bench, "--pcm", source, packed).stdout == expected * 2
    packed.unlink()
    restored.unlink()


def check_flac_export(d):
    rate = 8000
    frames = 21 * rate
    raw = random.Random(18).randbytes(frames * 6)
    source = fixture(d, 24, rate, raw)
    tagged = add_tags(source.read_bytes())
    # One non-CD track with index 01, followed by the lead-out.
    cue = bytes(395) + b"\x02" + struct.pack(">QB26xB", 0, 1, 1)
    cue += struct.pack(">QB3x", 0, 1) + struct.pack(">QB27x", frames, 255)
    extra = b"\x05" + len(cue).to_bytes(3, "big") + cue
    # Fill all remaining slots. Generated FLAC blocks need their own space.
    extra += b"\x02\x00\x00\x04TEST" * (1024 - 5)
    original = tagged[:42] + extra + tagged[42:]
    source.write_bytes(original)
    packed, restored = d / "indexed.zvell", d / "indexed.flac"
    run(tool, "encode", source, packed)
    run(tool, "decode", packed, restored)
    result = restored.read_bytes()
    assert payloads(result) == payloads(original)
    blocks, audio = metadata(result)
    assert [data for kind, data in blocks if kind == 1] == [bytes(8192)]
    table, = [data for kind, data in blocks if kind == 3]
    points = list(struct.iter_unpack(">QQH", table))
    assert len(points) == 3 and points[0][:2] == (0, 0)
    for i, (start, offset, length) in enumerate(points):
        target = i * 10 * rate
        assert start <= target < start + length
        assert audio[offset] == 255 and audio[offset + 1] & 0xfc == 0xf8
        tail = run("flac", "-sdc", *raw_flags, f"--skip={target}", restored)
        assert tail.stdout == raw[target * 6:]
    source.write_bytes(original[:42] + b"\x02\x00\x00\x04TEST" + original[42:])
    run(tool, "encode", source, d / "over-limit.zvell", fail=True)


def reject_bad_files(d):
    source = fixture(d, 16, 44100, bytes(4 * 8193))
    packed, restored = d / "track.zvell", d / "restored.flac"
    original = source.read_bytes()
    source.write_bytes(original + b"trailing junk")
    assert b"trailing" in run(tool, "encode", source, packed).stderr
    data = packed.read_bytes()
    run(tool, "encode", source, packed, fail=True)
    assert packed.read_bytes() == data
    run(tool, "decode", packed, source, fail=True)
    assert source.read_bytes() == original + b"trailing junk"
    header = 28 + int.from_bytes(data[20:24], "little")
    packet = int.from_bytes(data[header + 2:header + 4], "little") + 4
    cases = [data[:i] for i in (0, 1, 27, header, header + 3, -1)]
    cases += [data + b"\0", data[:header] + data[header + packet:],
              data[:header + packet] + data[header:]]
    for i in (0, 4, 6, 8, 12, 21, 28, header + 4, -1):
        damaged = bytearray(data)
        damaged[i] ^= 1
        cases.append(damaged)
    for damaged in cases:
        packed.write_bytes(damaged)
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()
    packed.unlink()
    # Unknown frame count defers the metadata checksum until finish.
    unknown = bytearray(add_tags(original))
    unknown[21] &= 0xf0
    unknown[22:26] = bytes(4)
    source.write_bytes(unknown)
    run(tool, "encode", source, packed)
    run(tool, "decode", packed, restored)
    result = restored.read_bytes()
    assert result[18:42] == original[18:42] and payloads(result) == payloads(unknown)
    assert [len(data) for kind, data in metadata(result)[0] if kind == 3] == [18]
    packed.unlink()
    restored.unlink()
    wrong_md5 = bytearray(original)
    wrong_md5[26] ^= 1
    for damaged in (wrong_md5, wrong_md5 + b"junk", original[:-1], original[:40]):
        source.write_bytes(damaged)
        run(tool, "encode", source, packed, fail=True)
        assert not packed.exists()
    mono = fixture(d, 16, 44100, bytes(400), channels=1)
    run(tool, "encode", mono, packed, fail=True)
    assert not packed.exists()


def crc32c(data):
    value = 0xffffffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82f63b78 if value & 1 else 0)
    return struct.pack("<I", value ^ 0xffffffff)


def check_picture_lengths(d):
    source = fixture(d, 24, 48000, bytes(6 * 1024))
    source.write_bytes(add_tags(source.read_bytes()))
    packed, restored = d / "image.zvell", d / "image.flac"
    run(tool, "encode", source, packed)
    original = packed.read_bytes()
    end = 28 + int.from_bytes(original[20:24], "little")
    mime = original.index(b"image/jpeg", 28, end)
    image = original.index(b"\xff\xd8", mime, end)
    second = original.index(b"\xff\xd8", image + 2, end)
    # Keep the CRC valid so each malformed length reaches the picture parser.
    # A bad second picture also exercises cleanup of the first borrowed image.
    for pos in (mime - 4, mime + len(b"image/jpeg"), image - 4, second - 4):
        data = bytearray(original)
        data[pos:pos + 4] = bytes([255]) * 4
        data[24:28] = crc32c(data[:24] + data[28:end])
        packed.write_bytes(data)
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()


def check_tags(d, encoder):
    source = fixture(d, 24, 48000, bytes(6 * 8193))
    source.write_bytes(add_tags(source.read_bytes()))
    first, edited, final = (d / name for name in ("in.zvell", "edit.zvell", "out.zvell"))
    run(encoder, "encode", source, first)
    original = first.read_bytes()
    run(encoder, "tag", first, edited, "title", "Музыка 🎵")
    tags = run(encoder, "tags", edited).stdout.decode().splitlines()
    assert tags == ["title=Музыка 🎵", "ARTIST=One", "ARTIST=Two", "X-MY-TAG=001"]
    run(encoder, "untag", edited, final, "Artist")
    assert run(encoder, "tags", final).stdout.decode().splitlines() == tags[::3]
    changed = final.read_bytes()
    assert original[28 + int.from_bytes(original[20:24], "little"):] == \
        changed[28 + int.from_bytes(changed[20:24], "little"):]
    decoded = d / "tags.flac"
    run(encoder, "decode", final, decoded)
    assert [b for b in payloads(decoded.read_bytes()) if b[0] != 4] == \
        [b for b in payloads(source.read_bytes()) if b[0] != 4]
    run(encoder, "tag", final, first, "ARTIST", "other", fail=True)
    assert first.read_bytes() == original
    for path in (edited, final, decoded):
        path.unlink()
    run(encoder, "tag", first, edited, "BAD=NAME", "x", fail=True)
    assert not edited.exists()
    first.write_bytes(original[:-1])
    run(encoder, "tag", first, edited, "TITLE", "x", fail=True)
    assert not edited.exists()
    damaged = bytearray(original)
    end = 28 + int.from_bytes(damaged[20:24], "little")
    p = damaged.index(b"TITLE=", 28, end)
    damaged[p - 4:p] = bytes([255]) * 4
    damaged[24:28] = crc32c(damaged[:24] + damaged[28:end])
    first.write_bytes(damaged)
    run(encoder, "tags", first, fail=True)
    run(encoder, "untag", first, edited, "TITLE", fail=True)
    assert not edited.exists()
    first.unlink()


def check_parallel(d, encoder):
    version = run(encoder, "--version").stdout.splitlines()[0]
    assert version.startswith(b"zvell ") and b"encode" in run(encoder, "--help").stdout
    rng = random.Random(3968)
    packed, restored = d / "parallel.zvell", d / "parallel.flac"
    for count in ("0", "-1", "3x", "999999999999999999999"):
        invalid = subprocess.run([encoder, "encode", "-j", count, "missing.flac", packed],
                                 capture_output=True)
        assert invalid.returncode == 2 and b"-j" in invalid.stderr and not packed.exists()
    for bits in (16, 24):
        # Wrap the worker queue, then flush a partial block.
        raw = rng.randbytes((3968 * 25 + 127) * 2 * (bits // 8))
        source = fixture(d, bits, 48000, raw)
        original = add_tags(source.read_bytes())
        source.write_bytes(original)
        reference = None
        for threads, options in ((1, ()), (2, ()), (3, ()), (4, ()),
                                 (1, ("-j5",)), (2, ("-j", "6"))):
            env = dict(os.environ, OMP_NUM_THREADS=str(threads), OMP_DYNAMIC="FALSE")
            report = run(encoder, "encode", *options, source, packed, env=env).stdout
            data = packed.read_bytes()
            assert data[:4] == b"ZVLG"
            assert version.endswith(f"(ZVLG v{data[4]})".encode())
            change = 100 * (len(data) / len(original) - 1)
            assert report.startswith(b'Encoded "') and f"{change:+.2f}%".encode() in report
            if reference is None:
                reference = data
            assert data == reference
            packed.unlink()
        # Missing STREAMINFO MD5 skips only the input digest, never the packet CRC.
        source.write_bytes(original[:26] + bytes(16) + original[42:])
        run(encoder, "encode", source, packed)
        assert packed.read_bytes() == reference
        source.write_bytes(original)
        refused = run(encoder, "encode", source, packed, fail=True)
        assert not refused.stdout and b"already exists" in refused.stderr
        assert packed.read_bytes() == reference
        report = run(encoder, "decode", packed, restored).stdout
        assert report.startswith(b'Decoded "')
        assert run("flac", "-sdc", *raw_flags, restored).stdout == raw
        assert payloads(restored.read_bytes()) == payloads(original)
        packed.unlink()
        restored.unlink()
        env = dict(os.environ, OMP_NUM_THREADS="4", OMP_DYNAMIC="FALSE")
        wrong = bytearray(original)
        wrong[26] ^= 1
        for damaged in (wrong, wrong + b"junk", original[:-1]):
            source.write_bytes(damaged)
            run(encoder, "encode", source, packed, env=env, fail=True)
            assert not packed.exists()
        # Exercise the delay search around its 2048-frame cutoff after LPC warmup.
        period = random.Random(251).randbytes(251 * 2 * (bits // 8))
        for frames in (2055, 2056, 2079, 2080, 3968):
            signal = (period * 16)[:frames * 2 * (bits // 8)]
            source = fixture(d, bits, 48000, signal)
            run(encoder, "encode", "-j1", source, packed)
            run(encoder, "decode", packed, restored)
            assert run("flac", "-sdc", *raw_flags, restored).stdout == signal
            packed.unlink()
            restored.unlink()


with tempfile.TemporaryDirectory() as work:
    directory = Path(work)
    rng = random.Random(23)
    for depth in (16, 24):
        limit = 1 << (depth - 1)
        for size in (1, 2, 23, 24, 25, 511, 512, 513, 4095, 4096, 4097, 8195):
            noise = [(rng.randrange(-limit, limit), rng.randrange(-limit, limit)) for _ in range(size)]
            roundtrip(directory, depth, 48000, noise)
        roundtrip(directory, depth, 44100, [(0, 0)] * 4097)
        roundtrip(directory, depth, 96000, [(-limit, limit - 1), (limit - 1, -limit)] * 3000)
        wave = [int((limit - 1) * math.sin(i / 73)) for i in range(12000)]
        roundtrip(directory, depth, 192000, zip(wave, wave[1:]))
        # A three-sample delay makes the two prediction errors strongly related.
        delay_rng = random.Random(8971)
        signal = []
        value = 0
        for i in range(4099):
            value = 7 * value // 8 + delay_rng.randrange(-limit // 8, limit // 8)
            signal.append(value)
        roundtrip(directory, depth, 48000, zip(signal, signal[3:]), expect_cross=True)
    check_flac_export(directory)
    reject_bad_files(directory)
    check_picture_lengths(directory)
    check_tags(directory, tool)
    check_parallel(directory, tool)
print("Passed 32 stereo round trips, 1-6 threads, metadata, corruption and overwrite checks")
