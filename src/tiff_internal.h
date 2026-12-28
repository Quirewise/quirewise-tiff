#ifndef QUIREWISE_TIFF_INTERNAL_H
#define QUIREWISE_TIFF_INTERNAL_H

/* Shared TIFF parser state and metadata contracts. Not installed API. */

#include "quirewise/tiff/tiff.h"

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) && !defined(_WIN32)
#define QW_TIFF_LOCAL __attribute__((visibility("hidden")))
#else
#define QW_TIFF_LOCAL
#endif

/* Directory cap shared with the historical Image reader. */
#define QW_TIFF_MAX_PAGES ((size_t)1000000u)

enum {
    TIFF_TAG_IMAGE_WIDTH = 256,
    TIFF_TAG_IMAGE_LENGTH = 257,
    TIFF_TAG_BITS_PER_SAMPLE = 258,
    TIFF_TAG_COMPRESSION = 259,
    TIFF_TAG_PHOTOMETRIC = 262,
    TIFF_TAG_FILL_ORDER = 266,
    TIFF_TAG_ORIENTATION = 274,
    TIFF_TAG_SAMPLES_PER_PIXEL = 277,
    TIFF_TAG_ROWS_PER_STRIP = 278,
    TIFF_TAG_STRIP_OFFSETS = 273,
    TIFF_TAG_STRIP_BYTE_COUNTS = 279,
    TIFF_TAG_PLANAR_CONFIGURATION = 284,
    TIFF_TAG_PREDICTOR = 317,
    TIFF_TAG_COLOR_MAP = 320,
    TIFF_TAG_TILE_WIDTH = 322,
    TIFF_TAG_TILE_LENGTH = 323,
    TIFF_TAG_TILE_OFFSETS = 324,
    TIFF_TAG_TILE_BYTE_COUNTS = 325,
    TIFF_TAG_T4_OPTIONS = 292,
    TIFF_TAG_T6_OPTIONS = 293,
    TIFF_TAG_EXTRA_SAMPLES = 338,
    TIFF_TAG_SAMPLE_FORMAT = 339,
    TIFF_TAG_JPEG_TABLES = 347
};

typedef struct QwTiffFile {
    const uint8_t *data;
    size_t size;
    uint64_t first_ifd;
    int big_tiff;
    int big_endian;
} QwTiffFile;

typedef struct QwTiffDirectory {
    uint64_t entry_count;
    size_t entries_offset;
    uint64_t next_ifd;
} QwTiffDirectory;

typedef struct QwTiffField {
    uint16_t tag;
    uint16_t type;
    uint64_t count;
    size_t value_offset;
    int inline_value;
} QwTiffField;

typedef struct QwTiffImageInfo {
    uint32_t width;
    uint32_t height;
    uint32_t rows_per_strip;
    uint16_t bits_per_sample;
    uint16_t samples_per_pixel;
    uint16_t compression;
    uint16_t photometric;
    uint16_t orientation;
    uint16_t fill_order;
    uint16_t planar_configuration;
    uint16_t predictor;
    uint16_t extra_sample_type;
    uint16_t sample_format;
    uint16_t base_samples;
    int t4_2d;
    int is_float;
    size_t source_row_bytes;
    size_t output_pixel_count;
    size_t output_size;
    int output_channels;
    int output_photometric;
    int tiled;
    uint32_t tile_width;
    uint32_t tile_length;
    QwTiffField strip_offsets_field;
    QwTiffField strip_byte_counts_field;
    QwTiffField tile_offsets_field;
    QwTiffField tile_byte_counts_field;
    QwTiffField color_map_field;
    QwTiffField jpeg_tables_field;
    const QwTiffField *strip_offsets;
    const QwTiffField *strip_byte_counts;
    const QwTiffField *tile_offsets;
    const QwTiffField *tile_byte_counts;
    const QwTiffField *color_map;
    const QwTiffField *jpeg_tables;
} QwTiffImageInfo;

/*
 * Tag source abstraction: lets one metadata validator serve both the legacy
 * whole-buffer reader (QwTiffFile + directory) and the positional streaming
 * reader (tag descriptors gathered by a chunked IFD scan). find() reports a
 * tag; item() reads one typed value (inline or out-of-line in file order).
 */
typedef struct QwTiffTagSource {
    void *context;
    int (*find)(void *context, uint16_t tag, QwTiffField *field);
    int (*item)(void *context, const QwTiffField *field, uint64_t index,
                uint64_t *value);
} QwTiffTagSource;

typedef struct QwTiffDirectoryMeta {
    uint64_t ifd_offset;
    uint64_t entry_count;
    uint64_t next_ifd;
    int big_tiff;
    int big_endian;
} QwTiffDirectoryMeta;

QW_TIFF_LOCAL int tiff_source_tag_scalar(const QwTiffTagSource *source,
                                         uint16_t tag, uint64_t fallback,
                                         uint64_t *value,
                                         QwTiffField *field_out);
QW_TIFF_LOCAL QwStatus tiff_parse_image_info_from(
    const QwTiffTagSource *source, int allow_large, QwTiffImageInfo *info);
QW_TIFF_LOCAL int tiff_read_raw_page_info_from(
    const QwTiffTagSource *source, const QwTiffDirectoryMeta *meta,
    QwTiffPageInfo *info);

QW_TIFF_LOCAL int tiff_dimensions_within_limits(uint32_t width, uint32_t height);
QW_TIFF_LOCAL int tiff_range_ok(const QwTiffFile *file, uint64_t offset,
                                uint64_t length);
QW_TIFF_LOCAL uint64_t tiff_read_uint(const QwTiffFile *file, size_t offset,
                                      unsigned length);
QW_TIFF_LOCAL int tiff_field_item(const QwTiffFile *file,
                                  const QwTiffField *field, uint64_t index,
                                  uint64_t *value);
QW_TIFF_LOCAL int tiff_parse_header(QwTiffFile *file, const uint8_t *data,
                                    size_t size);
QW_TIFF_LOCAL int tiff_parse_directory(const QwTiffFile *file, uint64_t offset,
                                       QwTiffDirectory *directory);
QW_TIFF_LOCAL int tiff_get_page_directory(const QwTiffFile *file,
                                          size_t page_index,
                                          QwTiffDirectory *out_directory,
                                          QwStatus *out_status);
QW_TIFF_LOCAL int tiff_find_field(const QwTiffFile *file,
                                  const QwTiffDirectory *directory,
                                  uint16_t wanted_tag, QwTiffField *field);
QW_TIFF_LOCAL int tiff_tag_scalar(const QwTiffFile *file,
                                  const QwTiffDirectory *directory,
                                  uint16_t tag, uint64_t fallback,
                                  uint64_t *value, QwTiffField *field_out);
QW_TIFF_LOCAL QwStatus tiff_parse_image_info(const QwTiffFile *file,
                                             const QwTiffDirectory *directory,
                                             QwTiffImageInfo *info);

/* Shared block decompression: source is one compressed strip/tile, already
 * range-checked by the caller; destination holds rows*row_bytes decompressed
 * samples with fill order and predictor 1/2/3 applied. jpeg_tables may be NULL
 * with size 0. scratch (optional) receives the peak transient allocation made
 * inside the call and the "codec internals unknown" flag (JPEG). */
typedef struct QwTiffScratchStats {
    uint64_t peak_bytes;
    int codec_internal_unknown;
} QwTiffScratchStats;

QW_TIFF_LOCAL QwStatus tiff_decode_block_buffer(
    const uint8_t *source, size_t source_size, const uint8_t *jpeg_tables,
    size_t jpeg_tables_size, const QwTiffImageInfo *info, int big_endian,
    uint32_t width, uint32_t rows, size_t row_bytes, uint8_t *destination,
    size_t destination_size, QwTiffScratchStats *scratch);

/* Shared per-pixel normalisation to straight RGBA8 (same rules as the full
 * decoder): palette lookup (palette is entries*3 RGB bytes), photometric
 * conversion, alpha extraction and ExtraSamples=1 de-premultiplication.
 * Returns 0 when a palette index is out of range. */
typedef struct QwTiffPixelEnv {
    const QwTiffImageInfo *info;
    int big_endian;
    const uint8_t *palette;
    size_t palette_entries;
} QwTiffPixelEnv;

QW_TIFF_LOCAL int tiff_pixel_rgba(const QwTiffPixelEnv *env,
                                  const uint8_t *row, uint32_t x,
                                  uint8_t rgba[4]);

#endif /* QUIREWISE_TIFF_INTERNAL_H */
