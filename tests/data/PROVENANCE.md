# Test data provenance

All files in `tests/data/` are synthetic images or raw RGB reference bytes derived from them. They contain no third-party imagery, no scanned documents and no personal data.

## Conformance corpus (`ci/image/`, 19 files)

Received through the conformance corpus mapping from `quirewise-conformance` `2b75153a99e6b51fda87bb49410d26559f1c2e61` (the files are byte-identical to `quirewise-image` `tests/data/formats/`). License: CC0-1.0, redistributable, origin: synthetic. Provenance of the pixel content follows `quirewise-image` `tests/data/PROVENANCE.md`: ImageMagick 7.1.2 writes of synthetic gradients (the two-page file is a two-page ImageMagick write; `tiff_g32d_64x48.tif` was encoded by the Quirewise CCITT encoder from a deterministic border pattern; `bigtiff_rgb_24x16.tif` is a BigTIFF rebuild of an ImageMagick write).

| Entry | File | SHA-256 | Bytes | License | Source (quirewise-conformance) |
|---|---|---|---|---|---|
| `tiff-tiled-01` | `tests/data/ci/image/tiff_tiled_16x12.tif` | `4b82fdccc5252ae4d38e4291880fd96007e2453c588167c6dd30dffa7d4de976` | 436 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_tiled_16x12.tif` |
| `tiff-g4-01` | `tests/data/ci/image/tiff_g4_64x48.tif` | `1a02161b8fe4d26d5e2201709f88507470537f933792b9e11052096af1e2412f` | 224 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_g4_64x48.tif` |
| `tiff-g3-01` | `tests/data/ci/image/tiff_g3_64x48.tif` | `d9486902e0058a2105de1af4e6174532fd51a24626809896b44a54ad568901d3` | 468 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_g3_64x48.tif` |
| `tiff-g32d-01` | `tests/data/ci/image/tiff_g32d_64x48.tif` | `2a5cae7bdb77a135d82b35290603eaee977cd9151ab32aef2f85faaa757d5b5b` | 615 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_g32d_64x48.tif` |
| `tiff-float32-01` | `tests/data/ci/image/tiff_float32_16x12.tif` | `8bac946f762276dcfafc0d5754d5fe2064f382a7ad9046b79648cb1febce7437` | 2634 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_float32_16x12.tif` |
| `tiff-float32-gray-01` | `tests/data/ci/image/tiff_gray_float_16x12.tif` | `60aadcb9a89be12ff3b09bf73dd53516133d78c1b6e537eae8cfbdb6cb23fd1d` | 974 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_gray_float_16x12.tif` |
| `tiff-cmyk-01` | `tests/data/ci/image/tiff_cmyk8_16x12.tif` | `81868f11ec753aaf414c95b10ddf0cb59f7a9f35f8fa0e57c16cbfa3a900ba55` | 1046 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_cmyk8_16x12.tif` |
| `tiff-cmyk16-01` | `tests/data/ci/image/tiff_cmyk16_16x12.tif` | `7f185b8ba370a189807714677d0fd41fd2c1627d7873c6d8df8b6bfd6bd09ec9` | 416 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_cmyk16_16x12.tif` |
| `tiff-cmyk-jpeg-01` | `tests/data/ci/image/tiff_cmyk_jpeg_16x12.tif` | `dba49fb401d672c84f3fbcb77cf950c0cd12b4f7d3adfb37d66c107ab82113cc` | 730 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_cmyk_jpeg_16x12.tif` |
| `tiff-pred3-32f-01` | `tests/data/ci/image/tiff_pred3_lzw_32f.tif` | `3f5102df3ef733176c1b276ceaf115b61252f5af8d118122c90d0066454d732d` | 556 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_pred3_lzw_32f.tif` |
| `tiff-pred3-64f-01` | `tests/data/ci/image/tiff_pred3_lzw_64f.tif` | `e22fec3466a6b09906f84bf86b49023d8e14e140542ace26dbad5dac1d666144` | 712 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_pred3_lzw_64f.tif` |
| `tiff-pred3-be-01` | `tests/data/ci/image/tiff_pred3_be_32f.tif` | `1e2f676768e7ebffcdf25cbd8b03538f66a13bf972640f3d9e91028c58e9cd33` | 612 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_pred3_be_32f.tif` |
| `tiff-pred3-half-01` | `tests/data/ci/image/tiff_pred3_lzw_16f.tif` | `18cf5cb3bdc4e02a3fca88114dd32d5317375fc18f40fab10ef0f160f7e65282` | 520 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_pred3_lzw_16f.tif` |
| `tiff-bigtiff-01` | `tests/data/ci/image/bigtiff_rgb_24x16.tif` | `ea177a8e9e1419783001491db554fd9effa5fc0e565e8495e2a5aa118049691e` | 1552 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/bigtiff_rgb_24x16.tif` |
| `tiff-ycbcr-01` | `tests/data/ci/image/tiff_ycbcr_24x16.tif` | `e8c813cd3531a2d78dd4da1764966bf2cdfb0f836355159664673172198f2917` | 1428 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_ycbcr_24x16.tif` |
| `tiff-u32-01` | `tests/data/ci/image/tiff_u32_24x16.tif` | `1492c09d5fa90f41bcd51792859dd8e7667a994852b5f25e289e52023e0a295a` | 4872 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_u32_24x16.tif` |
| `tiff-orient3-01` | `tests/data/ci/image/tiff_orient3_24x16.tif` | `2a3685418321f3a632ef5329109a003ae2ae9da0f07fead16adf3185ae0ec99d` | 2568 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_orient3_24x16.tif` |
| `tiff-orient6-01` | `tests/data/ci/image/tiff_orient6_24x16.tif` | `f260baad3e9c31d2058ad1fb8070c52de10af28da70c90ae516feb01b902a648` | 2568 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_orient6_24x16.tif` |
| `tiff-multipage-01` | `tests/data/ci/image/tiff_multipage_24x16.tif` | `ec7ceb7de8107307d967f1b0419d8c620708a711ff81c5cfbfadf1fcca478453` | 5152 | CC0-1.0 | `quirewise-conformance:corpus/ci/image/tiff_multipage_24x16.tif` |

## Extra fixtures (`extra/`, 6 files)

| File | SHA-256 | Bytes | Origin |
|---|---|---|---|
| `tests/data/extra/gray4_16x12.tif` | `6b8d0d560e05852ea41d8a3ed889062295c130b734a97d01e303423d84d87aaa` | 266 | synthetic 16x12 4-bit grayscale TIFF written by ImageMagick 7.1.2 (-type Grayscale -depth 4) |
| `tests/data/extra/jpeg_compressed_8x8.tif` | `a1fa0abdd76d21481ea08240f3152747c56589ed747adcb24a237b9763f150f8` | 485 | synthetic 8x8 TIFF/JPEG fixture from Image tests/data/tiff (no third-party imagery) |
| `tests/data/extra/packbits_rgb_24x16.tif` | `35b1afb98563fbbf90da5e9178a18241f406966b7c5af7a50561804b6fe24c3e` | 1432 | synthetic 24x16 gradient written by ImageMagick 7.1.2 with PackBits (RLE) compression |
| `tests/data/extra/palette4_16x12.tif` | `4d3f2986bcdd612b70f63c25c99ebf8d78d62e2549e8d7e8f4059f3f08d7c7b7` | 374 | synthetic 16x12 4-bit palette TIFF written by ImageMagick 7.1.2 (-colors 8 -type Palette -depth 4) |
| `tests/data/extra/tiff_pred3_gray_32f.tif` | `c26eedd6ce4e18ce00030c35ce8e61b1741d2e2bf0c7a0719b84aa9ca1b5d578` | 358 | synthetic gradient written by ImageMagick 7.1.2 (floating-point predictor grayscale extra; from Image tests/data/formats) |
| `tests/data/extra/tiff_pred3_zip_32f.tif` | `e468b3b7e8eee6063b192135f19f58a5843b3401a93b119293296f3ac85daf19` | 546 | synthetic gradient written by ImageMagick 7.1.2 (floating-point predictor + Deflate extra; from Image tests/data/formats) |

## References (`refs/`, 25 files)

Generated offline from the fixtures with ImageMagick 7.1.2: `magick <fixture> -depth 8 RGB:<ref>` (grayscale expanded to RGB by ImageMagick); orientation 3/6 references use `-auto-orient`; the two-page fixture uses `magick <fixture>[0|1]` and its references are `tiff_multipage_24x16.tif.p0.rgb24` and `.p1.rgb24`. The `tiff_g32d_64x48.tif.rgb24` reference is the source bitmap itself (ImageMagick decodes the fixture to the same pixels). `extra/jpeg_compressed_8x8.tif` has no `.rgb24` reference: `tiff_test.c` expects uniform RGB (128, 64, 32) with tolerance 8, matching the historical Image test. Reference bytes are test oracles only and are shipped with the repository for regression testing.

| File | SHA-256 | Bytes |
|---|---|---|
| `tests/data/refs/bigtiff_rgb_24x16.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/gray4_16x12.tif.rgb24` | `ed7c7ed8943068aac374d33157743801c6eb379a193a3fd716cff2b9f81aaf8c` | 576 |
| `tests/data/refs/packbits_rgb_24x16.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/palette4_16x12.tif.rgb24` | `3b7ed6fde12e710036134abc496224e3c95f9e61818042c9ecec791d2bf438a1` | 576 |
| `tests/data/refs/tiff_cmyk16_16x12.tif.rgb24` | `38cfeb41a8a76de16ed2c2cb968b319e06891f94991743d1c1eb81159485abbb` | 576 |
| `tests/data/refs/tiff_cmyk8_16x12.tif.rgb24` | `38cfeb41a8a76de16ed2c2cb968b319e06891f94991743d1c1eb81159485abbb` | 576 |
| `tests/data/refs/tiff_cmyk_jpeg_16x12.tif.rgb24` | `3ce2045d46074d5c6caae1e8172cc71feaa51949b3ca6ab6794ab87851e2094b` | 576 |
| `tests/data/refs/tiff_float32_16x12.tif.rgb24` | `71b66b9efa58ce1b64e23a99471d3f93bbc5c7d5b9119f2b352a16b37eb88a85` | 576 |
| `tests/data/refs/tiff_g32d_64x48.tif.rgb24` | `516732a718b660ff6905948ce9e38d88091e2821c56d9b4c3e0764b9f45c4468` | 9216 |
| `tests/data/refs/tiff_g3_64x48.tif.rgb24` | `345e0871da7edf3a1e5bdb42ffc6b2f8462c69cce4f247f9b25402869491b9aa` | 9216 |
| `tests/data/refs/tiff_g4_64x48.tif.rgb24` | `345e0871da7edf3a1e5bdb42ffc6b2f8462c69cce4f247f9b25402869491b9aa` | 9216 |
| `tests/data/refs/tiff_gray_float_16x12.tif.rgb24` | `62075fee352ed869cff085e690f15264afc3dcbb2dbe4d695b75ec6d0ec46188` | 576 |
| `tests/data/refs/tiff_multipage_24x16.tif.p0.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_multipage_24x16.tif.p1.rgb24` | `6f84c9cdd405904d7d71be94273be26fac20750584c4dcdaef3b63f9da8f9cb4` | 1152 |
| `tests/data/refs/tiff_orient3_24x16.tif.rgb24` | `4fb18a2efd0da8a413ab85c2fab9249b3a82911e3b4632a3c0019506665a9b64` | 1152 |
| `tests/data/refs/tiff_orient6_24x16.tif.rgb24` | `201c5df18cd65eac819eb0d5fe69571373c1d35e80c6efb69d25597ae88a6cbb` | 1152 |
| `tests/data/refs/tiff_pred3_be_32f.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_pred3_gray_32f.tif.rgb24` | `d8e9a137691316806b70c6023d3f76beea1b7be01da32804e1a37580c347395d` | 1152 |
| `tests/data/refs/tiff_pred3_lzw_16f.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_pred3_lzw_32f.tif.rgb24` | `71b66b9efa58ce1b64e23a99471d3f93bbc5c7d5b9119f2b352a16b37eb88a85` | 576 |
| `tests/data/refs/tiff_pred3_lzw_64f.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_pred3_zip_32f.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_tiled_16x12.tif.rgb24` | `71b66b9efa58ce1b64e23a99471d3f93bbc5c7d5b9119f2b352a16b37eb88a85` | 576 |
| `tests/data/refs/tiff_u32_24x16.tif.rgb24` | `15660fc950b8dda120b49304648ea24c583569ac9dc842910097973d8fa6252c` | 1152 |
| `tests/data/refs/tiff_ycbcr_24x16.tif.rgb24` | `799809ca72b03e8bde5edddb85c52da56da8d1e0b8e6249717dfd7f4bd2b3abd` | 1152 |

## Machine-readable manifest

`tests/data/corpus.json` lists the same files, hashes, licenses and mapping.
