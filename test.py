"""Round-trip and corruption checks. Run with make check."""
import math
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import time

tool = Path(sys.argv[1]).resolve()
bench = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else tool.with_name("bench")
api = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else tool.with_name("test-seek")
raw_flags = ["--force-raw-format", "--endian=little", "--sign=signed"]


def run(*args, fail=False, env=None, cwd=None):
    result = subprocess.run(args, capture_output=True, env=env, cwd=cwd)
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


def add_tags(flac, mask=None):
    blocks, audio = metadata(flac)
    tags = ["TITLE=Звук 🎵", "ARTIST=One", "ARTIST=Two", "X-MY-TAG=001"]
    if mask:
        tags.append(f"WAVEFORMATEXTENSIBLE_CHANNEL_MASK={mask}")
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
    samples = list(samples)
    for channels in (1, 2):
        raw = b"".join(v.to_bytes(bits // 8, "little", signed=True)
                       for pair in samples for v in pair[:channels])
        check_roundtrip(d, bits, rate, raw, channels, expect_cross and channels == 2)


def check_roundtrip(d, bits, rate, raw, channels, expect_cross):
    source = fixture(d, bits, rate, raw, channels)
    original = add_tags(source.read_bytes())
    source.write_bytes(original)
    packed, restored = d / "track.zvell", d / "restored.flac"
    run(tool, "encode", source, packed)
    data = packed.read_bytes()
    assert data[6] == channels
    if expect_cross:
        header = 28 + int.from_bytes(data[20:24], "little")
        assert data[4] == 2 and data[header + 4] >> 2 in (1, 2)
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
    run(tool, "encode", "--exact", source, d / "no-free-block.zvell", fail=True)
    assert not (d / "no-free-block.zvell").exists()
    for i, (start, offset, length) in enumerate(points):
        target = i * 10 * rate
        assert start <= target < start + length
        assert audio[offset] == 255 and audio[offset + 1] & 0xfc == 0xf8
        tail = run("flac", "-sdc", *raw_flags, f"--skip={target}", restored)
        assert tail.stdout == raw[target * 6:]
    source.write_bytes(original[:42] + b"\x02\x00\x00\x04TEST" + original[42:])
    run(tool, "encode", source, d / "over-limit.zvell", fail=True)


def reject_bad_files(d, channels):
    source = fixture(d, 16, 44100, bytes(2 * channels * 8193), channels)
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


def check_matrix(d):
    run(api, "--fixtures", cwd=d)
    masks = ("0x8", "0x30", "0x7", "0x5003", "0x607", "0x60F", "0x70F", "0x63F")
    packed, restored = d / "matrix.zvell", d / "matrix.flac"
    for channels, mask in enumerate(masks, 1):
        for bits in range(4, 33):
            source = d / f"input-{channels}-{bits}.flac"
            original = add_tags(source.read_bytes(), mask)
            source.write_bytes(original)
            run(tool, "encode", "-j1", source, packed)
            data = packed.read_bytes()
            assert data[4:7] == bytes([2, bits, channels])
            packed.unlink()
            run(tool, "encode", "-j3", source, packed)
            assert packed.read_bytes() == data
            run(tool, "decode", packed, restored)
            result = restored.read_bytes()
            assert original[18:42] == result[18:42]  # rate, format, length and PCM digest
            assert payloads(original) == payloads(result)
            run("flac", "-st", restored)
            # Raw output from flac is limited to 8, 16, 24 or 32 bits.
            pcm = run(bench, "--pcm", source).stdout
            assert len(pcm) == (3968 + 129) * channels * 4
            assert run(bench, "--pcm", packed, restored).stdout == pcm * 2
            packed.unlink()
            restored.unlink()
            run(tool, "encode", "--exact", "-j2", source, packed)
            run(tool, "decode", packed, restored)
            assert restored.read_bytes() == original
            packed.unlink()
            restored.unlink()


def crc32c(data):
    value = 0xffffffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82f63b78 if value & 1 else 0)
    return struct.pack("<I", value ^ 0xffffffff)


def check_flac_exact(d):
    source, packed, restored = d / "in.flac", d / "exact.zvell", d / "exact.flac"
    edited, raw = d / "changed.zvell", d / "exact.raw"
    # Different predictors, wasted low bits, variable last blocks, seek points and padding.
    signal = [int(12345 * math.sin(i / 31)) * 4 for i in range(25001)]
    raw.write_bytes(b"".join(struct.pack("<ii", a, b) for a, b in zip(signal, signal[1:])))
    for level, block in (("-0", 192), ("-5", 1024), ("-8", 4096)):
        run("flac", "-sf", level, "-b", str(block), "--seekpoint=1000", "--padding=89",
            *raw_flags, "--channels=2", "--bps=32", "--sample-rate=44100", "-o", source, raw)
        run(tool, "encode", "-j", "1", "--exact", source, packed)
        original = source.read_bytes()
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == original
        run("flac", "-st", restored)
        packed.unlink()
        restored.unlink()

    # Unknown total sample count, with and without a Vorbis comment.
    audio = metadata(original)[1]
    head = original[:21] + bytes([original[21] & 0xf0]) + bytes(4) + original[26:42]
    for content in (add_tags(head + original[42:]), b"fLaC\x80" + head[5:] + audio):
        source.write_bytes(content)
        run(tool, "encode", "--exact", source, packed)
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == content
        restored.unlink()
        run(tool, "tag", packed, edited, "TITLE", "Changed")
        run(tool, "decode", edited, restored)
        assert b"TITLE=Changed" in restored.read_bytes()
        assert metadata(restored.read_bytes())[1] == audio
        run("flac", "-st", restored)
        data = packed.read_bytes()
        for path in (packed, edited, restored):
            path.unlink()

    # Correct outer CRC, incorrect STREAMINFO, frame size, sample count, sync or CRC-16.
    end = 28 + int.from_bytes(data[20:24], "little")
    start = data.index(b"zvF1fLaC") + 4
    for pos in (start + 18, start + 42, start + 46, start + 47, end - 2):
        bad = bytearray(data)
        bad[pos] ^= 1
        bad[24:28] = crc32c(bad[:24] + bad[28:end])
        packed.write_bytes(bad)
        assert b"exact FLAC" in run(tool, "decode", packed, restored, fail=True).stderr
        assert not restored.exists()
    packed.unlink()
    source.write_bytes(original + b"trailer")
    assert b"preserved trailing" in run(tool, "encode", "--exact", source, packed).stderr
    run(tool, "decode", packed, restored)
    assert restored.read_bytes() == source.read_bytes()
    packed.unlink()
    restored.unlink()
    no_digest = original[:26] + bytes(16) + original[42:]
    wrong_digest = original[:30] + b"bad" + original[33:]
    for invalid in (original[:-1], wrong_digest, wrong_digest + b"junk", no_digest + b"junk",
                    head + original[42:] + b"junk"):
        source.write_bytes(invalid)
        run(tool, "encode", "--exact", source, packed, fail=True)
        assert not packed.exists()


def check_output_errors(d):
    if Path("/dev/full").exists():
        with open("/dev/full", "wb") as full:
            for option in ("--version", "--help"):
                result = subprocess.run([tool, option], stdout=full, stderr=subprocess.PIPE)
                assert result.returncode == 1 and b"Sanitizer" not in result.stderr
    if not hasattr(os, "mkfifo"):
        return
    # Hold the first reader at a partial header while a retry completes.
    fifo, out, packed = d / "input.fifo", d / "retry.wav", d / "retry.zvell"
    raw = struct.pack("<hh", 5, -5)
    run(tool, "encode", fixture(d, 16, 48000, raw), packed)
    os.mkfifo(fifo)
    first = subprocess.Popen([tool, "decode", fifo, out], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 10
        while True:
            try:
                fd = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
                break
            except OSError:
                if first.poll() is not None or time.monotonic() >= deadline:
                    raise
                time.sleep(0.01)
        with os.fdopen(fd, "wb", buffering=0) as writer:
            writer.write(packed.read_bytes()[:12])
            assert not out.exists()
            run(tool, "decode", packed, out)
            saved = out.read_bytes()
        _, error = first.communicate(timeout=10)
        assert first.returncode == 1 and b"Sanitizer" not in error
        assert saved.endswith(raw) and out.read_bytes() == saved and not list(d.glob(".zvell-*"))
    finally:
        if first.poll() is None:
            first.kill()
            first.wait()
    for path in (fifo, out, packed):
        path.unlink()


def check_flac_comments(d):
    raw = struct.pack("<8h", -32768, 32767, 1, -1, 0, 0, -2, 2)
    source = fixture(d, 16, 48000, raw)
    original = source.read_bytes()
    audio = metadata(original)[1]
    packed, back, wave = d / "comments.zvell", d / "comments.flac", d / "comments.wav"
    edited, removed = d / "edited.zvell", d / "removed.zvell"

    def comment(vendor, fields):
        body = struct.pack("<I", len(vendor)) + vendor + struct.pack("<I", len(fields))
        return body + b"".join(struct.pack("<I", len(x)) + x for x in fields)

    def write(blocks):
        with source.open("wb") as f:
            f.write(original[:42])
            for i, (kind, body) in enumerate(blocks):
                last = i == len(blocks) - 1
                f.write(struct.pack(">I", ((kind | (128 if last else 0)) << 24) | len(body)))
                f.write(body)
            f.write(audio)

    # Even a complete copy of our FLAC recipe can be ordinary user data.
    source.write_bytes(b"fLaC\x80" + original[5:42] + audio)
    run(tool, "encode", "--exact", source, packed)
    data = packed.read_bytes()
    recipe = data[32:28 + int.from_bytes(data[20:24], "little")]
    assert recipe.startswith(b"zvF1fLaC")
    packed.unlink()
    fields = [b"TITLE=One", b"ARTIST=A", b"X=", b"ARTIST=B", b"title=Two"]
    apps = [(2, b"zvW1"), (2, b"zvW2\x00"), (2, recipe)]
    split = [(4, comment(b"First", fields[:2])), *apps, (4, comment(b"Last", fields[2:]))]
    for args in ([], ["--exact"]):
        write(split)
        run(tool, "encode", *args, source, packed)
        assert run(tool, "tags", packed).stdout.splitlines() == fields
        run(tool, "decode", packed, wave)
        assert wave.read_bytes().endswith(raw)
        run(tool, "decode", packed, back)
        if args:
            assert source.read_bytes() == back.read_bytes()
        else:
            assert payloads(back.read_bytes()) == [(4, comment(b"", fields)[4:]), *apps]
        back.unlink()
        run(tool, "tag", packed, edited, "TITLE", "New")
        assert run(tool, "tags", edited).stdout.splitlines() == [b"TITLE=New", *fields[1:4]]
        run(tool, "untag", edited, removed, "artist")
        run(tool, "decode", removed, back)
        blocks, frames = metadata(back.read_bytes())
        assert [x for x in blocks if x[0] == 2] == apps
        if args:
            assert frames == audio and blocks[1:] == [
                (4, comment(b"First", [b"TITLE=New"])), *apps, (4, comment(b"Last", [b"X="]))]
        assert run(tool, "tags", removed).stdout == b"TITLE=New\nX=\n"
        assert run("flac", "-sdc", *raw_flags, back).stdout == raw
        for path in (packed, back, wave, edited, removed):
            path.unlink()

    # No room to replace the one-byte vendor or to merge another field.
    full = comment(b"A", [b"T=" + b"x" * (0xffffff - 15)])
    write([(4, full)])
    run(tool, "encode", source, packed)
    run(tool, "decode", packed, back)
    assert [b for k, b in metadata(back.read_bytes())[0] if k == 4] == [full]
    packed.unlink()
    back.unlink()
    write([(4, full), (4, comment(b"", [b"X="]))])
    run(tool, "encode", source, packed, fail=True)
    assert not packed.exists()
    run(tool, "encode", "--exact", source, packed)
    run(tool, "decode", packed, back)
    compare_files(source, back)
    for path in (source, packed, back):
        path.unlink()


def check_streamed_flac(d):
    source = fixture(d, 16, 44100, bytes(4 * 8133))
    original = add_tags(source.read_bytes())
    packed, restored = d / "big.zvell", d / "back.flac"
    # Five independent APPLICATION blocks, larger in total than 64 MiB.
    length = 13 << 20
    with source.open("wb") as file:
        file.write(original[:42])
        for i in range(5):
            file.write(b"\x02" + length.to_bytes(3, "big") + b"TEST")
            file.seek(length - 5, 1)
            file.write(bytes([i + 1]))
        file.write(original[42:])
    for args in ([], ["--exact"]):
        run(tool, "encode", *args, source, packed)
        run(tool, "decode", packed, restored)
        run("flac", "-st", restored)
        if args:
            compare_files(source, restored)
        else:
            with source.open("rb") as a, restored.open("rb") as b:
                a.seek(42)
                b.seek(42)
                remaining = 5 * (length + 4)
                while remaining:
                    n = min(65536, remaining)
                    assert a.read(n) == b.read(n)
                    remaining -= n
        packed.unlink()
        restored.unlink()

    # Cross multiple zvF1 boundaries inside a verified trailer.
    with source.open("wb") as file:
        file.write(original)
        file.seek(64 << 20, 1)
        file.write(b"end")
    run(tool, "encode", "--exact", source, packed)
    run(tool, "decode", packed, restored)
    compare_files(source, restored)
    for path in (source, packed, restored):
        path.unlink()


def without_wave_source(data):
    # Simulate files written before the original fmt and padding were saved.
    end = 28 + int.from_bytes(data[20:24], "little")
    pos = data.index(b"zvW2", 28, end)
    assert data[pos - 4] == 0x82
    meta = data[28:pos - 4] + data[pos + int.from_bytes(data[pos - 3:pos], "big"):end]
    header = data[:20] + struct.pack("<I", len(meta))
    return header + crc32c(header + meta) + meta + data[end:]


def wave_file(channels, bits, floating, mask, raw, *, width=None):
    width = width or (bits + 7) // 8
    align = width * channels
    kind = 3 if floating else 1
    fmt = struct.pack("<HHIIHH", kind if mask is None else 0xfffe, channels,
                      48000, 48000 * align, align, width * 8)
    if mask is not None:
        fmt += struct.pack("<HHII", 22, bits, mask, kind)
        fmt += bytes.fromhex("00001000800000aa00389b71")
    chunks = b"fmt " + struct.pack("<I", len(fmt)) + fmt
    if floating:
        chunks += b"fact" + struct.pack("<II", 4, len(raw) // align)
    chunks += b"data" + struct.pack("<I", len(raw)) + raw + bytes(len(raw) % 2)
    return b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks


def check_wave(d):
    source, packed, restored = d / "input.WAV", d / "wave.zvell", d / "out.wave"
    edited, flac = d / "wave-tag.zvell", d / "wave.flac"
    rng = random.Random(72)
    for channels in range(1, 13):
        mask = {8: 0x503f, 12: 0x2d63f}.get(channels, 0)
        for floating, bits in [(False, n) for n in range(4, 33)] + [(True, 32), (True, 64)]:
            step = (bits + 7) // 8
            frames = 3969 if floating or bits in (8, 24, 32) else 129
            raw = bytearray(rng.randbytes(frames * channels * step))
            if bits % 8:
                pad = (1 << (8 - bits % 8)) - 1
                raw[::step] = bytes(v & ~pad for v in raw[::step])
            if floating:
                edge = ([0x80000000, 0x7f800012, 0xffc000ff, 1, 0xff800000] if bits == 32 else
                        [0x8000000000000000, 0x7ff0000000000001, 0xfff8000012345678, 1, 0xfff0000000000000])
                raw[:5 * step] = b"".join(v.to_bytes(step, "little") for v in edge)
            original = wave_file(channels, bits, floating, mask, raw)
            source.write_bytes(original)
            run(tool, "encode", "-j1", source, packed)
            data = packed.read_bytes()
            assert data[4:7] == bytes([2, bits, channels]) and (data[7] & 2) == 2 * floating
            assert struct.unpack_from("<IQ", data, 8) == (48000, frames)
            if not floating and channels == 1:
                # Check signedness and left alignment independently of WAV export.
                values = (int.from_bytes(raw[i:i + step], "little", signed=step > 1)
                          for i in range(0, len(raw), step))
                expected = b"".join(struct.pack("=i", (v - (128 if step == 1 else 0)) >> (step * 8 - bits))
                                    for v in values)
                assert run(bench, "--pcm", packed).stdout == expected
            packed.unlink()
            run(tool, "encode", "-j3", source, packed)
            assert data == packed.read_bytes()
            run(tool, "decode", packed, restored)
            assert restored.read_bytes() == original
            restored.unlink()
            if floating or (channels > 8 and bits == 16):
                assert b".wav" in run(tool, "decode", packed, flac, fail=True).stderr
                assert not flac.exists()
                run(tool, "tag", packed, edited, "TITLE", "Test")
                run(tool, "decode", edited, restored)
                assert restored.read_bytes() == original
                restored.unlink()
                edited.unlink()
            packed.unlink()

    # Same interleaved data, different speakers. Preserve the mask through FLAC too.
    samples = rng.randbytes(24 * 257)
    for mask in (0x63f, 0x560f, 0x503f):
        original = wave_file(8, 24, False, mask, samples)
        source.write_bytes(original)
        run(tool, "encode", source, packed)
        run(tool, "decode", packed, flac)
        run(tool, "encode", flac, edited)
        run(tool, "decode", edited, restored)
        assert restored.read_bytes() == original
        for path in (packed, flac, edited, restored):
            path.unlink()

    # FLAC accepts a partial mask. WAV export must not invent speaker positions.
    source.write_bytes(wave_file(4, 16, False, 0, bytes(32)))
    run(tool, "encode", source, packed)
    for value in ("0x3", "0x40000", "0x1F", "x", "0x"):
        run(tool, "tag", packed, edited, "waveformatextensible_channel_mask", value)
        run(tool, "decode", edited, restored, fail=True)
        assert not restored.exists()
        if value == "0x3":
            run(tool, "decode", edited, flac)
            assert b"waveformatextensible_channel_mask=0x3" in flac.read_bytes()
            flac.unlink()
        edited.unlink()
    packed.unlink()

    # Plain PCM and IEEE float, and left-aligned 24-bit values in 32-bit slots.
    for bits, floating in ((8, False), (16, False), (32, True), (64, True), (24, False)):
        raw = rng.randbytes(2 * (bits // 8) * (3968 * 14 + 1))
        if bits == 24:
            padded = bytearray(len(raw) // 3 * 4)
            for i in range(3):
                padded[1+i::4] = raw[i::3]
            source.write_bytes(wave_file(2, 24, False, 3, padded, width=4))
        else:
            source.write_bytes(wave_file(2, bits, floating, None, raw))
        run(tool, "encode", "-j3", source, packed)
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == source.read_bytes()
        restored.unlink()
        packed.write_bytes(without_wave_source(packed.read_bytes()))
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == wave_file(2, bits, floating, 3, raw)
        packed.unlink()
        restored.unlink()

    valid = wave_file(2, 16, False, 3, bytes(4))
    cases = [valid[:-1], valid + b"x", wave_file(1, 16, False, 3, bytes(2)),
             wave_file(2, 16, False, 3, bytes(3)), wave_file(1, 16, True, 4, bytes(2)),
             wave_file(1, 20, False, 4, b"\x01\0\0"), wave_file(13, 16, False, 0, bytes(26))]
    for i in (0, 8, 16, 20, 28, 32, 36, 44, 49, 64):
        bad = bytearray(valid)
        bad[i] ^= 1
        cases.append(bad)
    for bad in cases:
        source.write_bytes(bad)
        run(tool, "encode", source, packed, fail=True)
        assert not packed.exists()


def check_wave_chunks(d):
    source, packed, restored = d / "meta.wav", d / "meta.zvell", d / "back.wav"
    edited, flac, again = d / "meta-edit.zvell", d / "meta.flac", d / "again.zvell"
    forced = d / "forced.RF64"

    def chunk(name, body):
        return name + struct.pack("<I", len(body)) + body + b"\x91" * (len(body) % 2)

    # Odd-sized audio, nonzero metadata padding, repeated and unknown chunks.
    plain = wave_file(1, 8, False, 4, b"\x00\x80\xff")
    before = chunk(b"JUNK", b"x") + chunk(b"bext", bytes(602))
    middle = chunk(b"LIST", b"INFO" + chunk(b"INAM", b"Test\0")) + chunk(b"iXML", b"<BWFXML/>")
    tail = chunk(b"cue ", struct.pack("<III4sIII", 1, 1, 0, b"data", 0, 0, 2))
    tail += chunk(b"id3 ", b"ID3\x03\0\0\0\0\0\0") + chunk(b"test", b"123") * 2
    front = before + plain[12:60] + middle
    body = front + plain[60:] + tail
    riff = b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WAVE" + body
    ds = struct.pack("<QQQI", 40 + len(body), 3, 3, 0)
    rf64 = b"RF64\xff\xff\xff\xffWAVE" + chunk(b"ds64", ds) + front
    rf64 += b"data\xff\xff\xff\xff" + plain[68:] + tail
    unknown = rf64[:36] + bytes(8) + rf64[44:]
    literal = unknown.replace(b"data\xff\xff\xff\xff", b"data\x03\0\0\0")
    ieee = wave_file(1, 32, True, None, bytes(4))
    body18 = chunk(b"fmt ", ieee[20:36] + bytes(2)) + ieee[48:]
    no_fact = b"RIFF" + struct.pack("<I", len(body18) + 4) + b"WAVE" + body18
    for content in (unknown, literal, no_fact, plain[:-1] + b"\x99"):
        source.write_bytes(content)
        run(tool, "encode", source, packed)
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == content
        packed.unlink()
        restored.unlink()
    source.write_bytes(riff)
    run(tool, "encode", source, packed)
    run(tool, "decode", packed, restored)
    assert restored.read_bytes() == riff
    restored.unlink()
    run(tool, "decode", packed, forced)
    assert forced.read_bytes() == rf64
    packed.unlink()
    run(tool, "encode", forced, packed)
    run(tool, "tag", packed, edited, "TITLE", "Other")
    run(tool, "decode", edited, restored)
    assert restored.read_bytes() == rf64
    restored.unlink()
    run(tool, "decode", edited, flac)
    run(tool, "encode", flac, again)
    run(tool, "decode", again, restored)
    assert restored.read_bytes() == rf64
    restored.unlink()

    # An intact outer CRC does not make an embedded chunk safe to emit.
    original = packed.read_bytes()
    end = 28 + int.from_bytes(original[20:24], "little")
    at = original.index(b"JUNK", 28, end)
    fmt = original.index(b"zvW2", 28, end)
    for offset in (4, 6, 8, 10, 20):
        bad = bytearray(original)
        bad[fmt + offset] ^= 0x80
        bad[24:28] = crc32c(bad[:24] + bad[28:end])
        packed.write_bytes(bad)
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()
    for pos, value in ((at - 1, b"\x04"), (at, b"fmt "), (at, b"ds64"),
                       (at, b"data"), (at + 4, b"\xff" * 4)):
        bad = bytearray(original)
        bad[pos:pos + len(value)] = value
        bad[24:28] = crc32c(bad[:24] + bad[28:end])
        packed.write_bytes(bad)
        assert b"stored WAV" in run(tool, "decode", packed, restored, fail=True).stderr
        assert not restored.exists()
    packed.unlink()
    for i in (4, 12, 16, 20, 28, 36, 44, 48 + len(front) + 4):
        bad = bytearray(rf64)
        bad[i] ^= 1
        source.write_bytes(bad)
        run(tool, "encode", source, packed, fail=True)
        assert not packed.exists()
    for bad in (rf64[:32], rf64[:-1], rf64 + b"x", rf64[:28] + b"\xff" * 8 + rf64[36:]):
        source.write_bytes(bad)
        run(tool, "encode", source, packed, fail=True)
        assert not packed.exists()

    # FFmpeg may count the final zero pad in ds64.dataSize. Preserve this
    # convention for new inputs and keep the canonical legacy export.
    for width in (1, 3):
        mono = wave_file(1, width * 8, False, 4, b"\xab" * (3 * width))
        ds = struct.pack("<QQQI", len(mono) + 28, 3 * width, 3, 0)
        expected = b"RF64\xff\xff\xff\xffWAVE" + chunk(b"ds64", ds) + mono[12:64] + b"\xff" * 4 + mono[68:]
        padded = bytearray(expected)
        padded[28] += 1
        source.write_bytes(padded)
        run(tool, "encode", source, packed)
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == padded
        restored.unlink()
        packed.write_bytes(without_wave_source(packed.read_bytes()))
        run(tool, "decode", packed, restored)
        assert restored.read_bytes() == expected
        packed.unlink()
        restored.unlink()
        padded[-1] = 1
        source.write_bytes(padded)
        run(tool, "encode", source, packed, fail=True)
        assert not packed.exists()

    # Split the next chunk header across the 24-bit APPLICATION length boundary.
    # A nonstandard fact payload must survive without a second generated fact.
    floating = wave_file(1, 32, True, 4, bytes(4))
    body = floating[12:60] + chunk(b"ID3 ", bytes(0xffffff - 5 - 8 - 4))
    body += chunk(b"fact", struct.pack("<I", 1) + b"extra") + floating[72:]
    source.write_bytes(b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WAVE" + body)
    run(tool, "encode", source, packed)
    run(tool, "decode", packed, restored)
    assert restored.read_bytes() == source.read_bytes()
    packed.unlink()
    restored.unlink()

    # One chunk alone exceeds the old aggregate limit. Retag without losing it.
    with source.open("wb") as file:
        file.write(b"RIFF" + struct.pack("<I", len(plain) + (64 << 20)) + plain[8:])
        file.write(b"JUNK" + struct.pack("<I", 64 << 20))
        file.truncate(file.tell() + (64 << 20))
    run(tool, "encode", source, packed)
    edited = d / "large-edit.zvell"
    run(tool, "tag", packed, edited, "TITLE", "Test")
    run(tool, "decode", edited, restored)
    compare_files(source, restored)
    for path in (packed, edited, restored):
        path.unlink()


def compare_files(a, b):
    with a.open("rb") as left, b.open("rb") as right:
        while chunk := left.read(1 << 20):
            assert right.read(len(chunk)) == chunk
        assert not right.read(1)


def sparse_rf64(path, count, size):
    plain = wave_file(1, 8, False, 4, b"\x00\x80\xff")
    total = len(plain) + 36 + count * (8 + size)
    with path.open("wb") as file:
        file.write(b"RF64\xff\xff\xff\xffWAVEds64\x1c\0\0\0")
        file.write(struct.pack("<QQQI", total - 8, 3, 3, 0))
        file.write(plain[12:64] + b"\xff" * 4 + plain[68:])
        for i in range(count):
            file.write(b"JUNK" + struct.pack("<IB", size, i + 1))
            file.seek(size - 2, 1)
            file.write(bytes([255 - i]))
        assert file.tell() == total


def check_large_metadata(d):
    source, packed, restored = d / "huge.wav", d / "huge.zvell", d / "huge-back.wav"
    # Too many fragments. Reject before copying even the first one.
    sparse_rf64(source, 17, 1 << 30)
    assert b"1024" in run(tool, "encode", source, packed, fail=True).stderr
    assert not packed.exists()
    sparse_rf64(source, 5, 2 << 30)
    run(tool, "encode", "-j1", source, packed)
    with packed.open("rb") as file:
        h = file.read(28)
    assert h[4] == 2 and h[7] & 4
    frames, low = struct.unpack_from("<QI", h, 12)
    assert (frames & ((1 << 36) - 1)) == 3
    size = ((frames >> 36) << 32) | low
    assert (10 << 30) < size < (10 << 30) + 8192
    run(tool, "decode", packed, restored)
    compare_files(source, restored)
    for path in (source, packed, restored):
        path.unlink()
    print("Passed byte-exact RF64 with 10 GiB of metadata")


def check_large_wave(d):
    # Keep the input sparse. Its audio fits RIFF even with an extensible fmt,
    # but restoring the trailing metadata pushes the output over the limit.
    source, packed, restored = d / "large.wav", d / "large.zvell", d / "large-back.wav"
    frames = (1 << 28) - 5
    size = 16 * frames
    tail = b"iXML" + struct.pack("<I", 9) + b"<BWFXML/>\0"
    header = bytearray(wave_file(2, 64, True, None, b""))
    struct.pack_into("<I", header, 4, len(header) - 8 + size + len(tail))
    struct.pack_into("<I4sI", header, len(header) - 12, frames, b"data", size)
    with source.open("wb") as file:
        file.write(header)
        file.write(struct.pack("<dd", -0.0, 0.125))
        file.seek(len(header) + size - 16)
        file.write(struct.pack("<dd", 0.25, -0.5) + tail)
    run(tool, "encode", "-j2", source, packed)
    run(tool, "decode", packed, restored)
    with source.open("rb") as a, restored.open("rb") as b:
        while chunk := a.read(1 << 20):
            assert b.read(len(chunk)) == chunk
        assert not b.read(1)
    restored.unlink()
    packed.write_bytes(without_wave_source(packed.read_bytes()))
    run(tool, "decode", packed, restored)
    total = restored.stat().st_size
    assert source.stat().st_size < 1 << 32 < total
    with source.open("rb") as a, restored.open("rb") as b:
        assert b.read(20) == b"RF64\xff\xff\xff\xffWAVEds64\x1c\0\0\0"
        assert struct.unpack("<QQQI", b.read(28)) == (total - 8, size, frames, 0)
        assert b.read(48) == wave_file(2, 64, True, 3, b"")[12:60]
        assert b.read(20) == header[-20:-4] + b"\xff" * 4
        a.seek(len(header))
        while chunk := a.read(1 << 20):
            assert b.read(len(chunk)) == chunk
        assert not b.read(1)
    again = d / "large-again.zvell"
    run(tool, "encode", "-j2", restored, again)
    first, second = packed.read_bytes(), again.read_bytes()
    assert first[28 + int.from_bytes(first[20:24], "little"):] == second[28 + int.from_bytes(second[20:24], "little"):]
    restored.unlink()
    print("Passed byte-exact RIFF near 4 GiB, legacy RF64 promotion and RF64 reimport")


def check_v2_packets(d):
    # Independent Float64 example. Two one-frame blocks, six literal packets.
    header = bytes.fromhex("5a564c470240010280bb0000020000000000000000000000045d5ca4")
    audio = bytes.fromhex("""
        01000800ffffffffea4bd2dc 01000800ffffffff1446de2e 01000700ffffffe450fdc3
        01000800ff00f07fb9001404 01000800ff000000104b099d 01000700ff01002d73cc17
    """)
    packed, restored = d / "float.zvell", d / "float.wav"
    packed.write_bytes(header + audio)
    assert run(bench, "--pcm", packed).stdout == struct.pack("=QQ", 1 << 63, 0x7ff0000000000001)
    run(tool, "decode", packed, restored)
    raw = struct.pack("<QQ", 1 << 63, 0x7ff0000000000001)
    assert restored.read_bytes() == wave_file(1, 64, True, 4, raw)
    restored.unlink()
    h = header[:12] + struct.pack("<Q", 1 << 30) + header[20:24]
    packed.write_bytes(h + crc32c(h))
    # This now fits RF64, but its audio is missing. Remove the partial output.
    message = run(tool, "decode", packed, restored, fail=True).stderr
    assert b"Could not decode" in message and b"size limit" not in message
    assert not restored.exists()
    for bad in (audio[:-1], audio[12:24] + audio[:12] + audio[24:], audio[:35] * 2, audio + b"x"):
        packed.write_bytes(header + bad)
        run(tool, "decode", packed, restored, fail=True)
        run(tool, "untag", packed, restored, "TITLE", fail=True)
        assert not restored.exists()
    for version, bits, channels, flags in ((2, 64, 1, 0), (2, 24, 1, 2), (2, 32, 13, 2),
                                           (2, 64, 1, 6), (7, 32, 1, 2), (6, 16, 1, 2)):
        h = header[:4] + bytes([version, bits, channels, flags]) + header[8:24]
        packed.write_bytes(h + crc32c(h) + audio)
        run(tool, "tags", packed, fail=True)


    # Invalid size encodings, including a truncated extended stream.
    for version, flags, high in ((2, 0, 1), (6, 4, 1), (7, 4, 1), (2, 4, 5), (2, 4, 1)):
        h = header[:4] + bytes([version, 8 if version == 7 else 16, 1, flags])
        h += struct.pack("<IQI", 48000, high << 36, 0)
        packed.write_bytes(h + crc32c(h))
        run(tool, "tags", packed, fail=True)


def check_legacy_apps(d, example):
    # v6 and v7 used FLAC applications before ZVELL assigned these IDs.
    apps = [b"zvW1", b"zvF1" + bytes(33000), b"zvW2"]
    meta = b"".join(struct.pack(">I", 0x82000000 | len(body)) + body for body in apps)
    h = example[:20] + struct.pack("<I", len(meta))
    packed, edited = d / "old-apps.zvell", d / "v2-apps.zvell"
    packed.write_bytes(h + crc32c(h + meta) + meta + example[28:])
    run(tool, "tag", packed, edited, "TITLE", "Test")
    for path in (packed, edited):
        for suffix in ("flac", "wav"):
            out = d / ("old-apps." + suffix)
            run(tool, "decode", path, out)
            if suffix == "flac":
                assert [v for k, v in metadata(out.read_bytes())[0] if k == 2] == apps
                assert run(bench, "--pcm", out).stdout == run(bench, "--pcm", packed).stdout
            out.unlink()
    packed.unlink()
    edited.unlink()


def check_format_examples(d):
    # Hand-packed files from docs/format.md, independent of encoder decisions.
    stereo = bytes.fromhex("""
        5a564c47 06100200 44ac0000 0400000000000000 00000000 1969de7a
        03000c00 03 000101 0004110a efd2de5f
        01000900 ff ff7f0080 a9216ff8
    """)
    mono = bytes.fromhex("""
        5a564c47 06180100 80bb0000 0600000000000000 00000000 26256eaa
        04000800 00 0102ab 95bcadba
        02000b00 ff 000080ffff7f 9c45a9e2
    """)
    # Odd frame count, compact order-8 LPC, all four rANS rows and a final literal.
    ans = bytes.fromhex("""
        5a564c470610010180bb000001020000000000000000000097865793
        0102f80000898118d5a4ccb0dca04aebebb05d17b6d5012b3454c8666dd6579ba3582c5380d63c74
        c2dfd206df371f972052d613f76a9d68828402613580d8034de769acc8f576d781478169beb336c1
        ce93a81c2fa8ef76422352e330e9cdb7990e8e2c30b00c7f339ce0332a6518e5a175c1351347f362
        122b0fd5c888214a55f3cd25985817a53b47e64d6048a3749a5d79dba5d7f35c7706f246ff53d2c1
        c2ba79642257e44e43e3e49c79162560b66907bfb981b2997f4f86e8327b42138f9553d146b2af6c
        17a6fa5283221cc2184ed6c68963451a375daff19dbd90c85fa5a65bd5068d77b949de41f013820e
        0c0aff11110841216aa2409a
    """)
    packed, restored = d / "example.zvell", d / "example.flac"
    check_legacy_apps(d, stereo)
    examples = [
        (stereo, 2, [-1, 0, 0, 1, 3, -2, 32767, -32768]),
        (mono, 3, [-2, -1, 0, 1, -8388608, 8388607]),
        (ans, 2, [i % 7 - 3 for i in range(512)] + [32767]),
    ]
    # Local LPC8 with zero weights, then a single tap on the last residual.
    # At index 511 the wide residual 2**(bits+1)+1 must wrap to 1 before
    # the next group uses it. Its prediction at index 512 rounds to zero.
    local = [(bytes.fromhex("""
        5a564c470210010080bb00000102000000000000000000003c84bc110102cd0000c8a0ff7f0132c0
        30ca0e930406002081900cd2817811e0b8d8886009fa2a2a3041599a7929b8c968f848a1aa003200
        d1c07119590909491918a92a20f13c3a2140d9d9e27848c1889888d80990c851c101da023900b138
        7048c080f012b810b101d162d8511048d08488416128c0818071e0314059896128605188e0082088
        90283a022132394029789969289818619aa05042102a7822116008b1b862303971d8f0d99af20012
        5130099871f1b15940d142e8121110ba6839c1e0f842c80809d08728000000000096a92b31
    """), 2, [0] * 511 + [1, 0]), (bytes.fromhex("""
        5a564c470218010080bb0000010200000000000000000000314e3bca0102cd0000c8a0ff7f0132c0
        30ca0e93941f2ccf88a90cd2007818e0a1b8886809faa02a5041d29a512909c9f9f839f0aaa83200
        dac01a1900094a491018112af8083c3a914030d92878f1c13898e8d821901051d801220241001138
        28484180e0126810f001596292514048c28428412028c9812871d23111592161d860a988f008b988
        9a2828027932a9404078516919989161e8a06842522a4922f160b9b1e162813998d859d9e8f22812
        29300a9801f16859a9d1d0e8001171ba013918e038428108c1d0ff280000000000218d2220
    """), 3, [0] * 511 + [1, 0])]
    examples.extend(local)
    # The same two filters in both channels of a beta.1 stereo packet.
    for data, width, values in local:
        h = data[:4] + bytes([6, width * 8, 2]) + data[7:24]
        planes = data[33:-4] * 2
        p = struct.pack("<HHB", 513, 5 + len(planes), 0) + planes
        examples.append((h + crc32c(h) + p + crc32c(bytes(8) + p), width,
                         [x for x in values for _ in range(2)]))
    for data, width, values in examples:
        packed.write_bytes(data)
        run(tool, "decode", packed, restored)
        pcm = b"".join(x.to_bytes(width, "little", signed=True) for x in values)
        assert run("flac", "-sdc", *raw_flags, restored).stdout == pcm
        restored.unlink()
        for args in (("tag", "TITLE", "test"), ("untag", "TITLE")):
            upgraded = d / "v2.zvell"
            run(tool, args[0], packed, upgraded, *args[1:])
            assert upgraded.read_bytes()[4] == 2
            assert run(bench, "--pcm", upgraded).stdout == run(bench, "--pcm", packed).stdout
            upgraded.unlink()

    # Preserve the CRC so the decoder reaches the packet layout checks.
    invalid = [bytes([mode]) + mono[33:36] for mode in (1, 2, 3, 4, 8, 255)]
    invalid.append(bytes(16000))  # Larger than the mono decode buffer.
    # Four 20-bit residuals of +524287. Order 3 produces a value above 2^23-1.
    invalid.append(bytes([0, 3, 20]) + bytes.fromhex("fe ff ef ff ff") * 2)
    for body in invalid:
        packet = struct.pack("<HH", 4, 4 + len(body)) + body
        packed.write_bytes(mono[:28] + packet + crc32c(bytes(8) + packet) + mono[40:])
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()
    for count in (0, 3, 255):
        header = mono[:6] + bytes([count]) + mono[7:24]
        packed.write_bytes(header + crc32c(header) + mono[28:])
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()


def check_v7_packets(d):
    # One 25-bit block, two channels followed by a mono channel.
    # Each high packet has a matching signed one-bit packet.
    header = bytes.fromhex("5a564c47 07190300 80bb0000 0200000000000000 00000000 eaca03ff")
    a = bytes.fromhex("02001100 ff 000080ffff7f000000ffffff f038a544")
    b = bytes.fromhex("02000d00 ff 0000ffffffff0000 a2fad4f0")
    c = bytes.fromhex("02000b00 ff ffffff000000 3d721b0c")
    e = bytes.fromhex("02000800 00 000101 3c033f42")
    packed, restored = d / "layers.zvell", d / "layers.flac"
    expected = struct.pack("=6i", -16777216, 16777215, -1, 1, -2, 0)
    packed.write_bytes(header + a + b + c + e)
    check_legacy_apps(d, packed.read_bytes())
    run(tool, "decode", packed, restored)
    assert run(bench, "--pcm", packed, restored).stdout == expected * 2
    restored.unlink()

    def checked(index, body):
        return body + crc32c(struct.pack("<Q", index) + body)

    # A second block distinguishes the v7 and v2 strides in the packet CRC.
    h = header[:12] + struct.pack("<Q", 4) + header[20:24]
    second = b"".join(checked(2 * 8 + i, p[:-4]) for i, p in enumerate((a, b, c, e)))
    packed.write_bytes(h + crc32c(h) + a + b + c + e + second)
    for args in (("tag", "TITLE", "Test"), ("untag", "TITLE")):
        upgraded = d / "v2.zvell"
        run(tool, args[0], packed, upgraded, *args[1:])
        assert upgraded.read_bytes()[4] == 2
        assert run(bench, "--pcm", upgraded).stdout == expected * 2
        assert run(tool, "tags", upgraded).stdout == (b"TITLE=Test\n" if args[0] == "tag" else b"")
        upgraded.unlink()

    # Equal-sized high/low planes can never trade places. Also reject a
    # valid one-frame packet in a two-frame block, even with a valid CRC.
    short = checked(3, bytes.fromhex("01000700 ff 0000"))
    same = checked(2, e[:-4])
    packed.write_bytes(header + a + b + same + e)
    assert run(bench, "--pcm", packed).stdout == expected
    malformed = [a + b + c, a + b + e + same, a + b + c + short, a + b + c + e + e]
    for data in malformed:
        packed.write_bytes(header + data)
        run(tool, "decode", packed, restored, fail=True)
        run(tool, "tag", packed, d / "broken.zvell", "TITLE", "Test", fail=True)
        assert not restored.exists() and not (d / "broken.zvell").exists()
    # +1 fits the storage width, but is outside the one-bit signed domain.
    bad_low = checked(3, bytes.fromhex("02000900 ff 01000000"))
    packed.write_bytes(header + a + b + c + bad_low)
    run(tool, "decode", packed, restored, fail=True)
    for version, bits, channels in ((6, 25, 3), (7, 16, 2), (7, 3, 3), (7, 33, 3),
                                    (7, 25, 0), (7, 25, 9), (8, 25, 3)):
        h = header[:4] + bytes([version, bits, channels]) + header[7:24]
        packed.write_bytes(h + crc32c(h) + a + b + c + e)
        run(tool, "tags", packed, fail=True)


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
    for pos in (mime - 4, mime + len(b"image/jpeg"), image - 4, second - 4):
        data = bytearray(original)
        data[pos:pos + 4] = bytes([255]) * 4
        data[24:28] = crc32c(data[:24] + data[28:end])
        packed.write_bytes(data)
        run(tool, "decode", packed, restored, fail=True)
        assert not restored.exists()


def check_tags(d, encoder, channels):
    source = fixture(d, 24, 48000, bytes(3 * channels * 8193), channels)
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


def check_parallel(d, encoder, channels):
    version = run(encoder, "--version").stdout.splitlines()[0]
    assert version.startswith(b"zvell ") and b"encode" in run(encoder, "--help").stdout
    rng = random.Random(3968)
    packed, restored = d / "parallel.zvell", d / "parallel.flac"
    for count in ("0", "-1", "3x", "999999999999999999999"):
        invalid = subprocess.run([encoder, "encode", "-j", count, "missing.flac", packed],
                                 capture_output=True)
        assert invalid.returncode == 2 and b"-j" in invalid.stderr and not packed.exists()
    for bits in ((16, 24) if channels <= 2 else (8, 32)):
        # Wrap the worker queue, then flush a partial block.
        stride = channels * (bits // 8)
        raw = rng.randbytes((3968 * 25 + 127) * stride)
        source = fixture(d, bits, 48000, raw, channels)
        original = add_tags(source.read_bytes())
        source.write_bytes(original)
        reference = None
        for threads, options in ((1, ()), (2, ()), (3, ()), (4, ()),
                                 (1, ("-j5",)), (2, ("-j", "6"))):
            env = dict(os.environ, OMP_NUM_THREADS=str(threads), OMP_DYNAMIC="FALSE")
            report = run(encoder, "encode", *options, source, packed, env=env).stdout
            data = packed.read_bytes()
            assert data[:4] == b"ZVLG"
            assert b"(ZVLG v2)" in version and data[4] == 2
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
        period = random.Random(251).randbytes(251 * stride)
        for frames in (2055, 2056, 2079, 2080, 3968):
            signal = (period * 16)[:frames * stride]
            source = fixture(d, bits, 48000, signal, channels)
            run(encoder, "encode", "-j1", source, packed)
            run(encoder, "decode", packed, restored)
            assert run("flac", "-sdc", *raw_flags, restored).stdout == signal
            packed.unlink()
            restored.unlink()


with tempfile.TemporaryDirectory() as work:
    directory = Path(work)
    check_matrix(directory)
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
    check_output_errors(directory)
    check_flac_exact(directory)
    check_flac_comments(directory)
    check_streamed_flac(directory)
    check_format_examples(directory)
    check_v7_packets(directory)
    check_v2_packets(directory)
    check_wave(directory)
    check_wave_chunks(directory)
    if os.environ.get("ZVELL_TEST_LARGE") == "1":
        check_large_wave(directory)
        check_large_metadata(directory)
    check_picture_lengths(directory)
    for count in (1, 2, 8):
        reject_bad_files(directory, count)
        check_tags(directory, tool, count)
        check_parallel(directory, tool, count)
print("Passed 372 C and WAV formats, 232 FLAC formats, 64 extra round trips, v2/v6/v7 vectors, "
      "1-6 threads, byte-exact WAV/RF64 and FLAC, metadata, corruption and overwrite checks")
