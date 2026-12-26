# Migration from the quirewise-image TIFF implementation

This repository owns the TIFF format. The reader, predictor/colour logic and
the TIFF writer were migrated from `quirewise-image` at commit
`2a3c34121142dd0a7f355fdda22af525e07bc408` (Apache-2.0, Copyright (c) 2026 Quirewise
contributors) and adapted to a standalone C ABI. No code was copied from
libtiff, ImageMagick or any other third-party project.

Old files below are named relative to the historical Image source tree (the
`formats/image` directory, the image module and its tests). Capability status
and the follow-up extension list are maintained in [capabilities.md](capabilities.md).

## Old files and functions -> new location

| Old file (Image `2a3c341...`) | Old function / symbol | New location | New symbol |
|---|---|---|---|
| `formats/image/tiff_private.h` | `QwTiffFile`, `QwTiffDirectory`, `QwTiffField`, `QwTiffImageInfo`, tag/compression/photometric enums, internal declarations | `src/tiff_internal.h` | same internal structs; public constants moved to `include/quirewise/tiff/tiff.h` |
| `formats/image/tiff_decode.h` | `qwimage_tiff_probe`, `qwimage_tiff_page_count`, `qwimage_tiff_decode_page` | `include/quirewise/tiff/tiff.h` | `qwtiff_probe`, `qwtiff_page_count`, `qwtiff_decode_page` (plus new `qwtiff_page_info`) |
| `formats/image/tiff_parse.c` | `tiff_range_ok`, `tiff_read_uint`, `tiff_parse_header`, `tiff_parse_directory`, `tiff_type_size`, `tiff_find_field`, `tiff_field_item`, `tiff_tag_scalar`, `tiff_get_page_directory`, `tiff_read_repeated_sample`, `tiff_parse_image_info` | `src/tiff_parse.c` | same names (static or `QW_TIFF_LOCAL`), now returning `QwStatus` |
| `tiff_parse.c` | `qwimage_tiff_probe`, `qwimage_tiff_page_count` | `src/tiff_parse.c` | `qwtiff_probe`, `qwtiff_page_count`; added `qwtiff_page_info` and raw-directory extraction |
| `formats/image/tiff_decode.c` | `qwimage_tiff_decode_page` | `src/tiff_decode.c` | `qwtiff_decode_page` |
| `tiff_decode.c` | `tiff_unpack_packbits`, `tiff_read_lzw_code`, `tiff_unpack_lzw`, `tiff_inflate_attempt`, `tiff_unpack_deflate`, `tiff_decode_jpeg_strip`, `tiff_reverse_byte`, `tiff_apply_fp_predictor`, `tiff_decode_block`, `tiff_decode_strip`, `tiff_read_sample`, `tiff_half_to_float`, `tiff_read_unit`, `tiff_unit_byte`, `tiff_unit_sample`, `tiff_color_map`, `tiff_orient_x`, `tiff_orient_y`, `tiff_composite_alpha`, `tiff_decode_cmyk_jpeg` | `src/tiff_decode.c` | same names, static; `QwPageImage` replaced by `QwTiffImage`; `qwimage_dimensions_within_limits` replaced by `tiff_dimensions_within_limits` |
| `formats/image/image_encode.c` | `image_encode_tiff`; helpers `tiff_entry`, `encode_write_u16le`, `encode_write_u32le`; constants `QW_TIFF_ENTRY_COUNT`, `QW_TIFF_IFD_BYTES` | `src/tiff_encode.c` | `tiff_build_encoded_page` + `tiff_write_file` + `tiff_entry_scalar` / `tiff_entry_array` / `tiff_put_u16|u32|u64`; new block encoders |
| `image_encode.c` | `qwimage_encode(..., QWIMAGE_ENCODE_TIFF, ...)` adapter | Image integration layer | `qwtiff_encode_image` / `qwtiff_encode_pages` |
| `image_pages.c` | `qwimage_tiff_page_count` dispatch, `qwimage_tiff_decode_page` dispatch | Image page/sequence integration | `qwtiff_page_count`, `qwtiff_decode_page`; page index remains IFD order |
| `image_provider.c` | `qw_magic_tiff_le/be`, `"tiff"` provider registration and write provider | Image integration layer | consume `qwtiff_probe`, page APIs, writer |
| `tests/image_format_matrix_test.c` | TIFF entries (23 cases) | `tests/tiff_test.c` | 19 corpus + 6 extra fixtures against references |
| `tests/image_compression_migration_test.c` | raw-Deflate TIFF, JPEGTables TIFF, TIFF encode Deflate | `tests/tiff_test.c` (raw Deflate + JPEGTables), `tests/tiff_encode_test.c` (auto Deflate) | `raw_deflate` crafted case, `jpeg_compressed_8x8.tif`, `pattern64-auto`/`pattern64-deflate` |
| `tests/image_encode_test.c` | TIFF signature / round trip | `tests/tiff_encode_test.c` | writer round trips |
| `tests/data/formats/tiff_*.tif`, `bigtiff_rgb_24x16.tif`, `*.rgb24` | fixtures and references | `tests/data/ci/image/`, `tests/data/extra/`, `tests/data/refs/` | see `tests/data/PROVENANCE.md` |
| `tests/data/tiff/jpeg_compressed_8x8.tif` | JPEGTables fixture | `tests/data/extra/jpeg_compressed_8x8.tif` | same bytes |
| `core/architecture_metadata.h` | `QW_INPUT_RESOURCE_MAX_IMAGE_DIMENSION` (32768), `..._DECODED_PIXELS` (20,000,000) | `include/quirewise/tiff/tiff.h` | `QW_TIFF_MAX_DIMENSION`, `QW_TIFF_MAX_DECODED_PIXELS` |

## Interface changes

The old functions returned Image's `QwStatus` integers and wrote a
`QwPageImage` using Image constants (`QW_PAGE_IMAGE_GRAY8`/`RGB24`). The new
API returns `QwStatus` and writes `QwTiffImage` with `QwTiffPixelFormat`.

| Old | New | Notes |
|---|---|---|
| `qwimage_tiff_probe(data, size)` | `qwtiff_probe(data, size)` | same 1/0 result |
| `qwimage_tiff_page_count(data, size, &count)` | `qwtiff_page_count(data, size, &count)` | same chain walk, cycle detection and 1,000,000 cap; malformed input now `FORMAT` instead of `-6` |
| `qwimage_tiff_decode_page(data, size, page, &page_image)` | `qwtiff_decode_page(data, size, page, &tiff_image)` | same orientation, alpha-over-white, CMYK/YCbCr/palette/float normalisation; `QwTiffImage` records `orientation`, `page_index`, `page_count` |
| `page_image.kind` / `size` / `width` / `height` | `image.format` (`QW_TIFF_PIXEL_GRAY8`/`RGB24`), `size`, `width`, `height`, `channels` | `size == width*height*channels` |
| no metadata API | `qwtiff_page_info` | new directory/tag metadata and decoder-support status |
| `image_encode_tiff` (internal, single page, 8-bit gray/RGB, LE, one strip, auto Deflate) | `qwtiff_encode_image` / `qwtiff_encode_pages` with default options | defaults reproduce the old output semantics: classic LE, one strip, auto Deflate when it shrinks, 8-bit gray (BlackIsZero) / RGB |
| no multi-page write | `qwtiff_encode_pages` | new: ordered IFD chain, per-page dimensions/formats |

### Error mapping

| Condition | Old Image TIFF result | New `qwtiff` result |
|---|---|---|
| NULL / zero size / bad output pointer | `-1` (`QW_STATUS_ERR_INVALID_ARGUMENT`) | `QW_STATUS_ERR_INVALID_ARGUMENT` |
| Not TIFF, malformed header / directory / cycle | `-6` (`QW_STATUS_ERR_DECODE`) for header/dir; `-4` (`FORMAT`) inside info parsing | `QW_STATUS_ERR_FORMAT` |
| Page index past the chain | `-6` / `FORMAT` | `QW_STATUS_ERR_INVALID_ARGUMENT` |
| Valid TIFF outside supported subset | `-5` (`UNSUPPORTED`) | `QW_STATUS_ERR_UNSUPPORTED` |
| Corrupt/short compressed strip | `-6` (`DECODE`) | `QW_STATUS_ERR_DECODE` |
| Unit short in uncompressed strip | `-6` (`DECODE`) | `QW_STATUS_ERR_DECODE` |
| Offset/byte-count out of file range | `-4` (`FORMAT`) | `QW_STATUS_ERR_FORMAT` |
| Resource limit | `-11` (`RESOURCE_LIMIT`) | `QW_STATUS_ERR_RESOURCE_LIMIT` |

Consumers that mapped `rc != 0` to a failure are unaffected. Consumers that
branched on `-6` versus `-4` should map `QW_STATUS_ERR_FORMAT`/`_DECODE`/
`UNSUPPORTED` explicitly in their TIFF adapter.

## Deliberate behavioural corrections

1. **CCITT G3/G4 with WhiteIsZero.** The old block decoder pre-inverted the
   bilevel bits for `WhiteIsZero` and the sample conversion inverted again,
   which cancelled out for `BlackIsZero` (all shipped fixtures) but produced an
   inverted image for `WhiteIsZero`. The new decoder passes the CCITT samples
   through the same photometric mapping as every other 1-bit source and matches
   libtiff/ImageMagick for both photometrics. All historical fixtures are
   `BlackIsZero` and decode identically.
2. **Corrupt CMYK+JPEG.** `tiff_decode_cmyk_jpeg` returned `0` (`OK`) on some
   early failures with an empty image. It now returns `FORMAT`/`DECODE` as
   appropriate.
3. **Output reset.** All output arguments are reset before validation, so a
   failed call cannot leave stale pointers; the old functions left `out`
   untouched when arguments were invalid.
4. **Page traversal.** Indexed access validates the whole chain first, so a
   cyclic chain is reported as `FORMAT` even for an index inside the cycle.

No changes were made to:
* dimensions/resource limits (32768, 20,000,000 pixels);
* the accepted read subsets, predictors, orientation maths, palette/CMYK/YCbCr
  formulas, alpha-over-white composition, or the legacy writer's default
  compression rule;
* the IFD/BigTIFF grammar or the 1,000,000 page cap.

## Preconditions for removing the TIFF implementation from quirewise-image

The old Image TIFF code must not be removed until all of the following are
verified on the pinned Image candidate and by independent acceptance:

1. The 19 conformance-mapped corpus fixtures plus the 6 extra fixtures
   (predictor-3 extras, JPEGTables, PackBits, 4-bit palette, 4-bit gray) decode
   to the same references as the old Image decoder
   (pixel-exact except the existing ±1 CMYK tolerance and ±8 JPEG tolerance);
   this repository's `quirewise_tiff_test` covers them.
2. Image's TIFF tests are migrated: format matrix TIFF entries, raw-Deflate and
   JPEGTables paths, writer Deflate/signature/round trip, multipage read.
3. The writer parity check: default options still produce Deflate for
   compressible input and uncompressed for incompressible input, round-trip
   pixel equality, and the `QWIMAGE_ENCODE_TIFF` behaviour can be expressed via
   `qwtiff_encode_image`.
4. Multi-page read and write are verified end-to-end through Image's
   sequence/page layer (page count, page order, page index semantics,
   `page_first`/`page_last`).
5. Error mapping from `QwStatus` to the Image reader/writer status vocabulary
   is implemented and negative cases still fail (malformed directories,
   truncated data, bad page index, unsupported subsets).
6. The installed-package consumer check passes without Image/SDK/CLI present
   (see the release verification record).
7. No reverse dependency on Image/PDF/SDK/CLI/local internal planning
   directories exists in
   quirewise-tiff, and the capability matrix in the evidence matches the
   declared reader/writer subsets.

Until then both implementations may coexist; this repository is the target
owner. The release verification record states the current verification status
and known limits; the complete follow-up extension list (JPEG write, alpha
write, float write, predictor 3 write, tiled CCITT, PlanarConfiguration 2,
12-bit read, SubIFDs, ICC, 16-bit output API and more) is maintained in
[capabilities.md](capabilities.md).
