# Changelog

All notable changes to this project are documented here. The format follows
Keep a Changelog and the project adheres to Semantic Versioning.

## [Unreleased]

### Added

- Opt-in `QW_TIFF_STREAM_FLAG_STORED_ORIENTATION` in
  `QwTiffStreamOptions.flags`.  With flags=0 the existing Orientation 2..8
  refusal is unchanged (`UNSUPPORTED`, fallback ORIENTATION, including the
  probe and both stateless/session decode paths).  With the flag set,
  otherwise-supported Orientation 2..8 pages report `stream_supported=1` /
  fallback NONE and are decoded in stored coordinates; stored pixels are
  returned unrotated, `width`/`height` stay stored, `output_width`/
  `output_height`/`orientation` stay as probed, and `orientation_applied`
  remains 0.  The caller maps display windows and applies orientation.
  ABI remains 1; no function signature or structure layout changed and no
  exported symbol was added.
- Opt-in `QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL` for `sampling=2` on oriented
  pages (used with `QW_TIFF_STREAM_FLAG_STORED_ORIENTATION`).  On stored axes
  reversed by the page orientation (x: 2,3,7,8; y: 3,4,6,7) the rational
  source index uses `floor(((2*v+1)*L - 1)/(2*D))`, matching display-space
  nearest ties after the caller applies the tile orientation.  Direct axes,
  orientations 1/5, sampling 0/1, flags=0 and stored-orientation-only behavior
  are unchanged; the flag alone does not allow oriented pages.  No ABI,
  structure layout or export change.

## [0.10.1] - 2026-12-28

### Fixed

- M7 canonical v2 rational (`sampling=2`) rounding on non-integer scales. The
  source index is now taken against the ROUNDED scaled content size:
  `dw = max(1, round(W*scale_num/scale_den))`,
  `dh = max(1, round(H*scale_num/scale_den))`,
  `sx = min(W-1, floor((2*(origin_x+ox)+1)*W/(2*dw)))` (y likewise with
  `H`/`dh`). Previously `den/num` was used; when `H*num/den` was not an integer
  this drifted by one source pixel at half-way ties (e.g. TIFF 18000x10000 at
  8/75: `dh=1067`, content row 25 mapped to source 239 instead of canonical
  238, so the D canonical fit SHA differed). The request window for sampling 2
  no longer affects the mapping: it always covers the whole page (pass the
  page dimensions; nearest sampling is unchanged). Header, README,
  capabilities §2.1 and usage updated; `quirewise_tiff_stream_test` adds a
  2x10, 1/3 scale case (source rows 1,5,8, negative-origin transparency) plus
  the corpus canonical fit re-check (16/16 byte-exact).
- Package version 0.10.1 (header, CMake project, dependencies.json,
  tool/tests version strings, release tooling). ABI remains 1; no signature or
  layout changes.

## [0.10.0] - 2026-12-28

### Added

- Positional streaming reader (appended API; ABI 1 unchanged):
  `QwTiffStreamOptions`, `QwTiffStreamProbe`, `QwTiffStreamStats`,
  `qwtiff_stream_probe`, `qwtiff_stream_working_bytes`,
  `qwtiff_decode_region_stream`, and the optional bounded block-descriptor
  session `QwTiffStreamSession` (`create`/`decode`/`close`/`index_bytes`,
  `session_fixed_bytes`, `index_limit_bytes`). `read_at`-only access to header,
  walked IFD entries, target strips/tiles and their offset/count items; no
  whole file, whole compressed stream or whole page is materialised.
- Streamed layouts: strips and tiles, classic TIFF and BigTIFF with 64-bit
  offsets (including >4 GiB files, directories/tables above 4 GiB and blocks
  crossing the 4 GiB boundary); NONE, PackBits, LZW, Deflate (8/32946), CCITT
  G3 1D/2D, G4 and JPEG (6/7 with JPEGTables); 1/2/4/8/16/32-bit unsigned and
  16/32/64-bit float normalisation; palette/CMYK/YCbCr conversions.
- Arbitrary stored-coordinate windows with nearest sampling
  `x+floor((2*ox+1)*w/(2*out_w))`, and rational whole-page scaling
  (`sampling=2`, origin in scaled space, out-of-range -> transparent black;
  full-page mapping identical to the PNG rational stream). Output is tight
  straight RGBA8; caller-owned buffer with exact `out_size`.
- Associated alpha (ExtraSamples=1) straight output: `a8==0 -> RGB 0`, else
  `min(255, floor((2*c8*255+a8)/(2*a8)))` (round-half-up) on normalised 8-bit
  samples; alpha verbatim. Unassociated alpha (ExtraSamples=2) stays verbatim.
- Pre-allocation budgets `max_working_bytes` (actual per-block peak:
  metadata + block buffer + compressed buffer + codec scratch) and
  `max_output_bytes`; `RESOURCE_LIMIT` refusals leave the output untouched.
- Per-call statistics: bytes requested/read, blocks/strips/tiles decoded, rows
  and pixels scanned, decoded bytes, working/temp/block-peak bytes, output,
  index/session bytes, path and fallback (NONE, UNSUPPORTED_LAYOUT, ORIENTATION,
  BUDGET_WORKING, BUDGET_OUTPUT, CANCELLED, IO, FORMAT); `INPUT_EXACT`,
  `SCRATCH_UNKNOWN` (JPEG-internal allocations not observable) and
  `SESSION_INDEX` flags.
- Cooperative cancellation through directory scan chunks, block reads/decodes,
  output-row conversion and before publication (inner codec decode of a single
  block has no hook; documented granularity).
- Positional page API: `QwTiffReader`, `qwtiff_page_count_from`,
  `qwtiff_page_info_from`, `qwtiff_decode_page_from` (explicit whole-page
  fallback); equal to the whole-buffer results field for field.
- `quirewise_tiff_stream_test` new CTest target: fixture/encoded-variant
  pixel equality against the full decoder for multiple windows/samplings,
  alpha cases (1/2/none/16-bit/gray), a virtual 6 GiB BigTIFF (first/last/
  crossing blocks, >4 GiB IFD and tables, sessions), negative/fault cases
  (short read, bad offsets, truncation, cyclic IFD, corrupt block, budget
  boundaries, cancellation sweep, allocation failure, session misuse).
- `docs/capabilities.md` §2.1 and `docs/usage.md` streaming sections.

### Changed

- ExtraSamples=1 (associated alpha) now decodes to straight RGBA32 (4 channels)
  instead of compositing over white to GRAY8/RGB24, in both the whole-page
  API and the streaming API. `QwTiffPageInfo.output_channels` is 4 for such
  pages and `has_alpha` is 1. ExtraSamples=2 behaviour is unchanged. This is a
  deliberate M7 semantic change, not an ABI break: all declarations, struct
  layouts and enum values are unchanged (ABI 1).
- Package version 0.10.0 (dependencies.json, CMake project, `qwtiff_version_string`).

### Fixed

- Classic TIFF directory scanning now uses the correct per-entry count width
  (4 bytes) distinct from the IFD entry-count width (2 bytes); fixed during
  M7 streaming development (affects only the new positional parser; the legacy
  whole-buffer parser was not affected).

## [Unreleased]

### Added

- `docs/capabilities.md`: authoritative capability matrix (probe/parse/decode/
  encode/animation/multi-page, read/write subsets, limits) and the follow-up
  extension backlog (X01–X21) grouped by TIFF 6.0/BigTIFF sections and
  priority, with unsupported items explicitly kept out of the supported set.
- README section “后续扩展清单（扩展计划 / Extension backlog）” and link to
  `docs/capabilities.md`; migration notes now point to the capability document.
- `docs/source-build.md` and a source-archive release category
  (`quirewise-tiff-<version>-src.tar.gz` / `-src.zip`): tracked source, tests,
  docs and extension list plus the pinned Apache-2.0 dependency source trees under
  `deps/`, exported from committed trees (no VCS metadata, cache or build
  output), deterministic and per-file checksummed.
- `tools/make_release.py source` and tar.gz bundle verification; the static and
  shared bundles now also carry `examples/` and `dependencies.json`.
- `tools/make_release.py build-all`: canonical reproducible release path —
  builds the source archive, extracts it unmodified, then builds/tests/
  installs static and shared bundles from that extracted source with the
  pinned dependency sources. Archive text is normalized to UTF-8 without BOM
  and LF, archive members use fixed timestamps, and `tifftool.exe`/
  `libquirewise_tiff.dll` omit PE build timestamps whenever the active linker
  accepts the flag (CMake `CheckLinkerFlag`: applied for GCC MinGW and MSVC,
  skipped for Zig CC).
- Local-equivalent governance checks (file size/line limits, forbidden path
  literals, dependency direction, private-header boundary, dead code/export
  symbols, extension-list presence) and their evidence.

### Changed

- `.gitattributes` now enforces `* text=auto eol=lf` for every tracked text
  file so fresh checkouts are UTF-8/LF; verified against worktree, index and a
  fresh clone (CRLF=0, BOM=0, non-UTF-8=0). Release archives normalize text
  from the pinned dependency trees and generated CMake files as well, so the
  source/static/shared archives contain no CRLF text.
- Provenance and corpus source references use a repository-neutral form; the
  historical source-tree path literals and the local temporary-directory ignore
  pattern were removed from tracked files. No reader/writer behaviour changed.

## [0.9.0] - 2026-12-16

First release as a standalone repository; TIFF support extracted from
`quirewise-image` (`2a3c34121142dd0a7f355fdda22af525e07bc408`) and extended.

### Added

- Public C API in the `qwtiff_` namespace: `qwtiff_abi_version`,
  `qwtiff_version_string`, `qwtiff_probe`, `qwtiff_page_count`,
  `qwtiff_page_info`, `qwtiff_decode_page`, `qwtiff_image_free`,
  `qwtiff_buffer_free`, `qwtiff_encode_options_default`, `qwtiff_encode_image`,
  `qwtiff_encode_pages`.
- `QwTiffImage` (single/multi-page pixels, ownership and format contract) and
  `QwTiffPageInfo` (directory metadata without decoding).
- Real multi-page encoding with IFD next-chain ordering, per-page dimensions and
  pixel formats, and a documented `QwTiffEncodeOptions` contract.
- Big-endian and BigTIFF output, 16-bit integer input (`GRAY16`/`RGB48`),
  strips and tiles, horizontal predictor, Orientation tags, PackBits, LZW and
  CCITT Group 3 (1D/2D) and Group 4 encoding.
- Automatic Deflate-when-smaller default that preserves the historical Image
  writer behaviour.
- Independent version `0.9.0` and ABI `QUIREWISE_TIFF_ABI_VERSION = 1`.
- CMake package config (`find_package(QuirewiseTiff)`), static and shared
  libraries with explicit exports, public-header install and `tifftool`.
- `README.md`, `docs/usage.md`, `DEPENDENCIES.md` and `dependencies.json` declaring
  `quirewise-types`, `quirewise-ccitt`, `quirewise-deflate` and
  `quirewise-jpeg`.
- Test corpus: 19 conformance-corpus fixtures received through the corpus mapping
  (`tests/data/ci/image/`), 3 extra fixtures and ImageMagick-derived references
  (`tests/data/extra/`, `tests/data/refs/`), with provenance.
- C test suites for read, encode, fuzz smoke, crafted subsets and negative
  cases, plus a `tifftool` end-to-end test and a minimal installed-package
  consumer example.
- `tools/make_release.py` for deterministic release bundles with per-file and
  outer `SHA256SUMS`, and a tamper-detecting verify mode.
- CI workflows for Linux, macOS and Windows, and a tagged release workflow.

### Changed relative to the Image implementation

- Malformed or truncated container/directory input now reports
  `QW_STATUS_ERR_FORMAT`; corrupt compressed data reports
  `QW_STATUS_ERR_DECODE`; an out-of-range page index reports
  `QW_STATUS_ERR_INVALID_ARGUMENT`. The historical decoder used `-6` for
  malformed directories and did not distinguish an out-of-range page.
- CCITT Group 3/4 with `PhotometricInterpretation = WhiteIsZero` now decodes
  as libtiff/ImageMagick do. BlackIsZero, used by all shipped fixtures, is
  unchanged.
- A corrupt CMYK+JPEG strip now returns an error instead of success with an
  empty image.
- Output arguments are always reset on failure; `qwtiff_page_info` exposes
  directory metadata and decoder support without decoding.

### Known limits

- Read: 12-bit/other depths, PlanarConfiguration 2, non-1x1 uncompressed YCbCr
  subsampling, T6 options != 0, JPEG arithmetic/12-bit/lossless, SubIFDs and
  colour management are unsupported (explicit errors).
- Write: JPEG, alpha, palette/CMYK/YCbCr, floating point, predictor 3,
  2/4/32/64-bit and tiled CCITT are unsupported.
- Linux, macOS and MSVC builds are configured in CI but were not executed in
  the local Windows x64 verification run.
