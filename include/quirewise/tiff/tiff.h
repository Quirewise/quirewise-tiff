#ifndef QUIREWISE_TIFF_H
#define QUIREWISE_TIFF_H

/*
 * TIFF / BigTIFF reader and writer, first-party implementation.
 *
 * The container layer (classic TIFF 6.0 and BigTIFF), directory chains,
 * strips, tiles, byte orders, orientation, colour conversion, predictors and
 * the existing Image writer are implemented in this repository. Compression
 * and entropy coding are delegated to the first-party sibling packages that
 * the TIFF format needs:
 *
 *   quirewise-ccitt   ITU-T T.4/T.6 Group 3 and Group 4 bilevel coding
 *   quirewise-deflate RFC 1951/1950 Deflate (zlib-wrapped and raw)
 *   quirewise-jpeg    baseline/progressive JPEG strip decoding
 *   quirewise-types   shared QwStatus error taxonomy
 *
 * No libtiff, no third-party code, no external program is used at runtime or
 * by the build. The public header depends only on quirewise/types/status.h and
 * the C standard library; the codec packages are implementation details.
 *
 * Read coverage: classic TIFF (42) and BigTIFF (43), little and big endian,
 * IFD chains, strips and tiles, compression NONE/CCITT T.4/T.6/LZW/JPEG
 * (old and new)/Deflate (old and Adobe/PKZIP)/PackBits, predictors 1/2/3,
 * integer samples 1/2/4/8/16/32-bit and IEEE float 16/32/64-bit, grayscale,
 * RGB, palette, CMYK/separated, YCbCr, alpha (unassociated alpha decodes to
 * RGBA32 straight alpha; associated alpha is still composited over white), and
 * Orientation 1..8 normalised to upright.
 *
 * Write coverage is documented on QwTiffEncodeOptions below and in README.md;
 * unsupported write subsets return QW_STATUS_ERR_UNSUPPORTED instead of a
 * mislabelled stream.
 *
 * Memory contract:
 *   - qwtiff_decode_page() returns a malloc-owned pixel buffer inside
 *     QwTiffImage. Release it with qwtiff_image_free(). It is safe to pass a
 *     zeroed QwTiffImage or NULL.
 *   - qwtiff_encode_image() / qwtiff_encode_pages() return a malloc-owned
 *     stream through out_data. Release it with qwtiff_buffer_free(). Do not
 *     mix image buffers and encoded buffers.
 *   - On any failure the output arguments are reset to NULL/0 and nothing is
 *     left allocated. Functions never partially populate an output.
 *
 * Error contract (QwStatus from quirewise/types/status.h):
 *   QW_STATUS_OK                    success
 *   QW_STATUS_ERR_INVALID_ARGUMENT  NULL pointer, zero size, page index out of
 *                                   range, inconsistent encode input
 *   QW_STATUS_ERR_FORMAT            not TIFF, malformed header/directory/IFD,
 *                                   cyclic IFD chain, tag value out of range,
 *                                   strip/tile table truncated or inconsistent
 *   QW_STATUS_ERR_UNSUPPORTED       valid TIFF carrying a feature outside the
 *                                   supported subset (e.g. PlanarConfiguration
 *                                   2, unsupported compression or bit depth,
 *                                   JPEG/JPEG-OLD write, T6 options != 0)
 *   QW_STATUS_ERR_DECODE            compressed strip/tile stream is corrupt or
 *                                   truncated after a valid directory
 *   QW_STATUS_ERR_RESOURCE_LIMIT    dimensions or pixel count exceed the
 *                                   documented limits
 *   QW_STATUS_ERR_OUT_OF_MEMORY     allocation failed
 */

#include "quirewise/types/status.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(QW_TIFF_BUILD_SHARED)
#    if defined(QW_TIFF_EXPORTS)
#      define QW_TIFF_API __declspec(dllexport)
#    else
#      define QW_TIFF_API __declspec(dllimport)
#    endif
#  else
#    define QW_TIFF_API
#  endif
#elif defined(QW_TIFF_BUILD_SHARED)
#  define QW_TIFF_API __attribute__((visibility("default")))
#else
#  define QW_TIFF_API
#endif

/* Package version (Semantic Versioning). */
#define QUIREWISE_TIFF_VERSION_MAJOR 0
#define QUIREWISE_TIFF_VERSION_MINOR 9
#define QUIREWISE_TIFF_VERSION_PATCH 0

/* Bumped only for ABI-incompatible changes to the declarations below. */
#define QUIREWISE_TIFF_ABI_VERSION 1u

/* ABI version of the linked library; compare with QUIREWISE_TIFF_ABI_VERSION. */
QW_TIFF_API uint32_t qwtiff_abi_version(void);

/* "MAJOR.MINOR.PATCH" of the linked library. */
QW_TIFF_API const char *qwtiff_version_string(void);

/* Resource limits enforced by the reader and the writer. */
#define QW_TIFF_MAX_DIMENSION ((size_t)32768u)
#define QW_TIFF_MAX_DECODED_PIXELS ((size_t)20000000u)

/* Compression values as stored in TIFF tag 259. */
#define QW_TIFF_COMPRESSION_NONE 1u
#define QW_TIFF_COMPRESSION_CCITT_G3 3u
#define QW_TIFF_COMPRESSION_CCITT_G4 4u
#define QW_TIFF_COMPRESSION_LZW 5u
#define QW_TIFF_COMPRESSION_JPEG_OLD 6u
#define QW_TIFF_COMPRESSION_JPEG 7u
#define QW_TIFF_COMPRESSION_DEFLATE 8u
#define QW_TIFF_COMPRESSION_DEFLATE_OLD 32946u
#define QW_TIFF_COMPRESSION_PACKBITS 32773u

/* PhotometricInterpretation values (tag 262). */
#define QW_TIFF_PHOTOMETRIC_WHITE_IS_ZERO 0u
#define QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO 1u
#define QW_TIFF_PHOTOMETRIC_RGB 2u
#define QW_TIFF_PHOTOMETRIC_PALETTE 3u
#define QW_TIFF_PHOTOMETRIC_SEPARATED 5u
#define QW_TIFF_PHOTOMETRIC_YCBCR 6u

/* Decoded/normalised pixel layouts accepted by the encoder. */
typedef enum QwTiffPixelFormat {
    QW_TIFF_PIXEL_GRAY8 = 1, /* one 8-bit sample per pixel */
    QW_TIFF_PIXEL_RGB24 = 2, /* three 8-bit samples per pixel, R,G,B */
    QW_TIFF_PIXEL_GRAY16 = 3, /* one host-endian uint16_t per pixel */
    QW_TIFF_PIXEL_RGB48 = 4,  /* three host-endian uint16_t per pixel, R,G,B */
    QW_TIFF_PIXEL_RGBA32 = 5  /* four 8-bit samples: straight R,G,B,A */
} QwTiffPixelFormat;

/*
 * A decoded page or an image to encode.
 *
 * For decode: pixels is malloc-owned by the library and released with
 * qwtiff_image_free(); size, width, height, channels and format describe the
 * tightly packed row-major buffer. The decoder normalises to 8-bit GRAY8,
 * RGB24 or (for ExtraSamples=2 / unassociated alpha pages) RGBA32 straight
 * alpha: samples are scaled to 0..255, an unassociated alpha sample is
 * emitted verbatim as the fourth byte, associated alpha (ExtraSamples=1) is
 * still composited over white to RGB24/GRAY8, and orientation is applied so
 * the result is upright.
 *
 * For encode: the caller owns pixels. Data must be tightly packed row-major
 * with no row padding. GRAY16/RGB48 samples are uint16_t values in host byte
 * order (cast pixels to const uint16_t *); the writer converts them to the
 * requested file byte order. size is ignored on input.
 */
typedef struct QwTiffImage {
    uint8_t *pixels;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t channels; /* 1, 3 or 4 (RGBA32 straight alpha) */
    int format;        /* QwTiffPixelFormat */
    uint32_t orientation; /* orientation tag applied (decode) or read (encode) */
    size_t page_index;    /* page this image came from (decode) */
    size_t page_count;    /* total pages in the source (decode) */
} QwTiffImage;

/*
 * Directory-level metadata for one page, without decoding pixels.
 *
 * width/height are the stored image dimensions before orientation; the
 * output_* fields are the upright dimensions a decoder would produce. The
 * raw tag values are reported even for pages the decoder rejects, so callers
 * can distinguish "probe/parse only" from "decodable". decode_supported is 1
 * when the directory metadata is within the supported subset; strip/tile data
 * errors are still reported by qwtiff_decode_page(). When decode_supported is
 * 0, decode_status carries the metadata error the decoder would return.
 */
typedef struct QwTiffPageInfo {
    uint32_t width;
    uint32_t height;
    uint32_t output_width;
    uint32_t output_height;
    uint16_t output_channels; /* 1 (GRAY8), 3 (RGB24) or 4 (RGBA32 straight alpha) when supported */

    uint16_t bits_per_sample;
    uint16_t samples_per_pixel;
    uint16_t compression;      /* TIFF compression tag value */
    uint16_t photometric;      /* TIFF photometric tag value */
    uint16_t orientation;      /* 1..8 */
    uint16_t fill_order;       /* 1 or 2 */
    uint16_t planar_configuration;
    uint16_t predictor;
    uint16_t sample_format;    /* 1 = unsigned integer, 3 = IEEE float */
    uint16_t extra_sample_type; /* 0 = none, 1 = associated alpha, 2 = unassociated */
    uint32_t rows_per_strip;
    uint32_t tile_width;
    uint32_t tile_length;

    uint64_t ifd_offset;       /* offset of this directory in the file */
    uint64_t next_ifd_offset;  /* offset of the next directory, 0 if last */
    uint64_t entry_count;      /* number of IFD entries */

    uint8_t tiled;             /* 1 when TileOffsets/TileByteCounts are used */
    uint8_t big_tiff;          /* 1 for BigTIFF (magic 43) */
    uint8_t big_endian;        /* 1 for MM byte order */
    uint8_t has_alpha;         /* 1 when an extra sample is present */

    int decode_supported;      /* 1 when qwtiff_decode_page() can decode it */
    QwStatus decode_status;    /* QW_STATUS_OK when supported, else the error */
} QwTiffPageInfo;

/*
 * Returns 1 when data begins with a recognised TIFF or BigTIFF header whose
 * first IFD lies inside the buffer, 0 otherwise. Does not validate pixel data.
 */
QW_TIFF_API int qwtiff_probe(const void *data, size_t size);

/*
 * Counts the directories in the IFD chain (page count, in file order).
 * Detects cycles and caps pathological chains at 1,000,000 directories.
 */
QW_TIFF_API QwStatus qwtiff_page_count(const uint8_t *data, size_t size,
                                       size_t *out_count);

/*
 * Parses one directory and fills *out_info. page_index is zero-based in IFD
 * chain order. Returns QW_STATUS_ERR_INVALID_ARGUMENT when page_index is past
 * the end of the chain, QW_STATUS_ERR_FORMAT for a corrupt header/directory.
 */
QW_TIFF_API QwStatus qwtiff_page_info(const uint8_t *data, size_t size,
                                      size_t page_index,
                                      QwTiffPageInfo *out_info);

/*
 * Decodes one page to 8-bit GRAY8, RGB24 or RGBA32 straight alpha (pages
 * whose ExtraSamples is 2/unassociated), upright (Orientation applied).
 * page_index is zero-based in IFD chain order. On success *out_image owns its
 * pixel buffer; on failure *out_image is zeroed.
 */
QW_TIFF_API QwStatus qwtiff_decode_page(const uint8_t *data, size_t size,
                                        size_t page_index,
                                        QwTiffImage *out_image);

/* Releases pixels owned by a QwTiffImage and zeroes the structure. */
QW_TIFF_API void qwtiff_image_free(QwTiffImage *image);

/* Releases a buffer returned by qwtiff_encode_image()/qwtiff_encode_pages(). */
QW_TIFF_API void qwtiff_buffer_free(void *buffer);

/* ------------------------------------------------------------- encoding --- */

/*
 * Options shared by every page of one encode call. Zero-initialised options
 * are valid and reproduce the historical Image writer defaults: classic TIFF,
 * little endian, one strip, orientation 1, predictor 1, automatic Deflate when
 * it shrinks the data (otherwise uncompressed), 8-bit layout from the image
 * format.
 *
 * Supported compression values:
 *   0 (auto)                       Deflate when it shrinks, else none; with
 *                                  predictor 2 or tiling, Deflate is used
 *   QW_TIFF_COMPRESSION_NONE       uncompressed
 *   QW_TIFF_COMPRESSION_DEFLATE    Adobe Deflate (tag 8, zlib-wrapped)
 *   QW_TIFF_COMPRESSION_PACKBITS   PackBits (32773)
 *   QW_TIFF_COMPRESSION_LZW        TIFF LZW with early change
 *   QW_TIFF_COMPRESSION_CCITT_G3   Group 3 (1D or 2D per g3_two_dimensional)
 *   QW_TIFF_COMPRESSION_CCITT_G4   Group 4
 * JPEG (7/6), old Deflate (32946) and other values return UNSUPPORTED.
 *
 * CCITT G3/G4 accept QW_TIFF_PIXEL_GRAY8 only and threshold at 128: samples
 * below 128 are written as black ink, samples >= 128 as white. The resulting
 * page decodes as GRAY8 with 0 (black) and 255 (white) samples.
 *
 * GRAY16/RGB48 are written as 16-bit unsigned integer samples in the selected
 * byte order; predictors 1 and 2 apply. The reader normalises decoded output
 * to 8-bit GRAY8/RGB24 regardless of stored depth.
 */
typedef struct QwTiffEncodeOptions {
    uint16_t compression;        /* 0 (auto) or QW_TIFF_COMPRESSION_* */
    uint8_t big_endian;          /* 0 = II little endian, 1 = MM big endian */
    uint8_t big_tiff;            /* 0 = classic TIFF, 1 = BigTIFF */
    uint8_t orientation;         /* 0 or 1 = none; 2..8 written as tag value */
    uint8_t predictor;           /* 0/1 = none; 2 = horizontal differencing */
    uint8_t g3_two_dimensional;  /* G3 only: 0 = 1D rows, 1 = 2D rows */
    uint8_t reserved0;           /* must be 0 */
    uint32_t rows_per_strip;     /* 0 = all rows in one strip (strips only) */
    uint32_t tile_width;         /* both tile_* > 0 selects tiled layout */
    uint32_t tile_length;
    uint32_t reserved1;          /* must be 0 */
} QwTiffEncodeOptions;

/* Fills *options with the documented defaults. NULL is accepted and ignored. */
QW_TIFF_API void qwtiff_encode_options_default(QwTiffEncodeOptions *options);

/*
 * Encodes one image as a single-page TIFF. Equivalent to qwtiff_encode_pages()
 * with page_count 1. On success *out_data is malloc-owned and *out_size is its
 * length; release it with qwtiff_buffer_free().
 */
QW_TIFF_API QwStatus qwtiff_encode_image(const QwTiffImage *image,
                                         const QwTiffEncodeOptions *options,
                                         uint8_t **out_data, size_t *out_size);

/*
 * Encodes pages[0..page_count-1] as one multi-page TIFF. Directories appear in
 * the same order as the input array (page 0 first), linked through the
 * next-IFD chain. options may be NULL for defaults; the same options apply to
 * every page. On success *out_data is malloc-owned and released with
 * qwtiff_buffer_free().
 *
 * Write subsets:
 *   - pixel formats GRAY8, RGB24, GRAY16, RGB48
 *   - compression auto, NONE, Deflate, PackBits, LZW, CCITT G3/G4
 *   - classic TIFF and BigTIFF; little and big endian
 *   - strips (rows_per_strip) and tiles (tile_width x tile_length)
 *   - predictor 1 or 2 (LZW/Deflate); orientation 1..8 tag
 *   - multiple pages with per-page dimensions and pixel formats
 * JPEG compression, 1/2/4/32/64-bit write, palette/CMYK/YCbCr write, float
 * write, PlanarConfiguration 2, alpha write and predictor 3 write are not
 * supported and are rejected rather than approximated.
 */
QW_TIFF_API QwStatus qwtiff_encode_pages(const QwTiffImage *pages,
                                         size_t page_count,
                                         const QwTiffEncodeOptions *options,
                                         uint8_t **out_data, size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_TIFF_H */
