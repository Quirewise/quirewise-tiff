# Using quirewise-tiff

This guide covers the installed C API, options, error handling and the command
line tool. The public contract is declared in
`include/quirewise/tiff/tiff.h`.

Capability status, read/write subsets, limits and the follow-up extension
backlog are maintained in [capabilities.md](capabilities.md).

## Linking

```cmake
find_package(QuirewiseTiff 0.9 CONFIG REQUIRED)
target_link_libraries(app PRIVATE Quirewise::Tiff)
```

`QuirewiseTiffConfig.cmake` locates the four declared dependency packages
(`QuirewiseTypes`, `QuirewiseCcitt`, `QuirewiseDeflate`, `QuirewiseJpeg`). With
a source-tree build pass `QUIREWISE_*_SOURCE_DIR`; with an installed build pass
`CMAKE_PREFIX_PATH` containing the packages.

A consumer includes only:

```c
#include "quirewise/tiff/tiff.h"
```

## Reading

```c
QwTiffImage image;
QwStatus status = qwtiff_decode_page(data, size, page_index, &image);
if (status == QW_STATUS_OK) {
    /* image.width, image.height, image.channels, image.format,
       image.pixels (tightly packed row-major, upright) */
    qwtiff_image_free(&image);
}
```

* `qwtiff_probe(data, size)` returns 1 for a recognised TIFF/BigTIFF header with
  an in-range first IFD.
* `qwtiff_page_count(data, size, &count)` walks the whole IFD chain, rejects
  cycles and caps pathological chains at 1,000,000 directories.
* `qwtiff_page_info(data, size, page, &info)` reports directory metadata
  without decoding pixels. `info.decode_supported` says whether the metadata
  is accepted by the decoder; `info.decode_status` is the status the decoder
  would return for metadata-level reasons (strip/tile data errors are only
  detected by `qwtiff_decode_page`).
* `qwtiff_decode_page(data, size, page, &image)` applies Orientation 1–8 and
  returns 8-bit GRAY8 (`channels == 1`), RGB24 (`channels == 3`) or RGBA32
  (`channels == 4`) pixels. The 16/32/64-bit and float inputs are normalised
  to 0..255. A page with ExtraSamples=2 (unassociated/straight alpha)
  decodes to RGBA32: RGB is the stored colour and alpha is the fourth byte
  verbatim. ExtraSamples=1 (associated alpha) is still composited over white
  (the historical Image behaviour). Palette, CMYK and YCbCr are converted
  to RGB24 (RGBA32 when the page has unassociated alpha).
* `page_index` is zero-based in IFD chain order. An index at or past the page
  count returns `QW_STATUS_ERR_INVALID_ARGUMENT`.

Decoded images own their pixel buffer. `qwtiff_image_free()` is idempotent and
accepts a zeroed structure or NULL.

## Writing

```c
QwTiffEncodeOptions options;
qwtiff_encode_options_default(&options);

QwTiffImage page0 = {0};
page0.pixels = gray_pixels;       /* tightly packed */
page0.width = 64; page0.height = 48;
page0.channels = 1; page0.format = QW_TIFF_PIXEL_GRAY8;

uint8_t *stream = NULL;
size_t stream_size = 0;
QwStatus status = qwtiff_encode_pages(&page0, 1, &options,
                                      &stream, &stream_size);
if (status == QW_STATUS_OK) {
    /* stream is malloc-owned; release with qwtiff_buffer_free(stream) */
}
```

`qwtiff_encode_image()` is the single-page convenience form. `pages` are
linked into the directory chain in array order. `options` may be NULL for the
documented defaults; the same options apply to every page.

### Input formats

| `QwTiffImage.format` | `channels` | Pixel layout |
|---|---|---|
| `QW_TIFF_PIXEL_GRAY8` | 1 | one `uint8_t` per pixel |
| `QW_TIFF_PIXEL_RGB24` | 3 | R, G, B `uint8_t` triplets |
| `QW_TIFF_PIXEL_GRAY16` | 1 | one host-endian `uint16_t` per pixel (cast `pixels`) |
| `QW_TIFF_PIXEL_RGB48` | 3 | three host-endian `uint16_t` values per pixel |

Rows are tightly packed with no padding. 16-bit samples are converted to the
selected file byte order by the writer. `channels` must match the format.

### Options

| Field | Values | Notes |
|---|---|---|
| `compression` | `0` auto; `QW_TIFF_COMPRESSION_NONE`, `_DEFLATE`, `_PACKBITS`, `_LZW`, `_CCITT_G3`, `_CCITT_G4` | `0` reproduces the historical writer: Deflate when it shrinks the data, otherwise uncompressed; predictor 2 or tiling forces Deflate. JPEG/old Deflate/other values return `UNSUPPORTED`. |
| `big_endian` | 0/1 | `II` little endian / `MM` big endian (header, tags and 16-bit samples). |
| `big_tiff` | 0/1 | classic TIFF (42) or BigTIFF (43, 64-bit offsets). |
| `orientation` | 0 or 1–8 | 0 means 1. Written as the Orientation tag; the supplied pixels are stored unrotated. |
| `predictor` | 0/1/2 | 0/1 none; 2 horizontal differencing, allowed with `0` (auto→Deflate), Deflate and LZW. Predictor 3 write is unsupported. |
| `g3_two_dimensional` | 0/1 | Group 3 only: 1D rows (T4Options=4, byte-aligned EOL) or 2D rows (T4Options=1). |
| `rows_per_strip` | 0 or 1..32768 | 0 = one strip; ignored for tiled images. |
| `tile_width`, `tile_length` | both 0 or both 1..32768 | Both positive selects the tiled layout. |
| `reserved0`, `reserved1` | 0 | Must be zero. |

CCITT G3/G4 accept `QW_TIFF_PIXEL_GRAY8` only and threshold at 128: samples
below 128 become black, samples >= 128 become white. The decoded page returns
GRAY8 samples of 0 and 255. Tiled CCITT write is rejected.

The writer rejects unsupported requests instead of approximating: JPEG write,
2/4/32/64-bit or floating-point write, palette/CMYK/YCbCr write,
PlanarConfiguration 2, alpha write, predictor 3 write and tiled CCITT.

## Errors

| Status | When |
|---|---|
| `QW_STATUS_ERR_INVALID_ARGUMENT` | NULL/empty input, bad page index, inconsistent image description or options |
| `QW_STATUS_ERR_FORMAT` | not TIFF, malformed header/directory, cyclic IFD chain, tag or strip/tile table out of range |
| `QW_STATUS_ERR_UNSUPPORTED` | valid TIFF/request outside the supported subset |
| `QW_STATUS_ERR_DECODE` | corrupt or short compressed strip/tile after a valid directory |
| `QW_STATUS_ERR_RESOURCE_LIMIT` | dimensions over 32768, > 20,000,000 pixels, > 1,000,000 blocks, or classic output exceeding 32-bit offsets |
| `QW_STATUS_ERR_OUT_OF_MEMORY` | allocation failure |

All output arguments are reset before validation: a failed call leaves
`image.pixels == NULL`, `image.size == 0`, `out_data == NULL`, `out_size == 0`
and `*out_count == 0`.

## Command line tool

```
tifftool version
tifftool probe <file>                       # 0 tiff / 1 not-tiff
tifftool info <file>                        # page count and per-page metadata
tifftool decode <file> <page> <out.raw>     # GRAY8 or RGB24 raw bytes
tifftool encode <out.tif> [options] --page <in.raw> <w> <h> <format> [...]
```

Encode options: `--compression auto|none|deflate|packbits|lzw|g3|g4`,
`--big-endian`, `--bigtiff`, `--predictor 1|2`, `--rows N`, `--tile W L`,
`--orientation N`, `--g3-2d`.

Exit codes: `0` ok, `2` usage, `3` invalid argument, `4` format, `5`
unsupported, `6` decode, `7` resource limit, `8` I/O or memory, `9` internal.

## Verification helpers

```sh
# C tests (also exercises the installed-package consumers in CI)
ctest --test-dir build --output-on-failure

# Release bundle and checksum verification
python tools/make_release.py build --prefix install-static --version 0.10.1 \
  --platform win-x64 --mode static --out dist
python tools/make_release.py build --prefix install-shared --version 0.10.1 \
  --platform win-x64 --mode shared --out dist
python tools/make_release.py source --repo . --deps-root <deps-dir> \
  --version 0.10.1 --out dist
python tools/make_release.py verify --dist dist
python tools/make_release.py verify-bundle \
  --archive dist/quirewise-tiff-0.10.1-src.tar.gz
python tools/make_release.py verify-bundle \
  --archive dist/quirewise-tiff-0.10.1-win-x64-static.zip
```

The source archive (`quirewise-tiff-<version>-src.tar.gz` / `-src.zip`) contains
the tracked source, tests and docs plus the pinned dependency source trees under
`deps/`; see [source-build.md](source-build.md) for the empty-directory rebuild
and consumer instructions.


## Positional streaming API (M7, 0.10.1)

The whole-buffer functions above are unchanged. For large images use the
appended positional API. There is no file buffer: supply a `read_at` callback
and the exact 64-bit total size; the library asks only for header/directory
bytes, the offset/count items of sampled strips/tiles and those blocks' bytes.

```c
static QwStatus my_read(void *user, uint64_t off, uint8_t *dst, size_t n,
                        size_t *got)
{
    /* pread-style read from your file at 64-bit offset; 0..n bytes, *got set */
    return read_from_my_file(user, off, dst, n, got);
}

QwTiffStreamOptions o = {0};
o.struct_size = sizeof(o);
o.read_at = my_read;
o.user = my_file;
o.total_size = my_file_size;      /* exact logical size, 64-bit */
o.page_index = 0;                 /* 0-based IFD page */
o.x = 16256; o.y = 16256;         /* stored-coordinate window */
o.width = 256; o.height = 256;    /* window size; out_* = 0 -> window size */
o.sampling = 1;                   /* 0/1 nearest, 2 rational whole-page */
o.cancel = my_cancel; o.cancel_user = my_cancel_state; /* optional */
o.max_working_bytes = 4u * 1024u * 1024u;   /* 0 = uncapped */
o.max_output_bytes = 1u * 1024u * 1024u;    /* 0 = uncapped */

QwTiffStreamProbe probe;
if (qwtiff_stream_probe(&o, &probe) == QW_STATUS_OK && probe.stream_supported) {
    uint32_t ow = o.out_width ? o.out_width : o.width;
    uint32_t oh = o.out_height ? o.out_height : o.height;
    uint8_t *rgba = malloc((size_t)ow * oh * 4u);
    QwTiffStreamStats st;
    QwStatus rc = qwtiff_decode_region_stream(o.page_index, &o, rgba,
                                              (size_t)ow * oh * 4u, &st);
    if (rc == QW_STATUS_OK) {
        /* rgba: tight straight RGBA8; st.bytes_read, st.blocks_decoded,
         * st.working_bytes, st.temp_bytes, st.block_peak_bytes, st.output_bytes */
    }
    free(rgba);
}
```

* With `o.flags = 0`, `probe.stream_supported == 0` with
  `fallback == QW_TIFF_STREAM_FALLBACK_ORIENTATION` means Orientation is
  2..8: apply orientation in your upright fallback path (the stream decoder
  never rotates).  For otherwise-supported Orientation 2..8 pages an
  orientation-aware caller may set
  `o.flags = QW_TIFF_STREAM_FLAG_STORED_ORIENTATION`: probe then reports
  `stream_supported=1`/fallback NONE and decode returns the stored pixels in
  stored coordinates; the caller maps its display window and applies the
  rotation/flip using `probe.orientation`, `probe.width/height` (stored) and
  `probe.output_width/output_height` (upright).  `orientation_applied` is 0.
  For display-space rational sampling, also set
  `o.flags = QW_TIFF_STREAM_FLAG_STORED_ORIENTATION |
  QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL`: the caller supplies the mirrored
  stored-space tile origin/extents for its display-space request, and on
  stored axes reversed by `probe.orientation` (x for 2,3,7,8; y for 3,4,6,7)
  exact half ties use `floor(((2*v+1)*L - 1)/(2*D))`.  Direct axes and
  orientations 1 and 5 are unchanged; applying the orientation to the
  returned stored tile gives the display-space nearest result.  The flag
  alone does not permit oriented pages and does not affect sampling 0/1.
  Other fallback values: 1 layout
  unsupported, 3/4 budget, 5 cancelled, 6 I/O, 7 format (see the header).
* Windows are in stored coordinates; the output is always 4-channel straight
  RGBA8. `ExtraSamples=1` is de-premultiplied with `a8==0 -> RGB 0`, else
  `min(255, floor((2*c8*255+a8)/(2*a8)))`; `ExtraSamples=2` passes through
  verbatim; no alpha gives `A=255`.
* Rational sampling (`sampling = 2`, M7 canonical v2): `x = y = 0`,
  `scale_num/scale_den` is the source-to-scaled ratio and
  `scale_origin_x/y` is the scaled coordinate of output pixel 0. The scaled
  content size is `dw = max(1, round(W*scale_num/scale_den))`,
  `dh = max(1, round(H*scale_num/scale_den))` (page dimensions `W x H`).
  Output pixel `(ox,oy)` maps to scaled `(origin_x+ox, origin_y+oy)`; outside
  `[0,dw) x [0,dh)` the pixel stays `(0,0,0,0)`; otherwise the source index is
  `sx = min(W-1, floor((2*(origin_x+ox)+1)*W/(2*dw)))` and likewise `sy` with
  `H`/`dh`. The denominator is the rounded content size, not `den/num`, so
  canonical fit references match on both axes even for non-integer
  `H*num/den` (18000x10000 at 8/75: dh=1067, content row 25 -> source 238,
  not 239). To place a `dw x dh` scaled image at canvas offset `(cx, cy)`
  inside a `vw x vh` viewport pass `out_width=vw`, `out_height=vh`,
  `scale_num/scale_den` reduced from the contain scale, `scale_origin_x=-cx`,
  `scale_origin_y=-cy`, and the page dimensions as `width`/`height` (for
  sampling 2 the window width/height are validated but the mapping always
  covers the whole page). Nearest sampling is unaffected.
* A session reuses parsed page metadata and touched block descriptors:

```c
QwTiffStreamSession *s = NULL;
qwtiff_stream_session_create(&o, &s);
for (;;) {
    QwStatus rc = qwtiff_stream_session_decode(s, &o, rgba, rgba_size, &st);
    /* repeat calls on the same page read only the needed block payloads;
     * st.index_bytes / qwtiff_stream_session_index_bytes(s) report cached
     * bytes; qwtiff_stream_session_fixed_bytes() is fixed overhead. */
}
qwtiff_stream_session_close(s);
```

* Memory accounting: `working_bytes` covers TIFF-owned metadata, the largest
  decoded block, the compressed block buffer and codec scratch; it excludes
  the caller's output buffer (bounded by `max_output_bytes`) and session-cached
  bytes (`index_bytes`). JPEG strip decoding allocates inside `quirewise-jpeg`;
  those internal bytes are unknown, flagged by `QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN`,
  and `working_bytes` is a lower bound for those blocks. For all other
  compressions every TIFF allocation is counted.
* Positional page access without streaming: `qwtiff_page_count_from`,
  `qwtiff_page_info_from` take a `QwTiffReader {struct_size, context, size,
  read_at, bytes_requested, bytes_read}` and equal the whole-buffer results
  without reading pixel data. `qwtiff_decode_page_from` is an explicit
  whole-file/whole-page fallback.
* Limits: no 32768/20M-pixel cap in the stream path; a single strip/tile that
  covers a huge page is refused by `max_working_bytes` (set a budget for large
  pages). Unsupported layouts never silently full-decode; the caller decides.

See `tests/tiff_stream_test.c` for complete streaming API examples.
