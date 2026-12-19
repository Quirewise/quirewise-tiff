# Security policy

## Supported versions

| Version | Supported |
|---|---|
| 0.9.x | yes |

## Reporting a vulnerability

Report suspected memory-safety or denial-of-service issues privately to the
maintainers (open a GitHub security advisory on this repository, or email the
address listed in the organisation profile). Please do not open a public issue
before a fix is available.

Include the smallest input that reproduces the problem, the build flags, the
entry point (probe, page count, page info, decode, encode), the platform and
whether a compiler sanitizer was enabled.

## Design notes

- Every offset, count and byte range read from a directory is checked against
  the input buffer before use. Classic TIFF uses 32-bit and BigTIFF 64-bit
  arithmetic; multiplications are guarded against overflow.
- IFD chains are cycle-checked with slow/fast pointers; directory traversal is
  capped at 1,000,000 pages. The chain is validated before indexed access, so a
  cycle is reported as `FORMAT` even when the requested index falls inside it.
- Strip/tile tables must be consistent: counts must cover the image geometry,
  each offset/length must lie inside the buffer, and decompressed output is
  bounded by the expected block size. Codecs never write past the destination.
- Resource limits: width/height <= 32768, decoded pixels <= 20,000,000,
  directories <= 1,000,000, writer blocks <= 1,000,000. Larger requests return
  `QW_STATUS_ERR_RESOURCE_LIMIT` before large allocations.
- The decoder never returns a partially populated image as success. Output
  arguments are reset on every failure path, and callers own exactly the
  buffers documented in the public header.
- The writer validates option consistency and image geometry before encoding
  and rejects unsupported subsets rather than emitting mislabelled streams.
- The build links only the C standard library and the four declared Quirewise
  codec packages; no third-party TIFF/imaging library is present.
- Fuzz smoke coverage truncates and mutates every fixture; the release build
  can additionally be compiled with sanitizers by the caller
  (`-DCMAKE_C_FLAGS=-fsanitize=address,undefined` on GCC/Clang).
