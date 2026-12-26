# Dependencies

`quirewise-tiff` is a first-party C11 implementation. It contains no libtiff,
ImageMagick, MuPDF, Ghostscript or other third-party source, generated table
or binary. Compression codecs are delegated to sibling Quirewise packages that
are declared here, in `CMakeLists.txt`, in the installed
`QuirewiseTiffConfig.cmake` (`find_dependency`) and in the release bundle.

## Direct dependencies

| Package | Target | Version | Pinned commit | License | Used for |
|---|---|---|---|---|---|
| `quirewise-types` | `Quirewise::Types` | 0.2.0 | `348667a85e6fc3d6ef9dce7ca5db4cf477d7c1f3` | Apache-2.0 | `QwStatus` error taxonomy in the public header |
| `quirewise-ccitt` | `Quirewise::Ccitt` | 0.9.0 | `d240564d6424556bdf21593f7b66c03de2fbe577` | Apache-2.0 | CCITT Group 3 (T.4) and Group 4 (T.6) decoding/encoding |
| `quirewise-deflate` | `Quirewise::Deflate` | 0.9.0 | `33fbf844adc067986e44f3b875e03fd476c5b819` | Apache-2.0 | Deflate (Adobe tag 8 zlib-wrapped, old tag 32946 raw/zlib) decoding; zlib-wrapped encoding |
| `quirewise-jpeg` | `Quirewise::Jpeg` | 0.9.0 | `ac85095d597d801cef8dd45f9d25a38e988836af` | Apache-2.0 | JPEG-compressed TIFF strip decoding (including JPEGTables) |

The public header (`include/quirewise/tiff/tiff.h`) includes only
`quirewise/types/status.h` and the C standard library. The codec packages are
implementation details: they are not included by the public header and their
types do not appear in the quirewise-tiff ABI.

## How dependencies are declared

* `CMakeLists.txt` requires each target explicitly.
  * Installed packages: `find_package(QuirewiseTypes|QuirewiseCcitt|QuirewiseDeflate|QuirewiseJpeg CONFIG REQUIRED)`.
  * Source trees: `-DQUIREWISE_TYPES_SOURCE_DIR=...`, `-DQUIREWISE_CCITT_SOURCE_DIR=...`,
    `-DQUIREWISE_DEFLATE_SOURCE_DIR=...`, `-DQUIREWISE_JPEG_SOURCE_DIR=...`.
* `cmake/QuirewiseTiffConfig.cmake.in` calls `find_dependency()` for all four
  packages, so a consumer of the installed package resolves the same graph.
* The release bundle built by `tools/make_release.py` contains the headers,
  libraries/import libraries, CMake package files and licenses of these four
  packages alongside quirewise-tiff.
* The source archive built by `tools/make_release.py source` contains the
  public quirewise-tiff source, tests and docs plus the pinned source trees of
  these four packages under `deps/` (all Apache-2.0, exported from their tracked
  commits; no VCS metadata or build outputs), so it can be rebuilt in an empty
  directory without network access. See `docs/source-build.md`.

## Prohibited reverse dependencies

`quirewise-tiff` does not include, link, configure or test against
`quirewise-image`, `quirewise-pdf`, `quirewise-pdf-sdk`, `quirewise-cli` or any
local internal planning directory. CI workflows reference only public
Quirewise repositories.
Image/PDF/SDK/CLI consume this package; the dependency direction is one-way.

## Third-party tools used only offline for verification

ImageMagick 7.1.2 and libtiff 4.7.1 `tiffinfo` were used on the build machine to
cross-check decoded pixels and generated files. They are not build, runtime or
required-test dependencies and are not part of the release bundle.

## Dependency versions at verification time

The release verification record delivered with the build lists the exact
commit SHAs, commands and exit codes used for verification. The pinned SHAs
above are the working-tree commits observed when the package was built; this
repository has no remote configured in the local verification environment.
