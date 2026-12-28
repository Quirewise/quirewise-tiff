# Quirewise TIFF capability matrix and extension backlog

Version 0.9.0 · ABI 1 · Apache-2.0 · public header `include/quirewise/tiff/tiff.h`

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
nothing in that backlog is part of 0.9.0. This document, [README](../README.md),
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
| Alpha | ExtraSamples=2 (unassociated) → straight RGBA32 (4 channels, alpha verbatim, RGB as stored); ExtraSamples=1 (associated) still composited over white (1 or 3 output channels) | Associated alpha straight output; more than one extra sample |
| Multi-page | All pages of the main IFD chain; 1,000,000-directory cap; cycle detection | SubIFDs/EXIF IFDs are not traversed; no layer semantics |
| Resource limits | width/height ≤ 32768; ≤ 20,000,000 pixels per page | Exceeding limits returns `RESOURCE_LIMIT`; input buffer is caller-owned |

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
| Alpha | Read ExtraSamples=2 as straight RGBA32, ExtraSamples=1 composited over white; no alpha write |
| Multi-page | Read/write IFD chains; no layers, no SubIFD traversal |
| Limits | width/height ≤ 32768; ≤ 20,000,000 pixels per page; ≤ 1,000,000 pages/blocks; classic write offsets < 2^32 |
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
builds, real clang cleanliness tooling, sanitizers/leak detectors, very large
files (>4 GiB BigTIFF, >20M pixels, 1M pages/blocks) and concurrency stress.

## 6. 后续扩展清单（扩展计划 / Extension backlog）

以下为 **TIFF 6.0 / BigTIFF 中当前不支持或未验证**的全部已知标准特性，
按标准章节/标签与优先级列出，作为后续扩展计划持续保留。**它们均不属于
0.9.0 能力，状态为“不支持”或“未验”，不计为已支持，不存在占位成功路径，
也不构成发布日期承诺。** 只有实现、测试并取得证据后，相应条目才从本清单
移除，同时更新能力矩阵、README、`CHANGELOG.md` 与发布记录。

优先级：P1 = 常见集成/读取缺口；P2 = 标准覆盖与格式保真；P3 = 平台、验证、
性能与 API 增强。

| ID | 优先级 | 标准/章节/标签 | 扩展项（未支持/未验） | 当前状态 | 说明与依赖 |
|---|---|---|---|---|---|
| X01 | P1 | TIFF 6.0 §13 JPEG（tag 259 = 7 / 6）、JPEGTables (347) | JPEG 写：基线 JPEG 条带/瓦片编码、JPEGTables 生成、CMYK+JPEG 写出、质量参数 | 不支持 | 依赖 `quirewise-jpeg` 编码器并需实现缩短流/表合并与 TIFF 封装；当前只读 |
| X02 | P1 | TIFF 6.0 tag 338 ExtraSamples / Alpha 约定 | Alpha 写出：GRAY+alpha、RGBA32、Associated/Unassociated 选项 | 不支持 | 当前 ExtraSamples=2（unassociated）解码为 straight RGBA32；ExtraSamples=1（associated）仍合白；写出接口无 alpha 像素格式 |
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
| X16 | P3 | BigTIFF / TIFF 6.0 §2 | 大文件与极限资源验证：>4 GiB BigTIFF、>20,000,000 像素、百万页/百万块、32 位经典溢出边界 | 未验 | 当前输出与读取有限制保护；未做大文件压力测试 |
| X17 | P3 | 构建/平台矩阵 | 平台实机验证与持续 CI：Linux GCC/Clang、macOS AppleClang、Windows MSVC、32 位/ARM | 未验 | 工作流已配置；本地验证仅 Windows x64 MinGW gcc 15.2 |
| X18 | P3 | 验证工具链 | 内存/模糊/性能验证：ASan/LSan/UBSan、持续 fuzz、吞吐与峰值内存基准 | 未验 | 已有截断/变异 smoke；未运行 sanitizer 或性能基准 |
| X19 | P3 | Conformance/语料 | 语料与独立样本扩展：12 位、PlanarConfiguration=2、非 1×1 YCbCr、SubIFD、BigTIFF 大文件、更多多页/坏目录样本 | 未验 | 当前 25 个夹具（19 语料 + 6 补充）与 25 参考；来源/许可/哈希见 `tests/data/PROVENANCE.md` |
| X20 | P3 | API/ABI 增强 | 流式/增量读写、写回调与调用方分配器、内存预算/取消、结构化错误详情、可 seek 读写对象 | 不支持 | 当前 API 为整缓冲、malloc 所有权、`QwStatus` 枚举；破坏性变更需 ABI 2 |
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
