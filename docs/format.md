[ZVELL](../README.md) · 🇬🇧 English · [🇷🇺 Русский](format.ru.md)

# ZVLG v2 binary format

All new files use v2. The labels v6 and v7 refer to earlier builds. All three use the same packet decoder.

## Conventions

Indices start at zero. `[a,b)` excludes b. Integers default to unsigned little-endian. `bits(k)` reads k bits low bit first, starting at bit 0 of the first byte. `bits(0) = 0`.
Unary q is q zeros followed by one. Align by consuming zeros up to the next byte boundary. Reject truncated fields, nonzero padding or any violated bound.
- Decode a folded integer with `unfold(u) = u/2` for even u and `-(u+1)/2` for odd u.
- Right shifts round down. `round(x,s) = (x + (2^s >> 1)) >> s`. Use signed 64-bit arithmetic for prediction. Here `^` denotes exponentiation.
- For packet width b, `wrap(x) = ((x + 2^b) mod 2^(b+1)) - 2^b` with nonnegative remainder.

## File header and metadata

| Offset | Bytes | Meaning |
|---:|---:|---|
| 0 | 4 | ASCII `ZVLG` |
| 4 | 1 | Version 2. The only other accepted values are legacy versions 6 and 7 |
| 5 | 1 | Bit depth B. Signed integer 4…32, or IEEE 754 binary32 or binary64 at 32 or 64 bits |
| 6 | 1 | Channel count N, 1…12 |
| 7 | 1 | Bit 0 allows compact LPC coefficients. Bit 1 selects IEEE 754. Bit 2 is set exactly when H > 0 and is valid only in v2. Bits 3–7 must be zero |
| 8 | 4 | Sample rate in Hz, 1 through 1,048,575 |
| 12 | 8 | Low 36 bits give frame count F. Each frame has N samples. Bits 36–63 give H, zero for legacy versions |
| 20 | 4 | Low word L of the metadata length. Compute `M = H × 2^32 + L` in 64 bits. Reject M above 1,024 × (4 + 0xffffff) bytes |
| 24 | 4 | CRC-32C of bytes [0,24) followed by bytes [28,28+M) |

Legacy v6 and v7 require integers and N ≤ 8. Require v6 for N ≤ 2 with B in {16,24}, v7 for other legacy combinations.

For CRC-32C start with 0xffffffff. XOR each byte into the low byte, then perform eight one-bit right shifts.
After each shift XOR with 0x82f63b78 if a one shifted out. Complement the final 32 bits. ASCII `123456789` gives 0xe3069283. Audio starts at 28+M.
Read up to 1,024 blocks to exactly M bytes. Each has `0x80 | type`, a **big-endian** 24-bit payload length and that many bytes. FLAC types are 2 (application), 4 (Vorbis comments), 5 (cue sheet) and 6 (picture).
Type 4 contains a vendor string, field count and UTF-8 `NAME=value` strings. Each string starts with its length in bytes. Lengths and count are little-endian u32. Keep fields in order across blocks, including duplicates.
The [WAVEFORMATEXTENSIBLE_CHANNEL_MASK](https://www.rfc-editor.org/rfc/rfc9639.html#section-8.6.2) field assigns speakers in ascending bit order. If absent, use [FLAC order](https://www.rfc-editor.org/rfc/rfc9639.html#section-9.1.3) for N ≤ 8. Above eight channels the default is unassigned.
In v2, type 126 (`0xfe`) stores a literal FLAC application with ID `zvF1`, `zvW1` or `zvW2`. Export it as type 2 with the same payload. In v6/v7 all applications are literal. Use type 126 for these three IDs when upgrading to v2.
Type 2 payloads starting with ASCII `zvW1` carry one position byte followed by raw WAV chunks. Position 3 with no bytes after it marks an RF64 source and may appear once.
Other positions occur in nondecreasing order. Concatenate fragments per position (0 before `fmt `, 1 between `fmt ` and `data`, 2 after padded `data`). Each fragment has 1…16,777,210 bytes. Only the last per position may be shorter than the maximum.
Each run contains complete chunks (four-byte ID, u32 length, payload and one pad byte for odd lengths). Preserve all bytes. Reject embedded `fmt `, `data` and `ds64`. See [`zvW2` and `zvF1`](cli.md#container-metadata) for exact restoration. Audio-only readers can skip these blocks after checking the header CRC.

## Blocks and packets

Each block covers n frames. Process channels in pairs (0,1), (2,3) and so on. An odd last channel stands alone.
Each packet has C = 2 or 1 channels. Read ceil(B/24) consecutive packets per pair or singleton, most significant bits first.
Packet i within a pair (from zero) has precision d = min(24, B−24i), e.g. 24, 24, 16 for B = 64. Use width b = 16 if d ≤ 16, otherwise 24, for prediction and raw storage.
Start U = 0 per sample. For each packet require its decoded value x in [−2^(d−1),2^(d−1)), then set `U = U × 2^d + (x mod 2^d)` using nonnegative remainder.
For integers, read U as B-bit two's complement. For IEEE 754, if the top bit of U is set, invert all B−1 lower bits.
Keep the resulting IEEE 754 bits verbatim, including NaN payloads. Interleave all N channels in the original order.

Every packet resets history and contains `u16 n, u16 size, u8 mode, payload, u32 CRC`. Require the same n (1…3,968) throughout a block.
Size counts bytes from n up to the CRC. Require 9 ≤ size ≤ 28,976 for C = 2 or 7 ≤ size ≤ 5 + n × b/8 for C = 1.
Let t count frames before this block and j number its packets from zero. CRC-32C covers a little-endian u64
(`32 × t + j` in v2, `t` in v6, `8 × t + j` in v7) followed by the first `size` packet bytes. Verify all packets before emitting the block.
Consume each payload exactly. Advance t by n **once per block**. Require t = F at EOF. F = 0 means no packets.
To seek, skip `size + 4` bytes per packet, decode the whole target block and discard its leading frames.
Mode 255 stores raw interleaved two's-complement PCM at b bits in channel order.
Require size = 5 + n × C × b/8. All other modes store compressed data.

- Compressed mono requires mode 0 and contains one plane A.
- Compressed stereo uses `pair = mode & 3` and `direction = mode >> 2` (0, 1 or 2).
  Read the optional cross predictor, then plane A followed by plane B. Each has n values.
- A nonzero direction requires n ≥ 512 and LPC in both planes. Read a nonzero one-byte
  mask, then nine one-byte weights in order, each 0…254 decoded with `unfold`. Mask bit g
  selects group g. Bits beyond the last group must be zero.

Groups start at multiples of 512, slices at multiples of 128. End both at n. An extra slice boundary can split the first slice at the LPC order p. All other boundaries stay put.
For compatibility with in-place decoding, after each compressed slice with U payload bytes
still unread, require `4 × D + U + 8 ≤ 4 × C × 3968` if U > 0. D counts decoded values
across all planes in this packet, including the slice just read.

## Plane header

Read a byte h. Bit 7 selects rANS. Bit 6 selects the local filter and requires rANS and LPC.
Let t be the low six bits. If t is 0…4, use fixed differences of order p = t. Otherwise
use LPC with `p = t & 56` in {8,16,24,32} and `c = t & 7` in 0…4. Require p < n.
Only LPC has a second byte. Its low four bits give shift s, bit 4 is flag f and the top three bits give a. Compute the coefficient byte count K as follows.

- c = 0 uses direct coefficients with precision `w = 16 - a` and `K = p × w / 8`.
- c > 0 requires bit 0 of file byte 7 set to 1. Use `K = 1 + 8 × (c - 1) + a` and require K < 2p.

Read K coefficient bytes for ordinary coding. With rANS, read only the last max(K−11,0)
bytes. The terminal states supply the prefix. Fixed differences use K = 0. Read any
filter parameters, then decode n residuals. The next plane starts at the first unread byte.
Undo optional filters before cross prediction. Restore the main predictors last.

## Ordinary residual coding

Split at p only for LPC with f = 1. Read a code byte at each group start and at the extra split.
Reuse it until the next code. Align after **each** slice. Require u < 2^29 before `unfold`. Reject any code outside the table.

| Code | How to read one slice |
|---|---|
| 0…29 | Read u = bits(code) for each value. |
| 32…61 | k = code − 32. Count zeros up to 23. At 23 zeros immediately read u = bits(29). Otherwise consume the terminating one and set u = q × 2^k + bits(k), where q is the zero count. |
| 64…87 | k = code − 64. Read all low k-bit fields first. Without aligning, read one unary q ≤ 55 per value in the same order. Add q × 2^k to its low field. |

## rANS residual coding

Require n ≥ 512. LPC always splits at p. With LPC, f = 1 selects delays. Delays and the local filter are mutually exclusive. Their parameters precede the two rANS states.

- Local filter. Read eight weights per group as a single bitstream. For each, read unary
  magnitude ≤ 7, then a sign bit only for nonzero magnitude (1 means negative). Align once.
- Delays. Require n − p ≥ 2,048. Read 1…8 little-endian 16-bit words through the first
  word with bit 15 set. Bits 0…9 give delay minus one. Delays must be distinct and ≥ 9.
  Bit 10 is the sign (1 means negative). Bits 11…14 give weight magnitude minus one.

Set L = 2^44. The next 13 bytes hold two consecutive 52-bit integers, state[0] then state[1], each ≥ L. Both consume a shared forward byte stream. To refill a state x,
while x < L set `x = 256 × x + next_byte()`. Start parameter P at zero for each plane.

Before each slice, inspect the low bits of state[0]. If bit 0 is zero, keep P and drop one bit. Otherwise, if bit 1 is zero, add 1 to P (subtract 1 if bit 2 is set)
and drop three bits. Otherwise, if bit 2 is zero, add 2 (subtract 2 if bit 3 is set)
and drop four bits. Otherwise set P to bits 3…9 of the state and drop ten bits.
Drop by shifting right, then refill state[0]. Require 0 ≤ P ≤ 107. Use `k = P >> 2`
and cumulative row T with index `P mod 4` in the following table, starting at row 0.

```text
0 600 1169 1693 2165 2578 2929 3219 3451 3633 3771 3872 3945 3995 4030 4053 4068 4077 4082 4083 4084 4085 4086 4087 4088 4089 4090 4091 4092 4093 4094 4095 4096
0 493 966 1413 1827 2205 2543 2839 3094 3310 3488 3633 3749 3839 3908 3960 3999 4027 4047 4062 4072 4078 4083 4087 4088 4089 4090 4091 4092 4093 4094 4095 4096
0 419 823 1211 1576 1918 2232 2518 2774 3001 3198 3368 3513 3633 3733 3813 3878 3930 3970 4001 4025 4043 4057 4067 4074 4079 4083 4086 4088 4090 4091 4092 4096
0 363 717 1058 1384 1693 1983 2252 2500 2725 2929 3110 3270 3409 3530 3633 3720 3794 3854 3904 3945 3977 4003 4024 4040 4053 4062 4070 4076 4080 4083 4086 4096
```

For each sample index i in this slice, counting from the start of the plane, perform these steps.

1. Take x = state[i mod 2], slot = x mod 4096. Find q with T[q] ≤ slot < T[q+1].
2. Set `x = (x >> 12) × (T[q+1] - T[q]) + slot - T[q]`.
3. If q = 31, take the low 29 bits of x as u, require (u >> k) ≥ 31 and drop 29 bits.
   Otherwise set `u = q × 2^k + (x mod 2^k)`, require u < 2^29 and drop k bits.
4. Save `unfold(u)`, refill x and write it back to the same lane. Keep both lanes across slices.

For fixed differences both final states must equal L. For LPC both must be below 2L.
Concatenate their low 44 bits, lane 0 first, into 11 bytes. Prefix the coefficient suffix with the first min(K,11) bytes. Any unused bytes of the 11 must be zero.

## LPC coefficients

For direct coefficients, read p fields of w bits and unfold each in order. Compact
coefficients use the following recurrence. Start with an empty array H. For i from 0 to p−1,
take k = 7 at i = 0, otherwise k = 6 − bit_length(i). Read unary q then k bits, requiring
q + 1 + k ≤ 25. Set u = q × 2^k + bits(k), require u ≤ 254, and let m = abs(unfold(u)).

Compute `r = 2^19 - (16 - (m mod 8)) × 2^(15 - (m >> 3))`. Negate r for odd u.
Using the old H throughout, set `new[j] = H[j] - round(r × H[i-1-j],19)` for j in [0,i).
Each value must fit signed 31 bits. Append r to new and replace H with new. Align after the last coefficient and require exactly K bytes consumed.

Start carry at zero and set d = 19 − s. For i in [0,p), set v = H[i] + carry,
`coeff[p-1-i] = round(v,d)`, then `carry = v - coeff[p-1-i] × 2^d`. Every coefficient must fit signed 16 bits.

## Recover the samples

Work in increasing sample order, updating arrays in place. Apply only the indicated steps.

1. For a local filter, at i ≥ p+8 use the current 512-frame group's weights.
   Set `x[i] = wrap(x[i] + round(sum(w[j] × x[i-8+j]),3))` for j = 0…7.
   For delays, starting at p + the smallest delay, use
   `x[i] = wrap(x[i] + round(sum(w[d] × x[i-d]),5))` over delays d ≤ i−p.
2. With direction 1 use A as reference and update B. Direction 2 reverses the roles.
   For i in [36,n−4) selected by mask bit floor(i/512), update the target with
   `x[i] = wrap(x[i] + round(sum(w[j] × ref[i-4+j]),6))` for j = 0…8.
3. For fixed differences, for t from p down to 1, replace the whole plane by its prefix
   sums starting from zero. At each step require each sum in [−2^(23+t),2^(23+t)).
   Order zero passes through. For LPC take prefix sums only over [0,p), requiring
   [−2^24,2^24). For i ≥ p use `x[i] = wrap(x[i] + round(sum(coeff[j] × x[i-p+j]),s))`
   for j = 0…p−1, oldest sample first.
4. Mono outputs A. Stereo pair 0 gives (A,B), 1 gives (A,A−B), 2 gives (A+B,A).
   For pair 3 set R = A − floor(B/2), then output (R+B,R). Reject any final sample outside [−2^(b−1),2^(b−1)). Emit frames in order.

## Complete example files

V2 mono Float64 at 48,000 Hz. Two blocks of three packets yield words `8000000000000000` (−0) and `7ff0000000000001` (NaN).
```hex
5a564c470240010280bb0000020000000000000000000000045d5ca4
01000800ffffffffea4bd2dc 01000800ffffffff1446de2e 01000700ffffffe450fdc3
01000800ff00f07fb9001404 01000800ff000000104b099d 01000700ff01002d73cc17
```

[The tests](../test.py) also include a 513-frame rANS example with parameters 0,1,3,2,0,9.
Its compact LPC bytes are `21 41 08 11 11`. Expect `(i mod 7) − 3` for i < 512, then 32767.

v6, 16-bit stereo at 44,100 Hz. Pair 3 then raw PCM yields (−1,0), (0,1), (3,−2), (32767,−32768).
```hex
5a564c47 06100200 44ac0000 0400000000000000 00000000 1969de7a
03000c00 03 000101 0004110a efd2de5f
01000900 ff ff7f0080 a9216ff8
```

v6, 24-bit mono at 48,000 Hz. First differences then raw PCM yield −2, −1, 0, 1, −8388608, 8388607.
```hex
5a564c47 06180100 80bb0000 0600000000000000 00000000 26256eaa
04000800 00 0102ab 95bcadba
02000b00 ff 000080ffff7f 9c45a9e2
```

v7, three channels, 25 bits, 48,000 Hz. One block of four packets yields (−16777216,16777215,−1), (1,−2,0).
```hex
5a564c47 07190300 80bb0000 0200000000000000 00000000 eaca03ff
02001100 ff 000080ffff7f000000ffffff f038a544
02000d00 ff 0000ffffffff0000 a2fad4f0
02000b00 ff ffffff000000 3d721b0c
02000800 00 000101 3c033f42
```
