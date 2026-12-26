# Changelog

All notable changes to this project are documented here. The format follows
Keep a Changelog and the project adheres to Semantic Versioning.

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
