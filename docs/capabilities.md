# Quirewise TIFF capability matrix and extension backlog

Version 0.10.1 · ABI 1 · Apache-2.0 · public header `include/quirewise/tiff/tiff.h`

This document is the authoritative capability overview for the standalone
`quirewise-tiff` package. It complements the summary in [README](../README.md),
the API guide in [usage.md](usage.md) and the migration notes in
[migration-from-image.md](migration-from-image.md).

Status vocabulary (five implementation states; `N/A` marks an axis that does
not apply):

* **已实现并实测** — implemented and covered by in-tree tests and/or
  independent reference cross-checks in the release verification record.
* **已实现未实测** — implemented but not verified on the stated platform.
* **仅探测** — signature/header inspection only.
* **不支持** — no implementation and no placeholder success path.
* **占位** — stub or constant-failure implementation; never counted as
  supported (this package currently has none).
* **N/A** — not applicable to TIFF (e.g. animation timing).

In the extension backlog below, “未验” is shorthand for **已实现未实测**,
not a separate state.

No placeholder, skeleton or constant-failure path is counted as supported.
Everything not marked **已实现并实测** is listed in the extension backlog below;
nothing in that backlog is part of 0.10.1. This document, [README](../README.md),
`CHANGELOG.md` and the release verification record must stay consistent.

## 1. Format-level matrix

| Capability | Status | Coverage and limits | Evidence |
|---|---|---|---|
| Probe | 已实现并实测 | `II*\0`, `MM\0*`, BigTIFF `II+\0`/`MM\0+` with a valid, in-range first IFD; non-TIFF, short and out-of-range headers return false | `quirewise_tiff_test` identity/fixtures/negative cases; `quirewise_tiff_tool probe` |
| Parse | 已实现并实测 | Classic 32-bit and BigTIFF 64-bit IFD chains; tag types 1–13/16–18; strip/tile tables; predictor, orientation, palette, JPEGTables, ExtraSamples, T4/T6 options; cycle detection; metadata without pixel decode (`qwtiff_page_info`); 1,000,000-directory cap | `quirewise_tiff_test` metadata/chain checks, crafted reads, negative cases; `quirewise_tiff_fuzz_smoke` |
| Decode | 已实现并实测 | Normalised 8-bit GRAY8/RGB24/RGBA32 output; 1/2/4/8/16/32-bit unsigned and 16/32/64-bit IEEE float input; NONE, PackBits, LZW, Deflate (8 and 32946), CCITT G3 1D/2D, G4, JPEG (6/7 incl. JPEGTables and CMYK+JPEG); grayscale, RGB, palette, CMYK, YCbCr; predictors 1/2/3; fill order 1/2; orientation 1–8; ExtraSamples=2 (unassociated) alpha → straight RGBA32 (alpha verbatim); ExtraSamples=1 (associated) alpha still composited over white to GRAY8/RGB24 | `quirewise_tiff_test` (19 corpus + 6 extra fixtures against 25 references), crafted 2-bit/palette/alpha/fill-order/BE16/raw-Deflate cases; offline ImageMagick and libtiff `tiffinfo` cross-checks |
| Encode | 已实现并实测 | GRAY8, RGB24, GRAY16, RGB48; classic TIFF and BigTIFF; little/big endian; strips and tiles; auto/NONE/Deflate/PackBits/LZW/CCITT G3 1D/2D/G4; predictor 1/2; orientation tag; single and multi-page | `quirewise_tiff_encode_test` (single-page and multi-page round trips plus error paths); offline ImageMagick/libtiff read-back of generated files |
| Animation | 不支持 (N/A) | TIFF/BigTIFF is not an animation format: no frame-delay or loop tags are part of the supported subset. Multi-page still images only. | cap review: supported tag set has no frame timing; multipage fixture |
| Multi-page | 已实现并实测 | Read and write IFD chains in order; page index = 0-based IFD order; per-page dimensions and pixel formats; cycle and out-of-range handling; no layers/SubIFDs | `quirewise_tiff_test` (`tiff_multipage_24x16.tif`, 2 pages); `quirewise_tiff_encode_test` (`mp-*`); installed-package consumer round trip |
| Placeholder | 无 | No stubbed entry points; unsupported read/write subsets and options return a documented error | `quirewise_tiff_test` negative cases; `quirewise_tiff_encode_test` error paths |

## 2. Read coverage

| Area | Supported (verified) | Not supported |
|---|---|---|
| Container | Classic TIFF (magic 42), BigTIFF (magic 43; 8-byte offsets/counts, 20-byte entries) | Other magic values |
| Byte order | `II` little endian, `MM` big endian (tags, strips, 16/32/64-bit samples, predictors) | — |
| Bit depth / sample format | 1, 2, 4, 8, 16, 32-bit unsigned integer; 16, 32, 64-bit IEEE float; SampleFormat 1/3; output normalised to 8 bits | 12-bit, 24-bit integer, signed integer, complex; mixed per-channel BitsPerSample |
| Compression | NONE; PackBits; LZW (TIFF early-change); Deflate (tag 8 zlib; tag 32946 zlib or raw fallback); CCITT G3 (T4Options bit 0 selects 1D/2D); CCITT G4; JPEG (tags 6/7, with/without JPEGTables, standalone streams, CMYK+JPEG) | JPEG arithmetic/12-bit/lossless (inherited from `quirewise-jpeg`); unknown compression values; T6Options != 0 |
| Layout | Strips (`RowsPerStrip`); tiles (`TileWidth`/`TileLength`, 8/16-bit data) | PlanarConfiguration 2 (separate planes); tiled bilevel/CCITT and tiled 2/4-bit data |
| Photometric | WhiteIsZero, BlackIsZero, RGB, Palette, Separated (CMYK), YCbCr | Uncompressed YCbCr with chroma subsampling other than 1x1; ICC/colour management; CMYK conversion uses the historical Image formula (matches references within ±1) |
| Predictor | 1; 2 (8/16-bit horizontal differencing); 3 (floating point, 16/32/64-bit, with LZW/Deflate) | Predictor 2 with bit depths other than 8/16 |
| Fill order | 1 (MSB to LSB), 2 (LSB to MSB, <8-bit data, not T6) | — |
| Orientation | 1–8, normalised to upright on decode (5–8 swap width/height) | — |
| Alpha | ExtraSamples=2 (unassociated) → straight RGBA32 (4 channels, alpha verbatim, RGB as stored); ExtraSamples=1 (associated) → straight RGBA32 via de-premultiplication (rules in §2.1) | More than one extra sample; alpha write |
| Multi-page | All pages of the main IFD chain; 1,000,000-directory cap; cycle detection | SubIFDs/EXIF IFDs are not traversed; no layer semantics |
| Resource limits | Whole-buffer APIs: width/height ≤ 32768; ≤ 20,000,000 pixels per page. Streaming API: no dimension/pixel cap; per-block working and output budgets apply | Exceeding whole-buffer limits returns `RESOURCE_LIMIT`; input buffer is caller-owned; stream budgets return `RESOURCE_LIMIT` before allocation |


### 2.1 Positional streaming (M7, 0.10.1)

Appended API (ABI 1 unchanged): `QwTiffStreamOptions` (read_at, user,
total_size, page_index, stored-coordinate window, out size, sampling 0/1
nearest or 2 rational, cancel, max_working_bytes, max_output_bytes),
`QwTiffStreamProbe`, `QwTiffStreamStats`, `qwtiff_stream_probe`,
`qwtiff_stream_working_bytes`, `qwtiff_decode_region_stream`,
`QwTiffStreamSession` (`create`/`decode`/`close`/`index_bytes`,
`session_fixed_bytes`, `index_limit_bytes`), and `QwTiffReader` variants
`qwtiff_page_count_from`, `qwtiff_page_info_from`, `qwtiff_decode_page_from`.
The header `include/quirewise/tiff/tiff.h` contains the full contract text.

| Aspect | Behaviour |
|---|---|
| Reading | Only header, walked IFD entries, the two offset/count items of each sampled block and those blocks' bytes are requested through `read_at`; never the whole file, whole compressed stream or a whole page. 1:1 random 256x256 window on the 32768x32768 tiled BigTIFF reads 787,008 B for 4 tiles (1,048,576 B budget = 4x block bytes + 256 KiB) in ~1 ms; 64x64 reads one tile (197,088 B). |
| Layouts / compression | Strips and tiles, chunky only; NONE, PackBits, LZW, Deflate 8/32946, CCITT G3 1D/2D, G4, JPEG 6/7 (JPEGTables supported). Same block subset as the whole decoder minus CMYK+JPEG (whole-decoder special path -> `UNSUPPORTED` + `UNSUPPORTED_LAYOUT`). PlanarConfiguration 2, tiled CCITT/2/4-bit etc. are already rejected by metadata validation. |
| Orientation | Stream works in stored coordinates and never applies the orientation transform itself. With `flags=0`, pages with Orientation 2..8 return `UNSUPPORTED`, `fallback=ORIENTATION`, only header/directory bytes read (callers apply orientation after their upright fallback). With `QW_TIFF_STREAM_FLAG_STORED_ORIENTATION`, otherwise-supported Orientation 2..8 pages report `stream_supported=1`/fallback NONE and decode stored pixels unrotated; `width/height` stay stored, `output_width/output_height/orientation` stay as probed, `orientation_applied` stays 0; the caller maps display windows and applies the rotation/flip. With `QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL` too, sampling=2 uses the display-space tie floor `((2*v+1)*L - 1)/(2*D)` on stored axes reversed by orientation (x: 2,3,7,8; y: 3,4,6,7); direct axes and orientations 1/5 are unchanged. |
| Sampling | Nearest: `floor((2*ox+1)*w/(2*out_w))` within the stored window. Rational (`sampling=2`, canonical v2, `x=y=0`): `dw=max(1,round(W*num/den))`, `dh=max(1,round(H*num/den))` from the page dims; output at `origin+o`; outside -> transparent black; source `min(W-1, floor((2*(origin_x+ox)+1)*W/(2*dw)))` (y with `H`/`dh`). Denominator is the rounded content size, not `den/num`: this matches canonical fit refs for non-integer `W*num/den`/`H*num/den` (18000x10000 at 8/75, dh=1067: content row 25 -> source 238, old form gave 239). Window width/height are validated but rational maps the whole page. With `QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL`, reversed stored axes use `((2*v+1)*L - 1)/(2*D)` for the source index so the caller-oriented stored tile equals display-space nearest. |
| Output | Tight top-down straight RGBA8, `out_w*out_h*4`, caller-owned with exact `out_size`. Gray expands, palette/CMYK/YCbCr and 8/16-bit normalisation share the full decoder's rules; no alpha -> A=255. |
| Alpha | `ExtraSamples=2`: RGB/A verbatim (M6 semantics unchanged). `ExtraSamples=1`: de-premultiply after 8-bit normalisation: `a8==0 -> RGB 0`; else `min(255, floor((2*c8*255+a8)/(2*a8)))` (round-half-up); A=a8. Lossy: A=0 carries no colour; distinct colours can collide (alpha 2: 100 and 101 both store 1 -> 128). The 1600x1200 sample has 259,584 A=0 pixels (13.5%) and 8,468 x.5 tie channels; with alpha values {0,64,128,255} those ties are 127.5 and round to 128 under both half-up and half-even. All six crop references and the independent half-up reference match byte-for-byte. Other alpha values can differ by one step between conventions (a=6,c=1: 43 vs 42). |
| Budgets | `max_output_bytes` checked before writing; `max_working_bytes` checked against the actual per-block peak before block/compressed buffer allocation. `working_bytes` = metadata (palette/JPEGTables) + largest block buffer + peak(compressed + scratch); excludes output and session-cached index (separate `index_bytes`). Refusal is `RESOURCE_LIMIT`, `fallback=BUDGET_WORKING|BUDGET_OUTPUT`, output untouched. |
| Stats / path | `path=NATIVE_REGION(2)` on success; `fallback` 0..7. Per call: `bytes_requested/read`, `blocks_total/decoded`, `strips/tiles_decoded`, `source_rows_scanned`, `source_pixels_scanned`, `decoded_bytes`, `output_pixels/bytes`, `working_bytes`, `temp_bytes`, `block_peak_bytes`, `index_bytes`, `session_fixed_bytes`, flags (`INPUT_EXACT`; `SCRATCH_UNKNOWN` for JPEG-internal allocations; `SESSION_INDEX`). |
| Cancellation | Polled before/during IFD scan chunks, before/after each block read+decode, per output row and before publication. Inner codec decode of one block has no hook (latency bounded by one block); cancellation returns `CANCELLED` (`fallback=CANCELLED`), nothing is promised in the output and the session remains usable. |
| Session | Optional; caches up to 4 pages (LRU): parsed geometry, palette/JPEG tables and lazily per-block (offset, byte count). Repeated call on a cached page reads only the needed block payloads (e.g. 196,608 B for the tile) and no directory/table/descriptor bytes; shifted windows re-read needed payloads but skip descriptors already touched. Cache bounded by `QW_TIFF_STREAM_INDEX_LIMIT_BYTES` (8 MiB) plus fixed overhead; over-budget pages decode uncached. Not thread-safe; does not own the reader. |
| 64-bit / BigTIFF | Directory/table/block offsets and counts are 64-bit throughout; virtual 6 GiB unit test places IFD/tables above 4 GiB and covers first, last and crossing-4 GiB blocks; a real 6 GiB file on NTFS (12 tiles, tile 1 at 0xFFFFFF00..0x100000200 crossing 4 GiB) is read through system file I/O: 1,068 bytes read for a single tile (768 payload + 300 metadata), pixel-exact, no range violation. |
| Limits / fallbacks | No 32768/20M-pixel cap and no implicit whole-page fallback: oversized single-strip/single-tile pages are refused by the working budget; unsupported layouts/orientation are reported for the caller to fall back. `qwtiff_decode_page_from` remains an explicit whole-file/whole-page fallback and is not used by the stream path. |
| Verification | `quirewise_tiff_stream_test` (CTest 5/5, incl. non-integer canonical rounding case). Independent corpus validation: 16 TIFF/BigTIFF samples; 92/92 crop windows byte-exact; **16/16 canonical fit windows (resample nearest-exact) byte-exact**, including 18000x10000 at 8/75 and NASA 17548x5997 BigTIFF; 6/6 independent half-up alpha crops byte-exact; 2/2 orientation pages refused (UNSUPPORTED, fallback ORIENTATION, 250 B read). Pillow-float informational fit refs are not thresholds (14 of 16 differ at floating-point half-way ties). 32768x32768 timing/read/memory and a real 6 GiB file are included. Linux x64 stream verification pending. |

## 3. Write coverage

| Area | Supported (verified) | Not supported |
|---|---|---|
| Input formats | GRAY8, RGB24, GRAY16, RGB48 (16-bit samples are host-endian `uint16_t`, tightly packed) | Palette, CMYK, YCbCr, floating point, alpha, direct 1/2/4/32/64-bit input |
| Container / byte order | Classic TIFF and BigTIFF; II and MM | — |
| Layout | Strips (`rows_per_strip`, 0 = one strip); tiles (`tile_width` × `tile_length`, 8/16-bit) | Tiled CCITT/bilevel write; classic output offsets beyond 32 bits return `RESOURCE_LIMIT` |
| Compression | `0` auto (Deflate when smaller, else NONE; predictor 2 or tiling forces Deflate); NONE; Deflate (tag 8 zlib); PackBits; LZW; CCITT G3 1D (T4Options=4) / 2D (T4Options=1); CCITT G4 | JPEG write (tags 6/7); old Deflate 32946 write; other values |
| Bit depth | 1 (CCITT thresholding from GRAY8, threshold 128), 8, 16 unsigned integer | 2/4/32/64-bit, floating point |
| Predictor | 1; 2 (LZW/Deflate, 8/16-bit, including big endian) | Predictor 3 write |
| Orientation | Orientation tag 1–8 written; pixels stored as supplied (caller applies/interpretes the tag) | Automatic pixel rotation during write |
| Multi-page | IFD chain in input array order; per-page dimensions and pixel format; one shared option set per call | Per-page option sets (compression/endian/layout are call-wide) |
| Failure contract | Invalid arguments/options/input, unsupported subsets and resource limits return a documented `QwStatus` and reset `out_data`/`out_size` | — |

## 4. Partial standard support and limits

| Topic | Status |
|---|---|
| Byte order | II and MM for classic TIFF and BigTIFF, read and write |
| Bit depth | Read 1/2/4/8/16/32 unsigned and 16/32/64 float; write 1/8/16; decoder output is always 8-bit |
| Compression | Read NONE/PackBits/LZW/Deflate/CCITT G3/G4/JPEG; write auto/NONE/Deflate/PackBits/LZW/CCITT G3/G4 |
| Layout | Strips and 8/16-bit tiles; chunky only (`PlanarConfiguration=1`) |
| Photometric | Read white/black-is-zero, RGB, palette, CMYK, YCbCr; write black-is-zero and RGB |
| Predictor | Read 1/2/3; write 1/2 |
| Orientation | Read 1–8 (upright); write tag 1–8 |
| Alpha | Read ExtraSamples=2 as straight RGBA32 (verbatim), ExtraSamples=1 as straight RGBA32 via de-premultiplication; no alpha write |
| Multi-page | Read/write IFD chains; no layers, no SubIFD traversal |
| Limits | Whole-buffer: width/height ≤ 32768; ≤ 20,000,000 pixels per page; ≤ 1,000,000 pages/blocks; classic write offsets < 2^32. Streaming: no dimension/pixel cap, bounded by block working/output budgets |
| Colour management | None; ICC profiles are not applied (CMYK uses a fixed formula) |
| Threading | No global mutable state; separate streams/images may be used concurrently; a single object is not synchronised |

## 5. Verification basis

The current verification record (Windows x64, MinGW gcc 15.2.0, cmake 3.29.2,
ninja 1.12.0) reports:

* `quirewise_tiff_test`: 19 conformance-corpus + 6 extra fixtures (25 files,
  26 pages) against 25 references; crafted 2-bit, 4-bit palette, 8-bit alpha,
  fill-order-2, big-endian 16-bit and raw-Deflate reads; malformed/truncated/
  cyclic/out-of-range/unsupported/resource-limit cases.
* `quirewise_tiff_encode_test`: 43 single-page + 11 multi-page round trips and
  error paths.
* `quirewise_tiff_fuzz_smoke`: truncation and deterministic mutation over 21
  fixtures.
* `quirewise_tiff_stream_test`: M7 positional streaming (all 25 fixtures + encoded compression/layout/endian/BigTIFF/16-bit/multi-page variants against the full decoder for full-page, sub-window, nearest and rational sampling and edge/transparent pixels; ExtraSamples=1 vs 2 vs none incl. 16-bit; virtual 6 GiB BigTIFF with >4 GiB blocks, crossing block and >4 GiB directory/tables; negative cases incl. short read, bad offset, truncation, cyclic IFD, corrupt block, budget boundaries, cancellation sweep, allocation failure, session cache/eviction).
* Streaming tests include pixel comparisons (TIFF/BigTIFF crops and fits vs independent Pillow/tifffile references; 32768x32768 1 GiB-pixel BigTIFF, >300 MiB and >512 MiB samples, alpha, multi-page, orientation fallback), real 6 GiB file 64-bit reads, timing/read amplification and memory statistics.
* `quirewise_tiff_tool`: probe/info/decode/encode end-to-end and exit codes.
* Offline ImageMagick 7.1.2 / libtiff 4.7.1 cross-checks: 27/27 decoded
  samples within documented tolerances (CMYK ≤1, JPEGTables sample ≤8,
  otherwise 0); 49/49 generated encode variants read back; 8/8 LZW stress cases.
* Clean-install static and dynamic C11 consumers: read, multi-page rewrite and
  round-trip verification pass; the shared DLL exports only the 11 public
  `qwtiff_*` symbols and imports only the platform C runtime.
* Release checksums: deterministic zips with per-file and outer `SHA256SUMS`;
  verification passes; a one-byte tamper is rejected by both verify modes.

Not verified in the local run (see also the backlog): Linux/macOS/MSVC
builds, real clang cleanliness tooling, sanitizers/leak detectors,
1M-page/block stress and concurrency stress. The M7 streaming path is verified
on Windows x64 (files >4 GiB, a 1 GiB-pixel BigTIFF, >300 MiB and >512 MiB
samples) but not yet on Linux x64.

## 6. 后续扩展清单（扩展计划 / Extension backlog）

以下为 **TIFF 6.0 / BigTIFF 中当前不支持或未验证**的全部已知标准特性，
按标准章节/标签与优先级列出，作为后续扩展计划持续保留。**它们均不属于
0.10.1 能力，状态为“不支持”或“未验”，不计为已支持，不存在占位成功路径，
也不构成发布日期承诺。** 只有实现、测试并取得证据后，相应条目才从本清单
移除，同时更新能力矩阵、README、`CHANGELOG.md` 与发布记录。

优先级：P1 = 常见集成/读取缺口；P2 = 标准覆盖与格式保真；P3 = 平台、验证、
性能与 API 增强。

| ID | 优先级 | 标准/章节/标签 | 扩展项（未支持/未验） | 当前状态 | 说明与依赖 |
|---|---|---|---|---|---|
| X01 | P1 | TIFF 6.0 §13 JPEG（tag 259 = 7 / 6）、JPEGTables (347) | JPEG 写：基线 JPEG 条带/瓦片编码、JPEGTables 生成、CMYK+JPEG 写出、质量参数 | 不支持 | 依赖 `quirewise-jpeg` 编码器并需实现缩短流/表合并与 TIFF 封装；当前只读 |
| X02 | P1 | TIFF 6.0 tag 338 ExtraSamples / Alpha 约定 | Alpha 写出：GRAY+alpha、RGBA32、Associated/Unassociated 选项 | 不支持 | 读侧 0.10.1 已完整支持：ExtraSamples=2 原样直通、ExtraSamples=1 去预乘为 straight RGBA32（见 §2.1）；写出接口仍无 alpha 像素格式 |
| X03 | P1 | TIFF 6.0 tag 284 PlanarConfiguration = 2 | 分平面（PlanarConfiguration=2）读取，条带/瓦片按平面组织 | 不支持 | 当前只支持 chunky（=1）；需要按平面重排与每平面块表 |
| X04 | P1 | TIFF 6.0 tags 258/339（BitsPerSample/SampleFormat） | 12 位及更多整数位深读取（12 位、24 位整数、有符号、每通道不同位深） | 不支持 | 当前读 1/2/4/8/16/32 无符号与 16/32/64 浮点，且要求各通道位深一致 |
| X05 | P1 | API/ABI（`QwTiffImage` 输出契约） | 16 位/浮点输出解码 API：保留原始位深（GRAY16/RGB48/浮点）而不归一化到 8 位 | 不支持 | 当前解码固定输出 8 位（保持历史 Image 行为）；新接口应为加法式 ABI 1 或 ABI 2 |
| X06 | P2 | TIFF 6.0 §5 Palette（tag 320）、tag 262 = 5/6 | 调色板、CMYK、YCbCr 写出（含 ColorMap 生成、InkSet/YCbCr 约定） | 不支持 | 当前只写 BlackIsZero 与 RGB |
| X07 | P2 | TIFF 6.0 tags 258/339 SampleFormat | 浮点、2/4/32/64 位及复杂样本写出（含 GRAY16/RGB48 之外的位深） | 不支持 | 当前写 1（CCITT 阈值）、8、16 位无符号整数 |
| X08 | P2 | TIFF 6.0 §14 Predictor = 3 | 浮点预测器（Predictor 3）写出 | 不支持 | 读取已支持预测器 3；写出需按字节平面与样本字节序生成 |
| X09 | P2 | TIFF 6.0 §3 Bilevel + tags 322–325 | 瓦片 CCITT（G3/G4）与瓦片 1/2/4 位二值/低位深读写的完整支持 | 不支持 | 当前 CCITT 写仅条带；瓦片仅 8/16 位 |
| X10 | P2 | TIFF 6.0 §11 CCITT（tags 292/293） | T6Options ≠ 0 与 T4Options 其余位（如 EOL 填充位组合）的完整语义 | 不支持 | 当前 T6Options 必须为 0；T4Options 仅使用 bit 0 选择 1D/2D |
| X11 | P2 | TIFF 6.0 tag 330 SubIFDs + EXIF/TIFF-FX 目录 | SubIFD/EXIF 目录遍历：缩略图、降分辨率图像、EXIF 元数据 IFD | 不支持 | 当前仅遍历主 IFD 链（多页）；不把 SubIFD 当图层 |
| X12 | P2 | TIFF 6.0 tag 34675（ICC Profile） | ICC/色彩管理：profile 应用、CMYK/YCbCr 精确转换、线性化 | 不支持 | 当前 CMYK/YCbCr 用固定公式且不应用 ICC；与参考差 CMYK ≤1 |
| X13 | P2 | TIFF 6.0 §13 JPEG 处理子集 | JPEG 算术编码、12 位 JPEG、无损 JPEG 的 TIFF 条带读取 | 不支持 | 依赖 `quirewise-jpeg` 扩展；当前仅基线/渐进 Huffman 8 位 |
| X14 | P2 | TIFF 6.0 tag 262 = 6 + tag 530 YCbCrSubSampling | 非 1×1 非压缩 YCbCr 子采样读取（2×1、2×2 等） | 不支持 | 当前非压缩 YCbCr 仅 1×1；JPEG 条带内子采样由 JPEG 解码器处理 |
| X15 | P2 | TIFF 6.0 tags 277/338/339 | 多额外样本与扩展通道：SamplesPerPixel > 5、多个 alpha/extra sample、16 位 alpha 合成规则 | 不支持 | 当前最多 5 样本且仅 1 个 ExtraSamples（值 1/2） |
| X16 | P3 | BigTIFF / TIFF 6.0 §2 | 大文件与极限资源验证：>4 GiB BigTIFF、>20,000,000 像素、百万页/百万块、32 位经典溢出边界 | 部分已验 | 0.10.1 流式路径已验：真实 6 GiB 文件 64 位偏移（首/末/跨 4 GiB 块）、32768×32768（1 GiB 像素）BigTIFF、>300 MiB/>512 MiB TIFF；百万页/百万块与 32 位经典溢出仍待验；整缓冲解码仍保持 32768/20M 限额 |
| X17 | P3 | 构建/平台矩阵 | 平台实机验证与持续 CI：Linux GCC/Clang、macOS AppleClang、Windows MSVC、32 位/ARM | 未验 | 工作流已配置；本地验证仅 Windows x64 MinGW gcc 15.2 |
| X18 | P3 | 验证工具链 | 内存/模糊/性能验证：ASan/LSan/UBSan、持续 fuzz、吞吐与峰值内存基准 | 未验 | 已有截断/变异 smoke；未运行 sanitizer 或性能基准 |
| X19 | P3 | Conformance/语料 | 语料与独立样本扩展：12 位、PlanarConfiguration=2、非 1×1 YCbCr、SubIFD、BigTIFF 大文件、更多多页/坏目录样本 | 未验 | 当前 25 个夹具（19 语料 + 6 补充）与 25 参考；来源/许可/哈希见 `tests/data/PROVENANCE.md` |
| X20 | P3 | API/ABI 增强 | 写回调与调用方分配器、结构化错误详情、写侧增量输出、可 seek 读写对象 | 部分完成 | 0.10.1 已追加读侧位置流式（`QwTiffStreamOptions`/`probe`/`decode_region_stream`/session），含分配前 `max_working_bytes`/`max_output_bytes`、协作取消与逐次统计；仍为 malloc 所有权与 `QwStatus` 枚举；写侧与分配器未提供；破坏性变更需 ABI 2 |
| X21 | P3 | 编码器质量/性能 | 压缩率与速度优化：LZW/Deflate/PackBits/CCITT 编码策略、质量/级别参数、瓦片尺寸启发式 | 不支持 | 当前编码器以正确性与确定性为先，未提供质量/级别调节 |

### 不列入扩展清单（N/A 与已支持项）

* **动画（animation）**：**不支持（N/A）**。TIFF/BigTIFF 不定义帧时长、循环或
  动画合成；本仓不提供动画 API。该能力不属于后续扩展项，也不会以占位方式
  计入支持。
* **多页（multi-page）**：已实现并实测（读/写 IFD 链），**不是**扩展项；
  页索引 = 主 IFD 链顺序 0..N-1，无图层语义。
* **图层/帧索引（layers/frame_index）**：**N/A**；多页索引见上，动画见上。
* **占位（placeholder）**：无。所有不支持项均返回明确错误，不提供占位成功路径。

### 跟踪规则（Tracking rule）

本清单、[README](../README.md) 的能力矩阵、`CHANGELOG.md`、发布记录以及
下游消费者（Image 接入、发行盘点）的能力表必须保持一致。未支持项在发布
收尾后仍保留在本清单中；只有实现并取得测试/证据后，才将其状态改为
“已实现并实测”并从本清单移除，同时在 `CHANGELOG.md` 记录变更。禁止把
占位、恒失败或未实测的功能计为已支持。
