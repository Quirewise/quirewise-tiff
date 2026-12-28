# Building from the source archive

`quirewise-tiff-<version>-src.tar.gz` (and the equivalent `.zip`) is the
reproducible source release. It is produced by `tools/make_release.py source`
from the committed repository plus the pinned source trees of the four declared
dependencies:

```
quirewise-tiff-0.10.1/
  CMakeLists.txt  include/  src/  tests/  tools/  examples/  docs/  cmake/
  .github/  .gitattributes  .gitignore  LICENSE  README.md  CHANGELOG.md
  SECURITY.md  DEPENDENCIES.md  dependencies.json
  deps/
    README.md                    # pins, commits, licenses
    quirewise-types/             # Apache-2.0, used for QwStatus
    quirewise-ccitt/             # Apache-2.0, CCITT G3/G4
    quirewise-deflate/           # Apache-2.0, Deflate
    quirewise-jpeg/              # Apache-2.0, JPEG strip decoding
  SHA256SUMS                     # per-file manifest
```

The archive contains only public tracked source, tests, test data, docs and
the pinned dependency sources. It contains no version-control metadata,
internal planning directories, temporary directories, `__pycache__` or build
outputs; each dependency subdirectory is exported from its tracked commit.
Text files in the source archive (including the pinned dependency sources) are
normalized to UTF-8 without BOM and LF; binary fixtures are left byte-for-byte
unchanged.

## Empty-directory build with the bundled dependency sources

This yields the full 17-test CTest run (4 TIFF tests plus the dependency
packages' tests):

```sh
tar -xzf quirewise-tiff-0.10.1-src.tar.gz
cd quirewise-tiff-0.10.1
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DQUIREWISE_TYPES_SOURCE_DIR="$PWD/deps/quirewise-types" \
  -DQUIREWISE_CCITT_SOURCE_DIR="$PWD/deps/quirewise-ccitt" \
  -DQUIREWISE_DEFLATE_SOURCE_DIR="$PWD/deps/quirewise-deflate" \
  -DQUIREWISE_JPEG_SOURCE_DIR="$PWD/deps/quirewise-jpeg"
cmake --build build
ctest --test-dir build --output-on-failure
```

## Build against installed dependency packages

If the four dependency packages are installed in a prefix, only the four TIFF
tests are registered (the dependency packages are not added as subdirectories):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/install
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/install
```

## Consuming an installed static or shared release bundle

The `quirewise-tiff-<version>-<platform>-static` and `-shared` archives are
install-prefix layouts (`include/`, `lib/`, `bin/`, `lib/cmake/`, `docs/`,
`examples/`, licenses and per-file `SHA256SUMS`). Extract one and point CMake
at the extracted directory:

```sh
unzip quirewise-tiff-0.10.1-win-x64-static.zip
cmake -S quirewise-tiff-0.10.1-win-x64-static/examples \
  -B consumer-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$PWD/quirewise-tiff-0.10.1-win-x64-static"
cmake --build consumer-build
./consumer-build/qwtiff_consumer input.tif roundtrip.tif
```

For the shared bundle put its `bin/` directory (containing
`libquirewise_tiff.dll` or the platform equivalent) on the runtime search path
before running the consumer. The example reads every page, re-encodes them as a
multi-page TIFF and verifies the round trip.

## Release verification

```sh
python tools/make_release.py verify --dist dist
python tools/make_release.py verify-bundle \
  --archive dist/quirewise-tiff-0.10.1-src.tar.gz
python tools/make_release.py verify-bundle \
  --archive dist/quirewise-tiff-0.10.1-win-x64-static.zip
```

`verify` checks the outer `SHA256SUMS` against every archive in the directory
and rejects missing, unexpected or modified files. `verify-bundle` checks the
per-file `SHA256SUMS` stored inside a `.zip`, `.tar.gz` or `.tgz` archive;
modified members are rejected. The source archive is built deterministically
(fixed timestamps, sorted entries), so rebuilding the same commit and pinned
dependencies yields the same bytes.

## Rebuilding the release archives

`build-all` is the canonical reproducible release command. It builds the
source archive first, extracts it unmodified and uses that extracted tree as
the only input for the static and shared builds (the bundled
`deps/quirewise-*` trees are passed as `*_SOURCE_DIR` subprojects, so the
full 17-test suite including the dependency package tests runs in both
configurations):

```sh
python tools/make_release.py build-all --repo . --deps-root <libraries> \
  --version 0.10.1 --platform win-x64 --work release-work --out dist
```

The resulting `*-src.tar.gz`, `*-src.zip`, `*-static.zip` and `*-shared.zip`
all have LF text, fixed archive timestamps and PE binaries linked without
build timestamps whenever the active linker accepts the flag (CMake
`CheckLinkerFlag`: `-Wl,--no-insert-timestamp` on MinGW GCC, `/Brepro` on
MSVC; Zig CC and other linkers that reject it build without it), so the same
commit, pinned dependency commits and toolchain reproduce them byte-for-byte.
`source` and `build` remain available for inspecting or repackaging individual
classes; bundles they produce are normalized the same way.
