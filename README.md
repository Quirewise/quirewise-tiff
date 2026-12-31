# Quirewise TIFF

A standalone **TIFF / BigTIFF reader and writer** in ISO C11 with a small C ABI.
It migrates and extends the TIFF support that previously lived inside
`quirewise-image`, and owns the format from container parsing to multi-page
encoding.

* First-party implementation: no libtiff, ImageMagick, MuPDF or third-party
  code, tables or binaries.
* Explicit dependencies: `quirewise-types`, `quirewise-ccitt`,
  `quirewise-deflate` and `quirewise-jpeg` (see [DEPENDENCIES.md](DEPENDENCIES.md)).
* Independent version (`0.10.1`) and ABI (`QUIREWISE_TIFF_ABI_VERSION = 1`).
* Reads classic TIFF (magic 42) and BigTIFF (magic 43), little and big endian.
* Writes single-page and multi-page TIFF/BigTIFF: 8/16-bit gray and RGB,
  strips and tiles, both byte orders, Deflate/PackBits/LZW/CCITT G3/G4.

The authoritative capability matrix and the full **后续扩展清单（扩展计划 /
Extension backlog）** live in [docs/capabilities.md](docs/capabilities.md);
the API guide is [docs/usage.md](docs/usage.md).

## Scope and capability matrix

Status vocabulary: **已实现并实测** (implemented and tested), **已实现未实测**
(implemented, not verified on the target platform), **仅探测** (probe only),
**不支持** (unsupported), **占位** (placeholder; never counted as supported).
A machine-readable matrix with test names, sample hashes, commands and exit
codes is produced with the release verification record. The tables below
summarise the verified Windows x64 (MinGW gcc 15.2) results.

### Format-level matrix

| Capability | Status | Coverage / limits | Evidence |
|---|---|---|---|
| Probe | 已实现并实测 | `II*\0`, `MM\0*`, BigTIFF `II+\0`/`MM\0+` with valid first IFD; non-TIFF, short and out-of-range headers return false | `quirewise_tiff_test` (25 fixtures + malformed), `quirewise_tiff_tool` |
| Parse | 已实现并实测 | IFD chains (classic 32-bit, BigTIFF 64-bit), tags, strips/tiles tables, predictor, orientation, palette, JPEGTables, ExtraSamples, T4/T6 options; cycle detection; per-page metadata without pixel decode | `quirewise_tiff_test` fixtures + crafted, `quirewise_tiff_fuzz_smoke` |
| Decode | 已实现并实测 | Normalises to 8-bit GRAY8/RGB24/RGBA32; 1/2/4/8/16/32-bit unsigned and 16/32/64-bit IEEE float; NONE, PackBits, LZW, Deflate, CCITT G3 1D/2D, G4, JPEG; grayscale, RGB, palette, CMYK, YCbCr; predictors 1/2/3; fill order 1/2; orientation 1–8; ExtraSamples=2 unassociated alpha → straight RGBA32 (verbatim); ExtraSamples=1 associated alpha → straight RGBA32 via de-premultiplication | `quirewise_tiff_test` (19 corpus + extras vs references and ImageMagick) |
| Positional streaming (M7) | 已实现并实测 (Windows x64) | `read_at`-only opening/pixel reads: on-demand IFD chain, strips and tiles, NONE/PackBits/LZW/Deflate/CCITT G3/G4/JPEG, BigTIFF 64-bit offsets (>4 GiB and crossing blocks), arbitrary stored-coordinate windows, nearest and rational whole-page sampling, tight straight RGBA8, ExtraSamples=1/2, budgets, cancellation, per-call stats, optional bounded block-descriptor session; orientation 2..8 refused by default for caller fallback, or opt-in stored-coordinate stream with `QW_TIFF_STREAM_FLAG_STORED_ORIENTATION` (caller applies rotation/flip) | `quirewise_tiff_stream_test`; corpus crops/fit references (D) incl. 32768x32768 1 GiB-pixel BigTIFF and real >4 GiB file |
| Encode | 已实现并实测 | GRAY8, RGB24, GRAY16, RGB48; classic TIFF and BigTIFF; little/big endian; strips and tiles; auto/NONE/Deflate/PackBits/LZW/CCITT G3 1D/2D/G4; predictor 1/2; orientation tag; multi-page | `quirewise_tiff_encode_test`; offline ImageMagick/libtiff cross-checks |
| Animation | 不支持 (N/A) | TIFF carries no frame timing; multi-page still images only | — |
| Multi-page | 已实现并实测 | Read and write IFD chains in order; page index = 0-based IFD order; cycle and out-of-range handling; no layers/SubIFDs | `quirewise_tiff_test` (`tiff_multipage_24x16.tif`), `quirewise_tiff_encode_test` (`mp-*`), consumer round trip |
| Placeholder | 无 | No stubbed entry points; unsupported requests return `QW_STATUS_ERR_UNSUPPORTED` | `quirewise_tiff_encode_test` error cases |

### Partial standard support

| Area | Read | Write |
|---|---|---|
| Byte order | II and MM; both classic and BigTIFF | II and MM; classic and BigTIFF |
| Bit depth | 1, 2, 4, 8, 16, 32 unsigned int; 16, 32, 64 IEEE float; output always normalised to 8-bit | 1 (CCITT bilevel), 8, 16 unsigned int; 2/4/32/64, float and complex not written |
| Compression | NONE, PackBits, LZW (TIFF early-change), Deflate (tag 8 zlib; tag 32946 zlib or raw), CCITT G3 1D/2D and G4, JPEG (tags 6/7, with/without JPEGTables, including CMYK+JPEG) | auto (Deflate when smaller, else NONE), NONE, Deflate (tag 8 zlib), PackBits, LZW, CCITT G3 1D/2D, G4; JPEG write unsupported |
| Layout | Strips and tiles (8/16-bit tiles) | Strips (rows-per-strip) and tiles (8/16-bit) |
| Photometric | WhiteIsZero, BlackIsZero, RGB, Palette, Separated (CMYK), YCbCr (1x1 uncompressed; JPEG via decoder) | BlackIsZero (gray/bilevel), RGB |
| Predictor | 1, 2 (8/16-bit horizontal), 3 (floating-point, 16/32/64) | 1, 2 (LZW/Deflate); predictor 3 write unsupported |
| Planar config | 1 (chunky) only | 1 only |
| Orientation | 1–8, normalised to upright on decode | 1–8 tag written; pixels stored as supplied |
| Alpha | ExtraSamples=2 → straight RGBA32 (4 channels, verbatim); ExtraSamples=1 → straight RGBA32 via de-premultiplication (`a==0→0`, else `min(255, floor((2*c*255+a)/(2a)))`, round-half-up) | No alpha write |
| Multi-page | IFD chain; 1,000,000-directory cap; cycles rejected | IFD chain in input order; per-page dimensions and pixel format |
| Limits | whole-buffer decode: width/height ≤ 32768; ≤ 20,000,000 pixels per page. Streaming path: no dimension/pixel cap; bounded by per-block working and output budgets | same limits; ≤ 1,000,000 blocks; classic output must fit 32-bit offsets |

Known decode limits: 12-bit/other depths, PlanarConfiguration 2, YCbCr
subsampling other than 1x1 for uncompressed data, T6 options != 0, JPEG
arithmetic/12-bit/lossless streams (inherited from `quirewise-jpeg`), SubIFDs,
and ICC/colour-management application are not supported; such input returns a
documented error instead of a partial image. CMYK uses the historical Image
formula (no ICC profile) and matches the reference within ±1 per sample.

## API

```c
#include "quirewise/tiff/tiff.h"

QwTiffPageInfo info;
QwTiffImage image;
size_t pages = 0;

if (!qwtiff_probe(data, size)) { /* not a TIFF */ }
qwtiff_page_count(data, size, &pages);
qwtiff_page_info(data, size, 0, &info);      /* metadata without pixels */
if (qwtiff_decode_page(data, size, 0, &image) == QW_STATUS_OK) {
    /* image.pixels: tightly packed GRAY8, RGB24 or RGBA32 (associated and unassociated alpha both straight), upright */
    qwtiff_image_free(&image);
}

/* Single-page encode (NULL options = historical writer defaults). */
uint8_t *out = NULL;
size_t out_size = 0;
qwtiff_encode_image(&image, NULL, &out, &out_size);
qwtiff_buffer_free(out);

/* Multi-page encode; directories follow pages[0..page_count-1]. */
qwtiff_encode_pages(pages, page_count, &options, &out, &out_size);
```

The public header documents the full contract. Summary:

* **Statuses** (`QwStatus`): `OK`; `INVALID_ARGUMENT` (NULL, empty, bad page
  index, inconsistent encode input/options); `FORMAT` (not TIFF, malformed or
  cyclic directory, offset/table out of range); `UNSUPPORTED` (valid TIFF in an
  unsupported subset, or unsupported write option); `DECODE` (corrupt/truncated
  compressed strip after a valid directory); `RESOURCE_LIMIT`; `OUT_OF_MEMORY`.
* **Ownership**: decoded pixels belong to `QwTiffImage` and are released with
  `qwtiff_image_free()`; encoded streams are released with
  `qwtiff_buffer_free()`. Both accept NULL. Do not mix them.
* **Failure**: output arguments are reset before any validation, so a failed
  call leaves `image.pixels == NULL`, `image.size == 0`, `out_data == NULL`,
  `out_size == 0` and `*out_count == 0`.
* **Threading**: no global mutable state; separate streams/images can be
  processed concurrently. A single image/stream handle must not be shared
  without external synchronisation.

The ABI is versioned with `QUIREWISE_TIFF_ABI_VERSION` and
`qwtiff_abi_version()`. Adding entry points is additive; changes to existing
declarations or structure layouts bump the ABI version. **0.10.x keeps ABI 1**:
the M7 streaming entry points, option/stats/probe/session structures and the
`QwTiffReader`-based positional page functions are appended to the header;
all existing declarations, structure layouts and enum values (GRAY8/RGB24/
GRAY16/RGB48/RGBA32 = 1..5) are unchanged. The one behaviour change is
ExtraSamples=1, which now decodes to straight RGBA32 instead of a composited
1/3-channel image; ExtraSamples=2 semantics are unchanged. Callers that
switch on `QwTiffPageInfo.output_channels`/`format` should accept 4 for both
alpha kinds (the M6 note already required accepting 4 for ExtraSamples=2).
`docs/capability-matrix.json` is the frozen 0.9.0 release-baseline snapshot and
is not regenerated by this feature change.
## Positional streaming (M7, 0.10.1)

The M7 read path adds an appended, additive API for opening and reading a
TIFF/BigTIFF through a caller-supplied positional byte source (`read_at`) without
ever materialising the whole file, the whole compressed stream or a whole page:

```c
QwTiffStreamOptions o = {0};
o.struct_size = sizeof(o);
o.read_at = my_read_at;          /* QwStatus (*)(void*, uint64_t, uint8_t*, size_t, size_t*) */
o.user = my_file;                /* passed to read_at / cancel */
o.total_size = file_size;        /* exact 64-bit byte count */
o.page_index = 0;                /* 0-based IFD page */
o.x = 1280; o.y = 0;             /* window in stored coordinates */
o.width = 256; o.height = 256;   /* output 256x256 (out_width/out_height 0 => window) */
o.sampling = 1;                  /* 0/1 nearest, 2 rational whole-page scale */
o.cancel = my_cancel;            /* optional cooperative poll */
o.max_working_bytes = 4u << 20;  /* checked before block/compressed allocations */
o.max_output_bytes = 1u << 20;   /* checked before the output is written */

QwTiffStreamProbe probe;
qwtiff_stream_probe(&o, &probe);                 /* no heap, header+IFD only */
uint8_t *out = malloc((size_t)probe.??0);
```

See `tests/tiff_stream_test.c` for working examples. The exact
declarations and contract text are in `include/quirewise/tiff/tiff.h`.

Entry points (all appended; existing declarations and structure layouts are
unchanged, `QUIREWISE_TIFF_ABI_VERSION` stays 1, package version is 0.10.1):

| Entry point | Purpose |
|---|---|
| `qwtiff_stream_probe(options, probe)` | Non-allocating page probe: page count, stored/upright geometry, compression, bits/samples/ExtraSamples, tiled/strip, blocks/block bytes, conservative `working_bytes`, `stream_supported` + `fallback`. Page out of range -> `INVALID_ARGUMENT`; cyclic/corrupt chain -> `FORMAT`. |
| `qwtiff_decode_region_stream(page_index, options, out_rgba, out_size, stats)` | Decodes one window into caller-owned tight straight RGBA8 (`out_w*out_h*4`); reads only the offset/count items of the blocks sampled and those blocks' bytes; decodes each needed block once and converts only output pixels. |
| `qwtiff_stream_working_bytes(probe)` | Returns `probe->working_bytes` (conservative planning estimate). The actual per-call peak is `stats.working_bytes`. |
| `qwtiff_stream_session_create/close/decode`, `qwtiff_stream_session_index_bytes`, `qwtiff_stream_session_fixed_bytes`, `qwtiff_stream_index_limit_bytes` | Optional persistent session: caches up to 4 pages' parsed layout, palette/JPEG tables and lazily each touched block's (offset, byte_count) descriptor. A repeat call on a cached page reads only the needed block payloads; descriptors touched earlier cost nothing. Decoded pixels are **not** cached. Cached index/metadata is bounded by `QW_TIFF_STREAM_INDEX_LIMIT_BYTES` (8 MiB); fixed overhead is `qwtiff_stream_session_fixed_bytes()` (2504 B here). A page that would exceed the index budget is decoded uncached instead. |
| `qwtiff_page_count_from(reader, &n)`, `qwtiff_page_info_from(reader, page, &info)` | Positional variants of `qwtiff_page_count`/`qwtiff_page_info` (`QwTiffReader` has `read_at`, `context`, `size`, counters); results equal the whole-buffer functions field for field while reading only header/directory bytes. |
| `qwtiff_decode_page_from(reader, page, &image)` | Explicit whole-page fallback through the reader; materialises the file and allocates the whole page. Not the streaming path. |

Semantics (frozen with the Image integration):

* **Coordinates** are stored (unrotated) page coordinates. `x,y,width,height` is
  the source window; `out_width`/`out_height` are the output size (0 selects
  the window size). Nearest mapping is
  `sx = x + min(width-1, floor((2*ox+1)*width/(2*out_width)))` (same for y).
  Rational (`sampling=2`, M7 canonical v2) requires `x=y=0` and maps the whole
  scaled page: `dw = max(1, round(W*scale_num/scale_den))`,
  `dh = max(1, round(H*scale_num/scale_den))` from the page dimensions; output
  pixel `o` is at scaled coordinate `scale_origin+o`; a coordinate outside
  `[0,dw) x [0,dh)` leaves the output pixel transparent `(0,0,0,0)`;
  otherwise
  `sx = min(W-1, floor((2*(scale_origin_x+ox)+1)*W/(2*dw)))` (y likewise with
  `H`/`dh`). The denominator is the ROUNDED content size, not
  `scale_den/scale_num`: this reproduces the canonical v2 fit references on
  both axes even when `W*num/den` or `H*num/den` is non-integer (e.g.
  18000x10000 at 8/75: content row 25 is source row 238, not the 239 the old
  den/num form produced). The request `width`/`height` are validated as a
  window for sampling 2 but the rational mapping always covers the whole page
  (pass the page dimensions). Nearest (sampling 0/1) is unaffected.
* **Output** is always tightly packed top-down straight RGBA8. Gray expands to
  R=G=B, palette/CMYK/YCbCr use the same conversions as the full decoder, and
  1/2/4/8/16/32-bit unsigned and 16/32/64-bit float samples are normalised to
  8 bits with the same rule. No alpha sample => A=255.
* **Alpha**: `ExtraSamples=2` (unassociated) is copied verbatim (M6 semantics
  unchanged). `ExtraSamples=1` (associated) is de-premultiplied:
  `a8 = 0 => colour 0`; otherwise
  `colour = min(255, floor((2*c8*255 + a8) / (2*a8)))` (round-half-up), alpha
  byte `a8` verbatim. `c8`/`a8` are the normalised 8-bit samples, so 16-bit
  sources are normalised first. The source file is never modified. The
  transform is lossy: distinct original colours can map to one premultiplied
  byte (e.g. alpha 2: original 100 and 101 both store 1 -> recovered 128), and
  `a8 == 0` carries no recoverable colour. The 1600x1200 corpus sample has
  259,584 fully transparent pixels (13.5%) and 8,468 tie channels (x.5
  quotients); its alpha values {0,64,128,255} make those ties 127.5, which
  both half-up and half-even round to 128, so all six crop references and the
  independent half-up reference match byte-for-byte. Other inputs can differ
  by one step between conventions (e.g. a=6,c=1: half-up 43, half-even 42);
  this package always uses the documented round-half-up rule.
* **Orientation is never applied by the stream path**: with `flags=0` a page
  whose Orientation tag is 2..8 returns `UNSUPPORTED` with
  `fallback=ORIENTATION` after reading only header/directory bytes. Callers
  (Image) fall back to an upright whole-page decode.  An opted-in caller may
  set `QW_TIFF_STREAM_FLAG_STORED_ORIENTATION`; otherwise-supported
  Orientation 2..8 pages then report `stream_supported=1`/fallback NONE and
  decode their stored pixels in stored coordinates (the caller maps display
  windows and applies the rotation/flip).  `width`/`height` remain stored,
  `output_width`/`output_height`/`orientation` remain as probed, and
  `orientation_applied` remains 0 in both modes.  For sampling=2 an
  orientation-aware caller may also set
  `QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL`: on stored axes reversed by the page
  orientation (x for 2,3,7,8; y for 3,4,6,7) exact half ties use the
  display-space floor `floor(((2*v+1)*L - 1)/(2*D))`; direct axes and
  orientations 1/5 are unchanged.  With the usual mirrored stored-tile
  origin/extents, the returned stored tile followed by caller orientation is
  exactly the display-space nearest result.  The existing whole-page API keeps
  applying Orientation 1..8.
* **Supported stream subset**: strips and tiles, chunky `PlanarConfiguration=1`,
  compression NONE, PackBits, LZW, Deflate (8 and 32946), CCITT G3 (1D/2D) and
  G4, JPEG (6/7, including JPEGTables) - the same block-level subset the whole
  decoder accepts. CMYK+JPEG (whole-decoder-only conversion) always returns
  `UNSUPPORTED` + fallback; orientations 2..8 do so unless the stored-
  orientation flag is set. There is no implicit whole-page
  fallback inside this API: unsupported layouts are reported, and callers
  decide. The stream path has no 32768/20M-pixel cap; the per-block decoded
  buffer and output buffer are bounded by budgets instead. A single strip or
  tile covering a huge page is refused by the working budget rather than
  allocated.
* **Budgets** (`RESOURCE_LIMIT` before allocation, output untouched):
  `max_output_bytes` is checked before writing; `max_working_bytes` is checked
  against the actual per-block peak before the block/compressed buffers are
  allocated. `working_bytes = metadata (palette/JPEG tables, per-call plan) +
  largest decoded block buffer + peak(compressed block buffer + codec scratch
  [CCITT bits, JPEG join, float-predictor row])`; it excludes the output buffer
  (bounded separately) and session-cached index bytes (reported as
  `index_bytes`). `temp_bytes` is the compressed+scratch part; `block_peak_bytes`
  is the largest decoded block. JPEG strips allocate inside `quirewise-jpeg`;
  those bytes are not observable, so `QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN` is
  set and `working_bytes` is a lower bound for JPEG blocks. All other paths
  count every TIFF-owned allocation.
* **Stats** (`QwTiffStreamStats`, per call): `bytes_requested/bytes_read` are
  the exact bytes asked of / returned by `read_at` in this call (header, IFD,
  descriptor items included); `blocks_total`, `blocks_decoded`,
  `strips_decoded`, `tiles_decoded`, `source_rows_scanned`,
  `source_pixels_scanned` (decoded block pixels, padded tiles included),
  `decoded_bytes`, `output_pixels/output_bytes`, `working_bytes`,
  `temp_bytes`, `block_peak_bytes`, `index_bytes`, `session_fixed_bytes`,
  `flags` (`INPUT_EXACT`; `SCRATCH_UNKNOWN` for JPEG; `SESSION_INDEX` when a
  session cache served the call), `path` (`NATIVE_REGION=2` on success, 0 on
  error), `fallback`, `page_index`, dimensions, compression, bits, samples,
  ExtraSamples, tiled/big_tiff/big_endian. `orientation_applied` is always 0.
* **Fallback values**: `NONE=0`, `UNSUPPORTED_LAYOUT=1`, `ORIENTATION=2`,
  `BUDGET_WORKING=3`, `BUDGET_OUTPUT=4`, `CANCELLED=5`, `IO=6`, `FORMAT=7`.
* **Cancellation** is polled before and during directory scans (per chunk),
  before/after each block read and decode, per output row of each block's
  pixel conversion, and before publication. A block's inner entropy decode
  (LZW/Deflate/PackBits/CCITT/JPEG library call) has no hook, so cancellation
  latency is bounded by one block's decode time; directory reads and block
  reads/uploads can be interrupted between those steps. Cancelled calls return
  `CANCELLED` with `fallback=CANCELLED`; the output content is unspecified and
  must not be published; the next call on the same session works.
* **Reader contract**: `read_at` fills exactly the requested range and sets
  `*got`. The library never requests past `total_size`. A non-OK status is
  propagated; a short result inside the declared range is `IO`; a short result
  that reaches the declared EOF first is `FORMAT` (truncated source).
  `got > size` is `IO`. Offset+size > `total_size` is `FORMAT` without calling
  the reader.
* **64-bit / BigTIFF**: all directory, table and block offsets/sizes are read
  through 64-bit paths; a BigTIFF file above 4 GiB works with first/last blocks
  and blocks crossing the 4 GiB boundary (unit test uses a virtual 6 GiB file
  with directory/tables above 4 GiB; evidence also uses a real 6 GiB file on
  NTFS). In the corpus BigTIFF 32768x32768 (7,515,109,728 B, 16,384 tiles,
  1 GiB pixels) a 64x64 window at (0,0) reads one tile: 197,088 bytes in
  0.28 ms; the crossing tile 5 at offset 4,294,867,296..4,295,063,903 reads
  197,088 bytes; all 8 corpus crops (first, last, crossing, seams) are
  byte-exact against D's independent references. Full-image rational fit
  (1920x1080 from 32768x32768, contain 1080x1080 centred at x=420) touches
  all 16,384 tiles (at 1/30.35 scale every tile contributes sampled pixels),
  reads 3,221,750,208 bytes (payload + descriptor/IFD bytes) in 0.6-1.2 s
  (varies with machine load) and produces the canonical reference exactly.
  The canonical fit refs are byte-exact for all 16 tested TIFF/BigTIFF samples,
  including the non-integer-height 18000x10000 at 8/75 (dh=1067) and the NASA
  17548x5997 BigTIFF; see `docs/capabilities.md` §2.1.

Memory/cost summary: the stateless call holds header/IFD scan staging on the
stack, palette/JPEG tables (if any), one decoded block buffer, one compressed
block buffer and decoder scratch; a 1920x1080 viewport output is 8,294,400 B
on the caller's side. For the 32768x32768 tiled BigTIFF that is
`working_bytes=393,216` and `block_peak_bytes=196,608` for any 1:1 window.
`max_working_bytes`/`max_output_bytes` are exact pre-allocation gates for these
garbage-free buffers.

## Build

The four dependencies can be supplied as installed packages (`find_package`) or
as source trees:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DQUIREWISE_TYPES_SOURCE_DIR=../quirewise-types \
  -DQUIREWISE_CCITT_SOURCE_DIR=../quirewise-ccitt \
  -DQUIREWISE_DEFLATE_SOURCE_DIR=../quirewise-deflate \
  -DQUIREWISE_JPEG_SOURCE_DIR=../quirewise-jpeg
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix ../install
```

Options:

| Option | Default | Meaning |
|---|---|---|
| `QUIREWISE_TIFF_BUILD_SHARED` | `OFF` | build `quirewise_tiff` as a shared library (DLL/SO); exports only the public `qwtiff_*` symbols |
| `QUIREWISE_TIFF_BUILD_TOOL` | `ON` | build and install `tifftool` |
| `BUILD_TESTING` | `ON` | build the C tests and the tool test |

Consuming an installed package needs only the public header and CMake config:

```cmake
find_package(QuirewiseTiff 0.10 CONFIG REQUIRED)
target_link_libraries(app PRIVATE Quirewise::Tiff)
```

The installed `QuirewiseTiffConfig.cmake` resolves `QuirewiseTypes`,
`QuirewiseCcitt`, `QuirewiseDeflate` and `QuirewiseJpeg`; install those four
packages into the same prefix (or put them on `CMAKE_PREFIX_PATH`). A complete
minimal consumer is in [`examples/`](examples/). Shared linking needs
`libquirewise_tiff.dll` (or `libquirewise_tiff.so`/`.dylib`) on the runtime
search path; the DLL links the codec dependencies statically and imports only
the platform C runtime.

## Tests

| Suite | What it proves |
|---|---|
| `quirewise_tiff_test` | 19 conformance-corpus TIFFs + 6 extra fixtures (predictor-3 extras, JPEGTables, PackBits, 4-bit palette, 4-bit gray) decode to their references; metadata/chain checks; crafted 2-bit, 4-bit palette, 8-bit alpha, fill-order-2, big-endian 16-bit and raw-Deflate reads; invalid args, garbage, truncation, out-of-range offsets, corrupt streams, unsupported subsets, resource limits, cycles and page-index errors |
| `quirewise_tiff_encode_test` | Round trips across byte orders, 8/16-bit, all write compressions, strips/tiles, predictor, orientation, BigTIFF, auto fallback, multi-page order/metadata, historical writer defaults, 1x1/odd sizes and option/input error paths |
| `quirewise_tiff_fuzz_smoke` | 21 fixtures truncated and mutated deterministically (truncation/proportion cuts, 80 mutations, garbage headers); no crash and clean failure state |
| `quirewise_tiff_stream_test` | M7 streaming: all 25 fixtures + extra variants against the full decoder for full page/sub-window/nearest/rational/edge/transparent windows; encoder round-trip variants NONE/Deflate/LZW/PackBits/CCITT G3/G4 × strips/tiles × little/big endian × classic/BigTIFF × 8/16-bit × multi-page differing sizes; ExtraSamples=1 de-premultiplication vs =2 passthrough/no alpha/16-bit RGBA/gray+alpha; virtual 6 GiB BigTIFF (first/last/crossing-4 GiB blocks, IFD and tables above 4 GiB, all pages, session); canonical rounded-content rational mapping with non-integer height (2x10 at 1/3: rows 1,5,8) and negative origin; short reads, bad offsets, truncation, cyclic IFDs, corrupt compressed block, budget boundaries with untouched output, cancellation sweep, allocation failure, session cache/eviction/reader-mismatch; `page_info_from`/`decode_page_from` equality |
| `quirewise_tiff_tool` | `tifftool` probe/info/decode/encode end-to-end and exit codes |

Offline cross-checks (not required by the build) use ImageMagick 7.1.2 and
libtiff 4.7.1 `tiffinfo`: every decoded fixture matches within the documented
tolerance, and every generated file is readable by both tools.

## 后续扩展清单（扩展计划 / Extension backlog）

以下未支持的标准特性全部保留为后续扩展项；**均不属于 0.10.1 能力，不计为
已支持，也不存在占位成功路径**。读侧位置流式/区域解码、预算、取消、统计和块描述符会话已在 0.10.1 实现（X20 仅余写回调/调用方分配器/结构化错误等）；大文件/极限资源验证（X16）部分完成（>4 GiB 与 1 GiB 像素已验，百万页/块未验）。完整表（含 TIFF 6.0/BigTIFF 章节、标签、
优先级与依赖说明）见 [docs/capabilities.md](docs/capabilities.md) 的
“后续扩展清单（扩展计划 / Extension backlog）”章节（X01–X21）。

* **P1（常见集成/读取缺口）**：JPEG 写（X01）；Alpha 写出（X02）；
  PlanarConfiguration=2 读取（X03）；12 位及更多整数位深/混合位深读取（X04）；
  16 位/浮点输出解码 API（X05）。
* **P2（标准覆盖与保真）**：调色板/CMYK/YCbCr 写出（X06）；浮点/2/4/32/64 位
  写出（X07）；预测器 3 写出（X08）；瓦片 CCITT 与瓦片 1/2/4 位读写（X09）；
  T6Options≠0 / T4Options 其余位（X10）；SubIFD/EXIF 目录（X11）；
  ICC/色彩管理（X12）；JPEG 算术/12 位/无损流（X13）；非 1×1 非压缩 YCbCr
  读取（X14）；多额外样本/扩展通道（X15）。
* **P3（平台、验证与 API）**：大文件/极限资源验证（X16）；Linux/macOS/MSVC
  实机与 CI（X17）；sanitizer/fuzz/性能（X18）；语料扩展（X19）；剩余 API
  增强（X20：写回调、调用方分配器、结构化错误详情）；编码器质量/性能优化（X21）。

**不列入扩展清单**：动画为 **不支持（N/A）**（TIFF 无帧时长/循环语义；
不提供占位动画 API）；多页已实现并实测（IFD 链顺序），不是扩展项；
图层/帧索引为 N/A；无占位实现。所有扩展项当前均为**不支持或未验**，
不构成发布日期承诺；只有实现、测试并取得证据后才会从清单移除。

## Command line tool

```sh
tifftool version
tifftool probe file.tif
tifftool info file.tif
tifftool decode file.tif 0 out.raw
tifftool encode out.tif --compression lzw --predictor 2 --page in.raw 24 16 rgb24
tifftool encode multi.tif --compression g4 --page a.raw 64 48 gray8 --page b.raw 64 48 gray8
```

Exit codes: `0` ok, `2` usage, `3` invalid argument, `4` format, `5`
unsupported, `6` decode, `7` resource limit, `8` I/O or memory, `9` internal.

## Release bundles and checksums

A release delivers all six categories: a **source archive**, the **static**
and **shared** library bundles (which contain the **public headers** and the
**CMake package**), and **SHA256SUMS** next to the archives plus a per-file
`SHA256SUMS` inside every archive. `tools/make_release.py build-all` is the
canonical reproducible path: it builds the source archive from the committed
repository (`git archive HEAD`) plus the pinned dependency source trees,
extracts it unmodified, then builds, tests and installs the static and shared
packages from that extracted source before packaging them. Text members of
every archive are normalized to UTF-8 without BOM and LF, archive members use
fixed timestamps, and `tifftool.exe`/`libquirewise_tiff.dll` are linked
without PE build timestamps whenever the active linker accepts the flag
(CMake `CheckLinkerFlag`: applied for GCC MinGW and MSVC, skipped for Zig CC
and other linkers that reject it), so the same commit and toolchain reproduce
the source, static and shared archives byte-for-byte. The lower-level `source`
and `build` subcommands remain available for inspecting or repackaging
individual classes. The source archive contains no VCS metadata, internal
directories, caches or build outputs. See
[docs/source-build.md](docs/source-build.md) for the source archive layout,
rebuild and consume instructions.

```sh
# canonical reproducible release: source archive, then static/shared bundles
# built from the extracted source archive
python tools/make_release.py build-all --repo . --deps-root <deps-dir> \
  --version 0.10.1 --platform win-x64 --work release-work --out dist
python tools/make_release.py verify --dist dist
python tools/make_release.py verify-bundle --archive dist/quirewise-tiff-0.10.1-win-x64-static.zip
python tools/make_release.py verify-bundle --archive dist/quirewise-tiff-0.10.1-src.tar.gz
```

`sha256sum -c SHA256SUMS` (or `Get-FileHash`) can independently verify the
archives. Any tampered archive, unexpected file or modified archive member is
rejected by `verify` / `verify-bundle`; the release verification record
includes tamper negatives for the static, shared and source archives.

## Provenance

The container reader, pixel decoder, predictors and colour mapping were
migrated from `quirewise-image` commit
`2a3c34121142dd0a7f355fdda22af525e07bc408` under the same Apache-2.0 license. The
old-file/function mapping and the deliberate decoder corrections are documented
in [docs/migration-from-image.md](docs/migration-from-image.md). The 19 corpus
fixtures were received through the conformance corpus mapping (conformance
`2b75153a...`, CC0-1.0 synthetic); the remaining fixtures and references are
ImageMagick 7.1.2
synthetic writes. See [tests/data/PROVENANCE.md](tests/data/PROVENANCE.md).

## Licence

Apache-2.0. See [LICENSE](LICENSE) and [SECURITY.md](SECURITY.md).

Part of the Quirewise codec family.
