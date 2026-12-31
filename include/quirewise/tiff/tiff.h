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
#define QUIREWISE_TIFF_VERSION_MINOR 10
#define QUIREWISE_TIFF_VERSION_PATCH 1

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

/* ================================================= positional streaming === */

/*
 * M7 positional / block-streaming reader (appended API; ABI 1 unchanged).
 *
 * The functions above operate on a caller-supplied complete byte buffer. The
 * functions below read only the bytes they need through read_at(), never
 * require the whole file in memory, and never decode a whole page to produce
 * a window. Coordinates use the stored (unrotated) page geometry and must not
 * rely on a complete input buffer.
 */

/*
 * Positional byte source. read_at(user, offset, dst, size, got) must fill
 * dst[0..size) from [offset, offset+size) and set *got; it must not supply
 * bytes outside the requested range. The library never requests
 * offset+size > total_size. A non-OK QwStatus return is propagated; a short
 * result (got < size) is QW_STATUS_ERR_IO when offset+got < total_size and
 * QW_STATUS_ERR_FORMAT (truncated source) when the declared EOF was reached
 * first. got > size is QW_STATUS_ERR_IO. total_size is the exact source size.
 */
typedef QwStatus (*QwTiffStreamReadAt)(void *user, uint64_t offset,
                                       uint8_t *dst, size_t size,
                                       size_t *got);

/* Optional cooperative cancellation poll: nonzero cancels the call. It is
 * polled before and during directory scans, every block read/decode, the
 * per-pixel conversion loop (at least every row) and output publication. */
typedef int (*QwTiffStreamCancel)(void *user);

/*
 * Combined options used by probe, decode and sessions.
 *
 *   struct_size          must be sizeof(QwTiffStreamOptions)
 *   flags                must be 0
 *   read_at, user, total_size  positional byte source (read_at required;
 *                        total_size is the exact logical size in bytes,
 *                        64-bit, never the requested window)
 *   cancel, cancel_user  optional cooperative cancellation
 *   page_index           zero-based page in IFD chain order (0 = first IFD)
 *   x, y, width, height  source window in STORED coordinates; width/height
 *                        must be non-zero and the rectangle must lie inside
 *                        the stored page (x+width <= width_tag, etc.)
 *   out_width/out_height output size; 0 selects the window width/height
 *   sampling             0 or 1 = nearest neighbour; 2 = rational whole-page
 *                        scale (see below). Other values are INVALID_ARGUMENT.
 *   scale_num/scale_den  sampling 2: scale = scale_num / scale_den
 *   scale_origin_x/y     sampling 2: scaled-space coordinate of output 0
 *   max_output_bytes     0 = uncapped. output pixels*4 bytes is checked
 *                        against it BEFORE the output buffer is allocated.
 *   max_working_bytes    0 = uncapped. The call's peak non-output working set
 *                        is checked against it BEFORE the corresponding
 *                        allocation (directory metadata, block buffers,
 *                        compressed block buffer, decompression scratch).
 *                        working_bytes = metadata (palette/JPEG tables/scan
 *                        staging) + largest decoded block buffer + peak over
 *                        decoded blocks of (compressed block buffer + codec
 *                        scratch: CCITT bits, float-predictor row, JPEG join).
 *                        It EXCLUDES the output buffer, which is bounded
 *                        separately by max_output_bytes, and excludes
 *                        session-cached index bytes (index_bytes).
 *
 * Coordinates / sampling:
 *   - Coordinates are stored (unrotated) page coordinates.  By default
 *     (flags == 0) a page whose Orientation tag is 2..8 is not streamed
 *     (QW_STATUS_ERR_UNSUPPORTED, fallback ORIENTATION) and callers apply
 *     rotation/flip themselves.  If the caller sets
 *     QW_TIFF_STREAM_FLAG_STORED_ORIENTATION, otherwise-supported
 *     Orientation 2..8 pages are accepted and return their stored pixels in
 *     stored coordinates; the caller remains responsible for applying the
 *     orientation using probe.orientation and output_width/output_height.
 *   - sampling 0/1: output pixel (ox,oy) maps to
 *       sx = x + min(width-1,  floor((2*ox+1)*width  / (2*out_width)))
 *       sy = y + min(height-1, floor((2*oy+1)*height / (2*out_height)))
 *   - sampling 2 (M7 canonical v2 whole-page fit rule): x and y must be 0.
 *     The scaled page/content size is
 *       dw = max(1, round(width_tag  * scale_num / scale_den)),
 *       dh = max(1, round(height_tag * scale_num / scale_den))
 *     (round-half-up). Output pixel ox maps to scaled_x = scale_origin_x+ox;
 *     a scaled coordinate outside [0, dw) x [0, dh) leaves the output pixel
 *     transparent black (0,0,0,0). Otherwise the source index is taken
 *     against the ROUNDED content size (not against scale_den/scale_num):
 *       sx = min(width_tag-1,  floor((2*scaled_x+1)*width_tag  / (2*dw)))
 *       sy = min(height_tag-1, floor((2*scaled_y+1)*height_tag / (2*dh)))
 *     This reproduces the canonical fit references exactly for both axes
 *     even when width*num/den or height*num/den is not an integer (the old
 *     den/num form drifted by one source pixel at half-way ties). The whole
 *     scaled page is mapped; the request window width/height are validated
 *     as a window but do not change the rational mapping (pass the page
 *     dimensions, x=y=0, for standard fit use).  With
 *     QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL and a reversed stored axis, the
 *     tie choice uses ((2*scaled+1)*L - 1) / (2*D) instead of the old floor;
 *     see the flag description.  Nearest (sampling 0/1) is unaffected.
 *
 * Output: tightly packed, top-down, straight RGBA8, out_width*out_height*4
 * bytes. The output dimensions are returned in the stats; the caller must
 * allocate exactly that many bytes and pass their count as out_size.
 *   - grayscale -> R=G=B; palette, CMYK, YCbCr are converted with the same
 *     rules as qwtiff_decode_page();
 *   - 1/2/4/8/16/32-bit unsigned and 16/32/64-bit IEEE float samples are
 *     normalised to 8 bits with the same rule as the full decoder;
 *   - no alpha sample: A=255;
 *   - ExtraSamples=2 (unassociated): RGB copied verbatim, A verbatim (M6
 *     semantics unchanged);
 *   - ExtraSamples=1 (associated): the stored colour is premultiplied by the
 *     alpha sample. Output is straight:
 *       a8 = alpha normalised to 0..255, c8 = stored colour normalised 0..255
 *       a8 == 0 : colour = 0                          (original colour lost)
 *       a8 != 0 : colour = min(255, round(c8*255 / a8))
 *                 round-half-up = floor((2*c8*255 + a8) / (2*a8))
 *     The alpha byte is a8 verbatim. De-premultiplication is lossy: source
 *     colour detail below 255/a8 quantisation is not recoverable, and a8==0
 *     carries no colour. The source file is never modified.
 */

#define QW_TIFF_STREAM_SAMPLING_NEAREST 1u
#define QW_TIFF_STREAM_SAMPLING_RATIONAL 2u
/* Opt in to stored-coordinate streaming for otherwise-supported pages whose
 * Orientation tag is 2..8.  When clear (0), those pages keep the original
 * refusal (UNSUPPORTED, fallback ORIENTATION).  The flag never applies the
 * orientation transform; width/height remain stored and output_width/height
 * remain the upright geometry. */
#define QW_TIFF_STREAM_FLAG_STORED_ORIENTATION (1u << 0)
/* Opt in to display-space nearest-neighbour tie choices for sampling == 2 on
 * oriented pages.  Intended with QW_TIFF_STREAM_FLAG_STORED_ORIENTATION: the
 * caller supplies the stored-space tile origin/extents corresponding to a
 * display-space rational request (as an orientation-aware caller does), TIFF
 * returns the stored-coordinate tile and the caller applies the orientation.
 * For stored axes reversed by the page orientation (x for orientations
 * 2,3,7,8; y for 3,4,6,7), a valid scaled coordinate v maps to
 *   floor(((2*v+1)*L - 1) / (2*D))
 * instead of floor((2*v+1)*L / (2*D)); direct axes, orientations 1 and 5 and
 * all non-sampling-2 requests are unchanged.  This flag alone does not allow
 * oriented pages: Orientation 2..8 still requires STORED_ORIENTATION. */
#define QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL (1u << 1)

typedef struct QwTiffStreamOptions {
    uint32_t struct_size;        /* must be sizeof(QwTiffStreamOptions) */
    uint32_t flags;              /* combinations of the QW_TIFF_STREAM_FLAG_* bits */
    QwTiffStreamReadAt read_at;  /* required */
    void *user;                  /* passed to read_at (and cancel_user default) */
    uint64_t total_size;         /* exact logical input size in bytes */
    uint32_t page_index;         /* zero-based IFD page index */
    uint32_t x, y;               /* stored-coordinate window origin */
    uint32_t width, height;      /* stored-coordinate window dimensions */
    uint32_t out_width;          /* 0 selects width */
    uint32_t out_height;         /* 0 selects height */
    uint32_t sampling;           /* 0/1 nearest, 2 rational */
    uint32_t reserved;           /* must be 0 */
    uint64_t max_output_bytes;   /* 0 = uncapped; checked before allocation */
    uint32_t scale_num;          /* sampling 2: rational source scale numerator */
    uint32_t scale_den;          /* sampling 2: rational source scale denominator */
    int64_t scale_origin_x;      /* sampling 2: scaled-space origin of output 0 */
    int64_t scale_origin_y;
    uint64_t max_working_bytes;  /* 0 = uncapped; checked before allocation */
    QwTiffStreamCancel cancel;   /* optional; NULL = not cancellable */
    void *cancel_user;           /* passed to cancel; NULL selects user */
} QwTiffStreamOptions;

/* Actual path taken (values align with QwImagePixelsRegionPath). */
typedef enum QwTiffStreamPath {
    QW_TIFF_STREAM_PATH_NONE = 0,
    QW_TIFF_STREAM_PATH_NATIVE_REGION = 2,   /* direct strip/tile block reads */
    QW_TIFF_STREAM_PATH_SEQUENTIAL_SCAN = 3, /* reserved; not produced */
    QW_TIFF_STREAM_PATH_FULL_DECODE = 1      /* reserved; not produced */
} QwTiffStreamPath;

/* Why a stream call did not take/produce the native block path. */
typedef enum QwTiffStreamFallback {
    QW_TIFF_STREAM_FALLBACK_NONE = 0,
    QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT = 1, /* compression/layout not in the block subset */
    QW_TIFF_STREAM_FALLBACK_ORIENTATION = 2,        /* Orientation tag 2..8; caller applies it */
    QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING = 3,     /* would exceed max_working_bytes */
    QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT = 4,      /* would exceed max_output_bytes */
    QW_TIFF_STREAM_FALLBACK_CANCELLED = 5,
    QW_TIFF_STREAM_FALLBACK_IO = 6,                 /* reader I/O failure / short read */
    QW_TIFF_STREAM_FALLBACK_FORMAT = 7              /* corrupt/truncated/out-of-range metadata */
} QwTiffStreamFallback;

#define QW_TIFF_STREAM_STATS_INPUT_EXACT (1u << 0) /* bytes_requested/read counted from read_at */
#define QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN (1u << 1) /* codec-internal allocations not counted */
#define QW_TIFF_STREAM_STATS_SESSION_INDEX (1u << 2) /* cached metadata/block index reused */

typedef struct QwTiffStreamStats {
    size_t struct_size;
    uint32_t flags;
    uint32_t path;              /* QwTiffStreamPath */
    uint32_t fallback;          /* QwTiffStreamFallback */
    uint32_t page_index;
    uint32_t source_width, source_height; /* stored page dimensions */
    uint32_t output_width, output_height; /* resolved output dimensions */
    uint32_t sampling;
    uint32_t orientation_applied;         /* always 0: stream leaves orientation to caller */
    uint16_t compression;
    uint16_t bits_per_sample;
    uint16_t samples_per_pixel;
    uint16_t extra_sample_type;
    uint8_t tiled;
    uint8_t big_tiff;
    uint8_t big_endian;
    uint8_t reserved8;
    uint64_t bytes_requested, bytes_read; /* exact bytes asked of / returned by read_at */
    uint64_t blocks_total;                /* strips or tiles in the page */
    uint64_t blocks_decoded;              /* blocks actually read + decoded by this call */
    uint64_t strips_decoded;
    uint64_t tiles_decoded;
    uint64_t source_rows_scanned;         /* rows in decoded blocks (sum) */
    uint64_t source_pixels_scanned;       /* pixels in decoded blocks (sum, padded tiles) */
    uint64_t decoded_bytes;               /* decompressed block bytes (sum) */
    uint64_t output_pixels, output_bytes;
    uint64_t working_bytes;               /* peak live TIFF-owned non-output bytes (metadata + block + compressed/scratch) */
    uint64_t temp_bytes;                  /* peak transient block/scratch bytes within the peak above */
    uint64_t block_peak_bytes;            /* largest decompressed block buffer */
    uint64_t index_bytes;                 /* resident cached index/metadata bytes (0 stateless) */
    uint64_t session_fixed_bytes;         /* fixed session overhead (0 stateless) */
    uint64_t reserved64[2];
} QwTiffStreamStats;

/* Non-allocating page probe (uses a bounded stack buffer; no heap, no block
 * reads). Reads the header, walks the IFD chain to page_index, and fills the
 * page geometry plus stream eligibility. Returns OK when the page directory
 * was parsed; out_probe->stream_supported/fallback then describe the native
 * block path (a supported=0 page is still a readable page).  With
 * QW_TIFF_STREAM_FLAG_STORED_ORIENTATION in options->flags, otherwise-
 * supported Orientation 2..8 pages are eligible for the stored-coordinate
 * block path. stream_supported does not consider budgets: check
 * working_bytes against max_working_bytes.
 * page_count is the chain length (cycles -> FORMAT). An out-of-range
 * page_index returns INVALID_ARGUMENT.
 *
 * working_bytes is a conservative per-call estimate (compressed block buffer
 * estimated as 2*block_bytes+4096, codec scratch as the largest of block
 * buffer / row bytes / JPEG tables+compressed join). It does not depend on
 * the output window size or sampling; the output buffer is sized
 * out_width*out_height*4 and bounded by max_output_bytes. The actual value is
 * always reported in QwTiffStreamStats.working_bytes, and max_working_bytes
 * is enforced against the actual per-block peak before each allocation. */
typedef struct QwTiffStreamProbe {
    size_t struct_size;
    uint32_t page_index;
    uint32_t page_count;
    uint32_t width, height;               /* stored dimensions */
    uint32_t output_width, output_height; /* upright dimensions (orientation applied) */
    uint16_t bits_per_sample;
    uint16_t samples_per_pixel;
    uint16_t compression;
    uint16_t photometric;
    uint16_t orientation;
    uint16_t extra_sample_type;
    uint16_t output_channels;             /* 1, 3 or 4 as reported by page info */
    uint16_t predictor;
    uint16_t tiled;
    uint16_t big_tiff;
    uint16_t big_endian;
    uint16_t sample_format;
    uint32_t tile_width, tile_length;
    uint32_t rows_per_strip;
    uint64_t blocks_total;
    uint64_t block_bytes;                 /* decompressed bytes of one strip/tile (tiles: full tile) */
    uint64_t working_bytes;               /* conservative per-call working estimate (metadata + block + scratch) */
    uint64_t index_limit_bytes;           /* session block-index cap */
    uint64_t session_fixed_bytes;         /* fixed session overhead */
    uint64_t next_ifd_offset;             /* offset of the following directory, 0 if last */
    uint32_t stream_supported;            /* 1 when qwtiff_decode_region_stream handles this page */
    uint32_t fallback;                    /* QwTiffStreamFallback when stream_supported == 0 */
    uint64_t reserved64[4];
} QwTiffStreamProbe;

/* Estimated working set that a stateless stream call needs for a probed page:
 * probe->working_bytes, or 0 when probe is NULL or its geometry overflows. */
QW_TIFF_API uint64_t qwtiff_stream_working_bytes(const QwTiffStreamProbe *probe);

/* Probes the page described by options (read_at, user, total_size, page_index,
 * cancel). out_probe is zeroed on entry; struct_size is set. Rejects invalid
 * options with INVALID_ARGUMENT, reader failures with IO and malformed or
 * cyclic directories with FORMAT. */
QW_TIFF_API QwStatus qwtiff_stream_probe(const QwTiffStreamOptions *options,
                                         QwTiffStreamProbe *out_probe);

/*
 * Decodes one window of one page by reading only the strips/tiles that the
 * window's sampling touches, decompressing each once, converting only the
 * requested output pixels and never allocating the whole page or the whole
 * compressed stream. out_rgba must point to out_width*out_height*4 bytes
 * (use the resolved dimensions from a previous probe/stats; out_size must
 * match exactly). On failure the output content is unspecified and must not
 * be published. On any failure *out_stats is still filled with counters and
 * the fallback reason (when out_stats is non-NULL).
 *
 * Error mapping: INVALID_ARGUMENT (bad options/window/out_size mismatch),
 * UNSUPPORTED + fallback ORIENTATION (Orientation 2..8 without the stored-
 * orientation flag) or
 * UNSUPPORTED_LAYOUT (layout outside the block subset), RESOURCE_LIMIT +
 * fallback BUDGET_OUTPUT/BUDGET_WORKING (pre-allocation budget refusal, no
 * pixel/block allocation), CANCELLED, IO (reader failure), FORMAT (malformed
 * or truncated directories/tables), DECODE (corrupt compressed block),
 * OUT_OF_MEMORY.
 *
 * ExtraSamples=1 de-premultiplication rules and the sample normalisation are
 * documented above. Orientation is never applied by this function.
 */
QW_TIFF_API QwStatus qwtiff_decode_region_stream(
    uint32_t page_index, const QwTiffStreamOptions *options,
    uint8_t *out_rgba, size_t out_size, QwTiffStreamStats *out_stats);

/*
 * Persistent streaming session (optional; the stateless call above is always
 * correct on its own). A session caches, per page, the parsed block layout,
 * palette/JPEG tables and lazily the (offset, byte_count) descriptor of each
 * block it has touched. A repeated call on a cached page skips directory,
 * table and descriptor reads entirely and re-reads only the needed block
 * payloads; a shifted window still re-reads the payload of every block it
 * samples (decoded pixels are not cached), but descriptors already touched
 * cost nothing. Blocks that were never touched are never read. The cache is
 * bounded:
 *   fixed bytes  = sizeof(session) + page slots + tiny read context
 *                   (qwtiff_stream_session_fixed_bytes())
 *   index bytes  <= QW_TIFF_STREAM_INDEX_LIMIT_BYTES (dense per-page block
 *                   descriptor arrays + per-page tables), refused otherwise:
 *                   that page is then decoded uncached (metadata counted in
 *                   working_bytes instead), never aborting the call
 * A session does NOT own the reader/context (both must stay valid until
 * close) and is NOT thread-safe: serialise calls for one session. Up to
 * QW_TIFF_STREAM_SESSION_PAGES pages are cached (least-recently-used page is
 * evicted when another is parsed).
 */
typedef struct QwTiffStreamSession QwTiffStreamSession;

#define QW_TIFF_STREAM_INDEX_LIMIT_BYTES (UINT64_C(8) * 1024u * 1024u)
#define QW_TIFF_STREAM_SESSION_PAGES 4u

QW_TIFF_API uint64_t qwtiff_stream_session_fixed_bytes(void);
QW_TIFF_API uint64_t qwtiff_stream_index_limit_bytes(void);

/* Creates a session bound to options->read_at/user/total_size (the other
 * option fields are ignored here). On failure *out_session is NULL. */
QW_TIFF_API QwStatus qwtiff_stream_session_create(
    const QwTiffStreamOptions *options, QwTiffStreamSession **out_session);

/* Releases a session and every cached descriptor/table (NULL accepted). */
QW_TIFF_API void qwtiff_stream_session_close(QwTiffStreamSession *session);

/* Same contract as qwtiff_decode_region_stream, using/updating the session's
 * cache. options->read_at/user/total_size must match the session. */
QW_TIFF_API QwStatus qwtiff_stream_session_decode(
    QwTiffStreamSession *session, const QwTiffStreamOptions *options,
    uint8_t *out_rgba, size_t out_size, QwTiffStreamStats *out_stats);

/* Resident cached index/metadata bytes currently held by the session. */
QW_TIFF_API uint64_t
qwtiff_stream_session_index_bytes(const QwTiffStreamSession *session);

/* ---------------------------------------------- positional page access ---- */

/*
 * Positional-reader variants of the legacy whole-buffer page API. They read
 * only the header/directory bytes needed through a QwTiffReader, never
 * materialising the file for info/count. Results are identical (field for
 * field) to qwtiff_page_count/qwtiff_page_info on the same bytes.
 *
 * QwTiffReader: caller fills struct_size (0 or sizeof), context, size and
 * read_at; bytes_requested/bytes_read are reset and accumulated by each call.
 * Short-read rules are the same as documented for QwTiffStreamOptions.
 */
typedef struct QwTiffReader {
    size_t struct_size;
    void *context;
    uint64_t size;
    QwStatus (*read_at)(void *context, uint64_t offset, uint8_t *dst,
                        size_t len, size_t *got);
    uint64_t bytes_requested; /* set by the library */
    uint64_t bytes_read;      /* set by the library */
} QwTiffReader;

QW_TIFF_API QwStatus qwtiff_page_count_from(QwTiffReader *reader,
                                            size_t *out_count);
QW_TIFF_API QwStatus qwtiff_page_info_from(QwTiffReader *reader,
                                           size_t page_index,
                                           QwTiffPageInfo *out_info);

/* Full-page decode through a positional reader. The legacy output rules apply
 * (GRAY8/RGB24/RGBA32 upright; ExtraSamples=1 now straight RGBA32 like =2).
 * This entry reads all blocks of the page (it is the whole-page fallback, not
 * the streaming path) and allocates the full decoded page; callers that need
 * bounded memory should use qwtiff_decode_region_stream() instead. */
QW_TIFF_API QwStatus qwtiff_decode_page_from(QwTiffReader *reader,
                                             size_t page_index,
                                             QwTiffImage *out_image);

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
