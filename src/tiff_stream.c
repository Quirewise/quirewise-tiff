/* M7 positional streaming reader for TIFF / BigTIFF.
 *
 * Reads only the header, the directory entries it needs, the offset/count
 * fields of the target strips/tiles and those blocks' compressed payloads
 * through a caller-supplied read_at(). Nothing here materialises the whole
 * file, the whole page or the whole compressed stream. The decompression and
 * pixel-normalisation rules are shared with the whole-buffer decoder in
 * tiff_decode.c (tiff_decode_block_buffer / tiff_pixel_rgba), so both paths
 * produce identical samples; the one deliberate difference is ExtraSamples=1
 * (associated alpha), which both paths now return as straight RGBA8 after
 * de-premultiplication (see tiff.h for the formula).
 *
 * Orientation is never applied here: a page whose Orientation tag is 2..8 is
 * refused (UNSUPPORTED, fallback ORIENTATION) so the caller can fall back to
 * an upright whole-page decode. Coordinates are stored (unrotated).
 */

#include "tiff_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ structure --- */

#define TS_TAG_COUNT 23u
#define TS_FIELD_SMALL 32u
#define TS_DIR_CHUNK 64u
#define TS_DIRECTORY_ENTRY_BYTES 12u
#define TS_BIGTIF_ENTRY_BYTES 20u

typedef struct TsHeader {
    int big_tiff;
    int big_endian;
    uint64_t first_ifd;
} TsHeader;

typedef struct TsCtx {
    QwTiffStreamReadAt read_at;
    void *user;
    uint64_t total_size;
    uint64_t bytes_requested;
    uint64_t bytes_read;
    QwTiffStreamCancel cancel;
    void *cancel_user;
} TsCtx;

typedef struct TsField {
    uint16_t tag;
    uint16_t type;
    uint64_t count;
    uint64_t value_offset; /* file offset of the value bytes */
    uint8_t present;
    uint8_t inline_storage;
    uint8_t cached;
    uint8_t reserved;
    uint8_t small[TS_FIELD_SMALL]; /* cached item bytes in file byte order */
} TsField;

typedef struct TsDir {
    uint64_t offset;
    uint64_t entry_count;
    uint64_t next_ifd;
    TsField fields[TS_TAG_COUNT];
} TsDir;

static const uint16_t kTsTags[TS_TAG_COUNT] = {
    TIFF_TAG_IMAGE_WIDTH,        TIFF_TAG_IMAGE_LENGTH,
    TIFF_TAG_BITS_PER_SAMPLE,    TIFF_TAG_COMPRESSION,
    TIFF_TAG_PHOTOMETRIC,        TIFF_TAG_FILL_ORDER,
    TIFF_TAG_ORIENTATION,        TIFF_TAG_SAMPLES_PER_PIXEL,
    TIFF_TAG_ROWS_PER_STRIP,     TIFF_TAG_STRIP_OFFSETS,
    TIFF_TAG_STRIP_BYTE_COUNTS,  TIFF_TAG_PLANAR_CONFIGURATION,
    TIFF_TAG_PREDICTOR,          TIFF_TAG_COLOR_MAP,
    TIFF_TAG_TILE_WIDTH,         TIFF_TAG_TILE_LENGTH,
    TIFF_TAG_TILE_OFFSETS,       TIFF_TAG_TILE_BYTE_COUNTS,
    TIFF_TAG_T4_OPTIONS,         TIFF_TAG_T6_OPTIONS,
    TIFF_TAG_EXTRA_SAMPLES,      TIFF_TAG_SAMPLE_FORMAT,
    TIFF_TAG_JPEG_TABLES};

typedef struct TsGeom {
    int tiled;
    uint32_t across;       /* tiles across, or 1 for strips */
    uint32_t down;         /* tiles down, or strip count */
    uint32_t block_width;  /* tile width, or image width for strips */
    uint32_t block_height; /* tile length, or rows per strip for strips */
    uint32_t strip_rows;   /* effective rows per strip (strips only) */
    uint64_t blocks_total;
    uint64_t source_row_bytes;
    uint64_t tile_row_bytes;
    uint64_t block_max_bytes; /* largest decoded block buffer */
    uint64_t block_step_bytes;/* tile row bytes * tile length / strip max bytes */
} TsGeom;

typedef struct TsPage {
    QwTiffImageInfo info;
    TsGeom geom;
    TsField offsets_field;
    TsField counts_field;
    uint8_t big_tiff;
    uint8_t big_endian;
    uint8_t tables_invalid;
    uint8_t reserved;
    uint8_t *palette; /* entries*3 bytes, or NULL */
    size_t palette_entries;
    uint8_t *tables; /* JPEGTables bytes, or NULL */
    size_t tables_size;
    uint64_t meta_bytes; /* palette + tables heap bytes */
} TsPage;

typedef struct TsBlockDesc {
    uint64_t offset;
    uint64_t byte_count;
} TsBlockDesc;

typedef struct TsBlockCache {
    TsBlockDesc *desc;
    uint8_t *valid;
    uint64_t blocks_total;
} TsBlockCache;

typedef struct TsAxis {
    int rational;
    uint32_t start;  /* nearest: window origin */
    uint32_t length; /* nearest: window length */
    uint32_t out_n;  /* output size */
    uint32_t src_len;/* rational: page dimension W/H (clamp + canonical ratio) */
    uint32_t scale_num;
    uint32_t scale_den;
    int64_t origin;
    uint32_t scaled_n;
    uint32_t lo, hi; /* valid output indices */
} TsAxis;

typedef struct TsRun {
    const TsPage *page;
    uint32_t out_w, out_h;
    uint64_t blocks_total;
    uint64_t blocks_decoded;
    uint64_t strips_decoded;
    uint64_t tiles_decoded;
    uint64_t source_rows;
    uint64_t source_pixels;
    uint64_t decoded_bytes;
    uint64_t working_peak;
    uint64_t temp_peak;
    uint64_t block_peak;
    uint64_t output_pixels;
    uint64_t output_bytes;
    uint64_t index_bytes;
    uint64_t session_fixed_bytes;
    uint32_t path;
    uint32_t fallback;
    uint32_t flags;
    uint64_t bytes_requested;
    uint64_t bytes_read;
} TsRun;

/* ---------------------------------------------------------- low-level IO --- */

static uint64_t ts_decode_uint(const uint8_t *bytes, unsigned length,
                               int big_endian)
{
    uint64_t value = 0u;
    unsigned i;
    if (big_endian) {
        for (i = 0u; i < length; ++i) {
            value = (value << 8) | bytes[i];
        }
    } else {
        for (i = 0u; i < length; ++i) {
            value |= (uint64_t)bytes[i] << (8u * i);
        }
    }
    return value;
}

static void ts_ctx_init(TsCtx *ctx, QwTiffStreamReadAt read_at, void *user,
                        uint64_t total_size, QwTiffStreamCancel cancel,
                        void *cancel_user)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->read_at = read_at;
    ctx->user = user;
    ctx->total_size = total_size;
    ctx->cancel = cancel;
    ctx->cancel_user = cancel_user;
}

static int ts_poll(TsCtx *ctx)
{
    return ctx->cancel != NULL && ctx->cancel(ctx->cancel_user) != 0;
}

static int ts_range_ok(const TsCtx *ctx, uint64_t offset, uint64_t length)
{
    return offset <= ctx->total_size && length <= ctx->total_size - offset;
}

/* Reads [offset, offset+size). Range errors are FORMAT; short results follow
 * the documented reader rules (IO inside the declared range, FORMAT at the
 * declared EOF). */
static QwStatus ts_read(TsCtx *ctx, uint64_t offset, uint8_t *dst,
                        size_t size)
{
    size_t got = 0u;
    QwStatus status;
    if (size == 0u) return QW_STATUS_OK;
    if (!ts_range_ok(ctx, offset, (uint64_t)size)) return QW_STATUS_ERR_FORMAT;
    ctx->bytes_requested += (uint64_t)size;
    status = ctx->read_at(ctx->user, offset, dst, size, &got);
    if (status != QW_STATUS_OK) {
        if (got > size) got = size;
        ctx->bytes_read += (uint64_t)got;
        return status;
    }
    if (got > size) {
        ctx->bytes_read += (uint64_t)got;
        return QW_STATUS_ERR_IO;
    }
    ctx->bytes_read += (uint64_t)got;
    if (got == size) return QW_STATUS_OK;
    /* A short read that lands exactly on the declared EOF means the declared
     * size was wrong (truncation); anything else is an I/O failure. */
    if (offset + (uint64_t)got == ctx->total_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    return QW_STATUS_ERR_IO;
}

static QwStatus ts_read_uint(TsCtx *ctx, uint64_t offset, unsigned length,
                             int big_endian, uint64_t *value)
{
    uint8_t buffer[8];
    QwStatus status;
    if (length == 0u || length > 8u) return QW_STATUS_ERR_FORMAT;
    status = ts_read(ctx, offset, buffer, length);
    if (status != QW_STATUS_OK) return status;
    *value = ts_decode_uint(buffer, length, big_endian);
    return QW_STATUS_OK;
}

/* ----------------------------------------------------- header & chain ----- */

static QwStatus ts_parse_header(TsCtx *ctx, TsHeader *header)
{
    uint8_t bytes[16];
    size_t need;
    uint16_t magic;
    memset(header, 0, sizeof(*header));
    if (ctx->total_size < 8u) return QW_STATUS_ERR_FORMAT;
    need = ctx->total_size >= 16u ? 16u : (size_t)ctx->total_size;
    {
        QwStatus status = ts_read(ctx, 0u, bytes, need);
        if (status != QW_STATUS_OK) return status;
    }
    if (bytes[0] == 'I' && bytes[1] == 'I') {
        header->big_endian = 0;
    } else if (bytes[0] == 'M' && bytes[1] == 'M') {
        header->big_endian = 1;
    } else {
        return QW_STATUS_ERR_FORMAT;
    }
    magic = (uint16_t)ts_decode_uint(bytes + 2, 2u, header->big_endian);
    if (magic == 42u) {
        header->first_ifd = ts_decode_uint(bytes + 4, 4u, header->big_endian);
    } else if (magic == 43u) {
        if (ctx->total_size < 16u ||
            ts_decode_uint(bytes + 4, 2u, header->big_endian) != 8u ||
            ts_decode_uint(bytes + 6, 2u, header->big_endian) != 0u) {
            return QW_STATUS_ERR_FORMAT;
        }
        header->big_tiff = 1;
        header->first_ifd = ts_decode_uint(bytes + 8, 8u, header->big_endian);
    } else {
        return QW_STATUS_ERR_FORMAT;
    }
    if (!header->first_ifd ||
        !ts_range_ok(ctx, header->first_ifd, header->big_tiff ? 8u : 2u)) {
        return QW_STATUS_ERR_FORMAT;
    }
    return QW_STATUS_OK;
}

/* Advances one IFD link, validating the directory block geometry. */
static QwStatus ts_next_ifd(TsCtx *ctx, const TsHeader *header, uint64_t offset,
                            uint64_t *next)
{
    unsigned count_size = header->big_tiff ? 8u : 2u;
    unsigned entry_size = header->big_tiff ? 20u : 12u;
    unsigned next_size = header->big_tiff ? 8u : 4u;
    uint64_t count = 0u;
    uint64_t entries_size;
    uint64_t next_offset;
    uint64_t next_absolute;
    QwStatus status;
    if (!offset) return QW_STATUS_ERR_FORMAT;
    status = ts_read_uint(ctx, offset, count_size, header->big_endian, &count);
    if (status != QW_STATUS_OK) return status;
    if (count > (UINT64_MAX - count_size - next_size) / entry_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    entries_size = count * entry_size;
    if (ctx->total_size - offset <
        (uint64_t)count_size + entries_size + next_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    next_absolute = offset + count_size + entries_size;
    status = ts_read_uint(ctx, next_absolute, next_size, header->big_endian,
                          &next_offset);
    if (status != QW_STATUS_OK) return status;
    if (next_offset && !ts_range_ok(ctx, next_offset, count_size)) {
        return QW_STATUS_ERR_FORMAT;
    }
    *next = next_offset;
    return QW_STATUS_OK;
}

/* Floyd cycle detection over IFD links; returns the chain length. */
static QwStatus ts_walk_count(TsCtx *ctx, const TsHeader *header,
                              uint32_t *out_count)
{
    uint64_t slow = header->first_ifd;
    uint64_t fast = header->first_ifd;
    uint64_t count = 0u;
    uint64_t next;
    QwStatus status;
    if (ts_poll(ctx)) return QW_STATUS_ERR_CANCELLED;
    for (;;) {
        status = ts_next_ifd(ctx, header, slow, &next);
        if (status != QW_STATUS_OK) return status;
        slow = next;
        count++;
        if (count > QW_TIFF_MAX_PAGES) return QW_STATUS_ERR_FORMAT;
        if (slow) {
            if (fast) {
                status = ts_next_ifd(ctx, header, fast, &next);
                if (status != QW_STATUS_OK) return status;
                fast = next;
            }
            if (fast) {
                status = ts_next_ifd(ctx, header, fast, &next);
                if (status != QW_STATUS_OK) return status;
                fast = next;
            }
            if (fast && fast == slow) return QW_STATUS_ERR_FORMAT;
            if (ts_poll(ctx)) return QW_STATUS_ERR_CANCELLED;
        } else {
            break;
        }
    }
    if (!count || count > UINT32_MAX) return QW_STATUS_ERR_FORMAT;
    *out_count = (uint32_t)count;
    return QW_STATUS_OK;
}

/* Walks to page_index by following links, then fully scans that directory. */
static QwStatus ts_scan_page(TsCtx *ctx, const TsHeader *header,
                             uint32_t page_index, TsDir *dir);

/* -------------------------------------------------------- tag scanning ---- */

static unsigned ts_type_size(uint16_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1u;
    case 3: case 8: return 2u;
    case 4: case 9: case 11: case 13: return 4u;
    case 5: case 10: case 12: case 16: case 17: case 18: return 8u;
    default: return 0u;
    }
}

static int ts_item_type_supported(uint16_t type)
{
    switch (type) {
    case 1: case 6: case 7:
    case 3: case 8:
    case 4: case 9: case 13:
    case 16: case 17: case 18:
        return 1;
    default:
        return 0;
    }
}

static int ts_tag_slot(uint16_t tag)
{
    unsigned i;
    for (i = 0u; i < TS_TAG_COUNT; ++i) {
        if (kTsTags[i] == tag) return (int)i;
    }
    return -1;
}

static TsField *ts_field(TsDir *dir, uint16_t tag)
{
    int slot = ts_tag_slot(tag);
    if (slot < 0) return NULL;
    if (!dir->fields[slot].present) return NULL;
    return &dir->fields[slot];
}

static QwStatus ts_scan_directory(TsCtx *ctx, const TsHeader *header,
                                  uint64_t offset, TsDir *dir)
{
    unsigned count_size = header->big_tiff ? 8u : 2u;
    unsigned entry_size = header->big_tiff ? 20u : 12u;
    unsigned next_size = header->big_tiff ? 8u : 4u;
    unsigned inline_size = header->big_tiff ? 8u : 4u;
    unsigned entry_count_size = header->big_tiff ? 8u : 4u;
    uint64_t count = 0u;
    uint64_t entries_size;
    uint64_t next_offset = 0u;
    uint64_t processed = 0u;
    QwStatus status;

    memset(dir, 0, sizeof(*dir));
    dir->offset = offset;
    status = ts_read_uint(ctx, offset, count_size, header->big_endian, &count);
    if (status != QW_STATUS_OK) return status;
    if (count > (UINT64_MAX - count_size - next_size) / entry_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    entries_size = count * entry_size;
    if (ctx->total_size - offset <
        (uint64_t)count_size + entries_size + next_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    dir->entry_count = count;
    while (processed < count) {
        uint8_t chunk[TS_DIR_CHUNK * TS_BIGTIF_ENTRY_BYTES];
        uint64_t items = count - processed;
        unsigned n;
        unsigned k;
        if (items > TS_DIR_CHUNK) items = TS_DIR_CHUNK;
        n = (unsigned)items;
        if (ts_poll(ctx)) return QW_STATUS_ERR_CANCELLED;
        status = ts_read(ctx, offset + count_size + processed * entry_size,
                         chunk, (size_t)n * entry_size);
        if (status != QW_STATUS_OK) return status;
        for (k = 0u; k < n; ++k) {
            const uint8_t *entry = chunk + (size_t)k * entry_size;
            uint16_t tag = (uint16_t)ts_decode_uint(entry, 2u,
                                                    header->big_endian);
            uint16_t type = (uint16_t)ts_decode_uint(entry + 2u, 2u,
                                                     header->big_endian);
            uint64_t item_count = ts_decode_uint(entry + 4u,
                                                 entry_count_size,
                                                 header->big_endian);
            unsigned value_slot = 4u + entry_count_size;
            uint64_t item_size = ts_type_size(type);
            uint64_t total_bytes;
            int slot = ts_tag_slot(tag);
            TsField *field;
            if (slot < 0) continue;
            field = &dir->fields[slot];
            if (field->present) continue;
            if (!item_size || item_count > UINT64_MAX / item_size) continue;
            total_bytes = item_count * item_size;
            field->tag = tag;
            field->type = type;
            field->count = item_count;
            if (total_bytes <= inline_size) {
                uint64_t value_offset = offset + count_size +
                                        processed * entry_size +
                                        (uint64_t)k * entry_size +
                                        value_slot;
                if (total_bytes > TS_FIELD_SMALL) continue;
                memcpy(field->small, entry + value_slot,
                       (size_t)total_bytes);
                field->value_offset = value_offset;
                field->inline_storage = 1;
                field->cached = 1;
                field->present = 1;
            } else {
                uint64_t value_offset = ts_decode_uint(entry + value_slot,
                                                       inline_size,
                                                       header->big_endian);
                if (!ts_range_ok(ctx, value_offset, total_bytes)) continue;
                field->value_offset = value_offset;
                field->inline_storage = 0;
                if (total_bytes <= TS_FIELD_SMALL) {
                    status = ts_read(ctx, value_offset, field->small,
                                     (size_t)total_bytes);
                    if (status != QW_STATUS_OK) return status;
                    field->cached = 1;
                }
                field->present = 1;
            }
        }
        processed += (uint64_t)n;
    }
    status = ts_read_uint(ctx,
                          offset + count_size + entries_size, next_size,
                          header->big_endian, &next_offset);
    if (status != QW_STATUS_OK) return status;
    if (next_offset && !ts_range_ok(ctx, next_offset, count_size)) {
        return QW_STATUS_ERR_FORMAT;
    }
    dir->next_ifd = next_offset;
    return QW_STATUS_OK;
}

static QwStatus ts_scan_page(TsCtx *ctx, const TsHeader *header,
                             uint32_t page_index, TsDir *dir)
{
    uint64_t offset = header->first_ifd;
    uint32_t step = 0u;
    uint64_t next;
    QwStatus status;
    while (step < page_index) {
        status = ts_next_ifd(ctx, header, offset, &next);
        if (status != QW_STATUS_OK) return status;
        if (!next) return QW_STATUS_ERR_INVALID_ARGUMENT;
        offset = next;
        step++;
        if (ts_poll(ctx)) return QW_STATUS_ERR_CANCELLED;
    }
    return ts_scan_directory(ctx, header, offset, dir);
}

/* Reads one typed item of a captured field, in file byte order -> host. */
static int ts_field_item(TsCtx *ctx, const TsField *field, uint64_t index,
                         int big_endian, uint64_t *value)
{
    uint64_t item_size = ts_type_size(field->type);
    uint64_t base;
    uint8_t buffer[8];
    if (!item_size || index >= field->count || !field->present ||
        !ts_item_type_supported(field->type)) {
        return 0;
    }
    base = index * item_size;
    if (field->cached) {
        if (base + item_size > TS_FIELD_SMALL) return 0;
        *value = ts_decode_uint(field->small + base, (unsigned)item_size,
                                big_endian);
        return 1;
    }
    if (ts_read(ctx, field->value_offset + base, buffer,
                (size_t)item_size) != QW_STATUS_OK) {
        return 0;
    }
    *value = ts_decode_uint(buffer, (unsigned)item_size, big_endian);
    return 1;
}

/* Reads a contiguous run of raw value bytes (colormap, JPEGTables). */
static QwStatus ts_field_bytes(TsCtx *ctx, const TsField *field,
                               uint8_t *dst)
{
    uint64_t item_size = ts_type_size(field->type);
    uint64_t total;
    if (!item_size || field->count > UINT64_MAX / item_size) {
        return QW_STATUS_ERR_FORMAT;
    }
    total = field->count * item_size;
    if (field->cached) {
        if (total > TS_FIELD_SMALL) return QW_STATUS_ERR_FORMAT;
        memcpy(dst, field->small, (size_t)total);
        return QW_STATUS_OK;
    }
    return ts_read(ctx, field->value_offset, dst, (size_t)total);
}

/* Tag source adapter for the shared metadata validator. */
typedef struct TsTagCtx {
    TsCtx *ctx;
    TsDir *dir;
    int big_endian;
} TsTagCtx;

static int ts_source_find(void *context, uint16_t tag, QwTiffField *field)
{
    TsTagCtx *tag_ctx = (TsTagCtx *)context;
    TsField *found = ts_field(tag_ctx->dir, tag);
    if (!found || found->value_offset > SIZE_MAX) return 0;
    field->tag = found->tag;
    field->type = found->type;
    field->count = found->count;
    field->value_offset = (size_t)found->value_offset;
    field->inline_value = found->inline_storage ? 1 : 0;
    return 1;
}

static int ts_source_item(void *context, const QwTiffField *query,
                          uint64_t index, uint64_t *value)
{
    TsTagCtx *tag_ctx = (TsTagCtx *)context;
    TsField *found = ts_field(tag_ctx->dir, query->tag);
    if (!found || found->count != query->count || found->type != query->type) {
        return 0;
    }
    return ts_field_item(tag_ctx->ctx, found, index, tag_ctx->big_endian,
                         value);
}

/* ------------------------------------------------- page geometry & build -- */

static QwStatus ts_geometry(const QwTiffImageInfo *info, TsGeom *geom)
{
    uint64_t width = info->width;
    uint64_t height = info->height;
    memset(geom, 0, sizeof(*geom));
    geom->tiled = info->tiled;
    geom->source_row_bytes = info->source_row_bytes;
    if (info->tiled) {
        uint64_t tile_width = info->tile_width;
        uint64_t tile_length = info->tile_length;
        uint64_t row_bits;
        if (!tile_width || !tile_length) return QW_STATUS_ERR_UNSUPPORTED;
        geom->across = (uint32_t)((width + tile_width - 1u) / tile_width);
        geom->down = (uint32_t)((height + tile_length - 1u) / tile_length);
        geom->block_width = (uint32_t)tile_width;
        geom->block_height = (uint32_t)tile_length;
        row_bits = tile_width * info->samples_per_pixel *
                   (uint64_t)info->bits_per_sample;
        if (row_bits > UINT64_MAX - 7u) return QW_STATUS_ERR_RESOURCE_LIMIT;
        geom->tile_row_bytes = (row_bits + 7u) / 8u;
        if (geom->tile_row_bytes && tile_length > UINT64_MAX / geom->tile_row_bytes) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        geom->block_max_bytes = geom->tile_row_bytes * tile_length;
        geom->block_step_bytes = geom->block_max_bytes;
    } else {
        uint64_t rows = info->rows_per_strip;
        uint64_t strip_count;
        uint64_t max_rows;
        if (!rows) return QW_STATUS_ERR_FORMAT;
        if (rows > height) rows = height;
        geom->across = 1u;
        geom->strip_rows = (uint32_t)rows;
        geom->block_width = info->width;
        geom->block_height = (uint32_t)rows;
        strip_count = (height + rows - 1u) / rows;
        if (strip_count > UINT32_MAX) return QW_STATUS_ERR_RESOURCE_LIMIT;
        geom->down = (uint32_t)strip_count;
        max_rows = rows;
        if (geom->source_row_bytes &&
            max_rows > UINT64_MAX / geom->source_row_bytes) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        geom->block_max_bytes = geom->source_row_bytes * max_rows;
        geom->block_step_bytes = geom->block_max_bytes;
    }
    geom->blocks_total = (uint64_t)geom->across * (uint64_t)geom->down;
    if (!geom->blocks_total || geom->blocks_total > UINT64_MAX / 2u) {
        return QW_STATUS_ERR_FORMAT;
    }
    if (geom->block_max_bytes > SIZE_MAX) return QW_STATUS_ERR_RESOURCE_LIMIT;
    return QW_STATUS_OK;
}

static int ts_is_cmyk_jpeg(const QwTiffImageInfo *info)
{
    return (info->compression == QW_TIFF_COMPRESSION_JPEG ||
            info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) &&
           info->photometric == QW_TIFF_PHOTOMETRIC_SEPARATED &&
           info->samples_per_pixel == 4u && info->bits_per_sample == 8u &&
           !info->tiled;
}

static QwStatus ts_page_build(TsCtx *ctx, const TsHeader *header, TsDir *dir,
                              uint64_t max_working_for_meta, TsPage *page)
{
    TsTagCtx tag_ctx;
    QwTiffTagSource source;
    TsField *offsets;
    TsField *counts;
    QwStatus status;

    memset(page, 0, sizeof(*page));
    page->big_tiff = (uint8_t)header->big_tiff;
    page->big_endian = (uint8_t)header->big_endian;
    tag_ctx.ctx = ctx;
    tag_ctx.dir = dir;
    tag_ctx.big_endian = header->big_endian;
    source.context = &tag_ctx;
    source.find = ts_source_find;
    source.item = ts_source_item;
    status = tiff_parse_image_info_from(&source, 1, &page->info);
    if (status != QW_STATUS_OK) return status;

    offsets = ts_field(dir, page->info.tiled ? TIFF_TAG_TILE_OFFSETS
                                             : TIFF_TAG_STRIP_OFFSETS);
    counts = ts_field(dir, page->info.tiled ? TIFF_TAG_TILE_BYTE_COUNTS
                                            : TIFF_TAG_STRIP_BYTE_COUNTS);
    if (!offsets || !counts) return QW_STATUS_ERR_FORMAT;
    page->offsets_field = *offsets;
    page->counts_field = *counts;
    status = ts_geometry(&page->info, &page->geom);
    if (status != QW_STATUS_OK) return status;

    /* Bind the strip/tile tables to the block grid: a short table is corrupt,
     * an oversized one is tolerated like the full decoder does. */
    if (page->offsets_field.count < page->geom.blocks_total ||
        page->counts_field.count < page->geom.blocks_total) {
        return QW_STATUS_ERR_FORMAT;
    }

    if (page->info.photometric == QW_TIFF_PHOTOMETRIC_PALETTE) {
        uint64_t entries = UINT64_C(1) << page->info.bits_per_sample;
        uint64_t raw_bytes;
        uint8_t *raw;
        TsField *color_map = ts_field(dir, TIFF_TAG_COLOR_MAP);
        uint64_t i;
        if (!color_map || entries > 256u) return QW_STATUS_ERR_FORMAT;
        raw_bytes = entries * 3u * 2u;
        if (max_working_for_meta && raw_bytes > max_working_for_meta) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        raw = (uint8_t *)malloc((size_t)raw_bytes);
        if (!raw) return QW_STATUS_ERR_OUT_OF_MEMORY;
        status = ts_field_bytes(ctx, color_map, raw);
        if (status != QW_STATUS_OK) {
            free(raw);
            return status;
        }
        page->palette = (uint8_t *)malloc((size_t)entries * 3u);
        if (!page->palette) {
            free(raw);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        for (i = 0u; i < entries; ++i) {
            uint64_t red = ts_decode_uint(raw + (size_t)i * 2u, 2u,
                                          header->big_endian);
            uint64_t green = ts_decode_uint(raw + ((size_t)entries + i) * 2u,
                                            2u, header->big_endian);
            uint64_t blue = ts_decode_uint(raw + ((size_t)entries * 2u + i) * 2u,
                                           2u, header->big_endian);
            page->palette[i * 3u] = (uint8_t)((red + 128u) / 257u);
            page->palette[i * 3u + 1u] = (uint8_t)((green + 128u) / 257u);
            page->palette[i * 3u + 2u] = (uint8_t)((blue + 128u) / 257u);
        }
        free(raw);
        page->palette_entries = (size_t)entries;
    }
    if (page->info.jpeg_tables && page->info.jpeg_tables->count) {
        TsField *tables = ts_field(dir, TIFF_TAG_JPEG_TABLES);
        uint64_t bytes;
        if (!tables) return QW_STATUS_ERR_FORMAT;
        if (tables->type != 7u &&
            !(tables->type == 1u || tables->type == 2u || tables->type == 6u)) {
            page->tables_invalid = 1u;
        } else {
            bytes = tables->count * (uint64_t)ts_type_size(tables->type);
            if (bytes > SIZE_MAX) return QW_STATUS_ERR_FORMAT;
            if (max_working_for_meta &&
                bytes + page->meta_bytes > max_working_for_meta) {
                free(page->palette);
                page->palette = NULL;
                page->palette_entries = 0u;
                return QW_STATUS_ERR_RESOURCE_LIMIT;
            }
            page->tables = (uint8_t *)malloc(bytes ? (size_t)bytes : 1u);
            if (!page->tables) {
                free(page->palette);
                page->palette = NULL;
                page->palette_entries = 0u;
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
            status = ts_field_bytes(ctx, tables, page->tables);
            if (status != QW_STATUS_OK) {
                free(page->tables);
                page->tables = NULL;
                free(page->palette);
                page->palette = NULL;
                page->palette_entries = 0u;
                return status;
            }
            page->tables_size = (size_t)bytes;
        }
    }
    page->meta_bytes = (uint64_t)page->palette_entries * 3u +
                       (uint64_t)page->tables_size;
    return QW_STATUS_OK;
}

static void ts_page_release(TsPage *page)
{
    if (!page) return;
    free(page->palette);
    free(page->tables);
    memset(page, 0, sizeof(*page));
}

/* Block geometry for one strip/tile. */
static void ts_block_shape(const TsPage *page, uint64_t block,
                           uint64_t *x0, uint64_t *x1, uint64_t *y0,
                           uint64_t *y1, uint32_t *rows, size_t *row_bytes,
                           size_t *decoded_bytes, uint32_t *width_used)
{
    const TsGeom *g = &page->geom;
    if (g->tiled) {
        uint64_t ty = block / g->across;
        uint64_t tx = block % g->across;
        *x0 = tx * g->block_width;
        *x1 = *x0 + g->block_width;
        if (*x1 > page->info.width) *x1 = page->info.width;
        *y0 = ty * g->block_height;
        *y1 = *y0 + g->block_height;
        if (*y1 > page->info.height) *y1 = page->info.height;
        *rows = g->block_height;
        *row_bytes = (size_t)g->tile_row_bytes;
        *decoded_bytes = (size_t)(g->tile_row_bytes * g->block_height);
        *width_used = g->block_width;
    } else {
        *x0 = 0u;
        *x1 = page->info.width;
        *y0 = block * g->strip_rows;
        *y1 = *y0 + g->strip_rows;
        if (*y1 > page->info.height) *y1 = page->info.height;
        *rows = (uint32_t)(*y1 - *y0);
        *row_bytes = (size_t)g->source_row_bytes;
        *decoded_bytes = g->source_row_bytes * (uint64_t)(*rows);
        *width_used = page->info.width;
    }
}

static QwStatus ts_block_descriptor(TsCtx *ctx, const TsPage *page,
                                    TsBlockCache *cache, uint64_t block,
                                    uint64_t *offset, uint64_t *byte_count)
{
    uint64_t off = 0u;
    uint64_t len = 0u;
    const TsField *offsets = &page->offsets_field;
    const TsField *counts = &page->counts_field;
    if (cache && cache->desc && cache->valid && block < cache->blocks_total &&
        cache->valid[block]) {
        *offset = cache->desc[block].offset;
        *byte_count = cache->desc[block].byte_count;
        return QW_STATUS_OK;
    }
    if (!ts_field_item(ctx, offsets, block, page->big_endian, &off)) {
        return QW_STATUS_ERR_FORMAT;
    }
    if (!ts_field_item(ctx, counts, block, page->big_endian, &len)) {
        return QW_STATUS_ERR_FORMAT;
    }
    if (!ts_range_ok(ctx, off, len)) return QW_STATUS_ERR_FORMAT;
    if (cache && cache->desc && cache->valid && block < cache->blocks_total) {
        cache->desc[block].offset = off;
        cache->desc[block].byte_count = len;
        cache->valid[block] = 1u;
    }
    *offset = off;
    *byte_count = len;
    return QW_STATUS_OK;
}

/* ------------------------------------------------------- mapping axes ----- */

static uint32_t ts_axis_value(const TsAxis *axis, uint32_t output_index)
{
    if (!axis->rational) {
        uint64_t value =
            ((uint64_t)2u * output_index + 1u) * (uint64_t)axis->length /
            ((uint64_t)2u * axis->out_n);
        if (value >= axis->length) value = (uint64_t)axis->length - 1u;
        return axis->start + (uint32_t)value;
    }
    {
        int64_t scaled = axis->origin + (int64_t)output_index;
        uint64_t value;
        if (scaled < 0 || (uint64_t)scaled >= (uint64_t)axis->scaled_n) {
            return 0u; /* caller only queries valid indices */
        }
        /* M7 canonical v2 fit rule: the source index is taken against the
         * ROUNDED scaled content size, not the unrounded rational:
         *   dw = max(1, round(W*scale_num/scale_den)) = scaled_n
         *   sx = min(W-1, floor((2*scaled+1)*W / (2*dw)))
         * When W*num/den is not an integer, W/dw differs from den/num and
         * the old formula drifted by one source pixel at half-way ties. */
        value = ((uint64_t)2u * (uint64_t)scaled + 1u) *
                (uint64_t)axis->src_len /
                ((uint64_t)2u * (uint64_t)axis->scaled_n);
        if (value >= axis->src_len) value = (uint64_t)axis->src_len - 1u;
        return (uint32_t)value;
    }
}

/* First output index in [lo,hi) whose mapped source coordinate is >= target;
 * returns hi when none. */
static uint32_t ts_axis_first_at_least(const TsAxis *axis, uint32_t target)
{
    uint32_t lo = axis->lo;
    uint32_t hi = axis->hi;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (ts_axis_value(axis, mid) >= target) {
            hi = mid;
        } else {
            lo = mid + 1u;
        }
    }
    return lo;
}

static uint64_t ts_rational_scaled(uint32_t dim, uint32_t num, uint32_t den)
{
    uint64_t scaled = ((uint64_t)dim * (uint64_t)num + (uint64_t)den / 2u) /
                      (uint64_t)den;
    return scaled ? scaled : 1u;
}

static void ts_axis_init_nearest(TsAxis *axis, uint32_t start, uint32_t length,
                                 uint32_t out_n)
{
    memset(axis, 0, sizeof(*axis));
    axis->rational = 0;
    axis->out_n = out_n;
    axis->start = start;
    axis->length = length;
    axis->lo = 0u;
    axis->hi = out_n;
}

static void ts_axis_init_rational(TsAxis *axis, uint32_t out_n,
                                  uint32_t src_len, uint32_t num,
                                  uint32_t den, uint32_t scaled_n,
                                  int64_t origin)
{
    int64_t lo;
    int64_t hi;
    memset(axis, 0, sizeof(*axis));
    axis->rational = 1;
    axis->out_n = out_n;
    axis->src_len = src_len;
    axis->scale_num = num;
    axis->scale_den = den;
    axis->origin = origin;
    axis->scaled_n = scaled_n;
    lo = -origin;
    if (lo < 0) lo = 0;
    if (lo > (int64_t)out_n) lo = (int64_t)out_n;
    hi = (int64_t)scaled_n - origin;
    if (hi < 0) hi = 0;
    if (hi > (int64_t)out_n) hi = (int64_t)out_n;
    if (hi < lo) hi = lo;
    axis->lo = (uint32_t)lo;
    axis->hi = (uint32_t)hi;
}

/* ----------------------------------------------- request validation ------- */

static QwStatus ts_validate_options(const QwTiffStreamOptions *options,
                                    const char **why)
{
    if (!options || options->struct_size != sizeof(*options) ||
        options->flags != 0u || options->reserved != 0u ||
        !options->read_at) {
        if (why) *why = "options";
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (!options->width || !options->height || options->sampling > 2u) {
        if (why) *why = "window";
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (options->sampling == 2u &&
        (options->scale_num == 0u || options->scale_den == 0u ||
         options->x != 0u || options->y != 0u)) {
        if (why) *why = "rational";
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    return QW_STATUS_OK;
}

static void ts_run_from_page(TsRun *run, const TsPage *page)
{
    memset(run, 0, sizeof(*run));
    run->page = page;
    run->path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
    run->fallback = QW_TIFF_STREAM_FALLBACK_NONE;
    run->blocks_total = page->geom.blocks_total;
}

static void ts_stats_fill(QwTiffStreamStats *stats, const TsRun *run)
{
    if (!stats) return;
    memset(stats, 0, sizeof(*stats));
    stats->struct_size = sizeof(*stats);
    stats->flags = run->flags;
    stats->path = run->path;
    stats->fallback = run->fallback;
    stats->sampling = 0u;
    if (run->page) {
        const TsPage *page = run->page;
        const QwTiffImageInfo *info = &page->info;
        stats->source_width = info->width;
        stats->source_height = info->height;
        stats->compression = info->compression;
        stats->bits_per_sample = info->bits_per_sample;
        stats->samples_per_pixel = info->samples_per_pixel;
        stats->extra_sample_type = info->extra_sample_type;
        stats->tiled = (uint8_t)page->geom.tiled;
        stats->big_tiff = page->big_tiff;
        stats->big_endian = page->big_endian;
        stats->output_width = run->out_w;
        stats->output_height = run->out_h;
    }
    stats->bytes_requested = run->bytes_requested;
    stats->bytes_read = run->bytes_read;
    stats->blocks_total = run->blocks_total;
    stats->blocks_decoded = run->blocks_decoded;
    stats->strips_decoded = run->strips_decoded;
    stats->tiles_decoded = run->tiles_decoded;
    stats->source_rows_scanned = run->source_rows;
    stats->source_pixels_scanned = run->source_pixels;
    stats->decoded_bytes = run->decoded_bytes;
    stats->output_pixels = run->output_pixels;
    stats->output_bytes = run->output_bytes;
    stats->working_bytes = run->working_peak;
    stats->temp_bytes = run->temp_peak;
    stats->block_peak_bytes = run->block_peak;
    stats->index_bytes = run->index_bytes;
    stats->session_fixed_bytes = run->session_fixed_bytes;
}

static uint32_t ts_fallback_for_status(QwStatus status, int orientation_bad,
                                       int budget_working, int budget_output)
{
    if (status == QW_STATUS_OK) return QW_TIFF_STREAM_FALLBACK_NONE;
    if (status == QW_STATUS_ERR_CANCELLED) {
        return QW_TIFF_STREAM_FALLBACK_CANCELLED;
    }
    if (status == QW_STATUS_ERR_IO) return QW_TIFF_STREAM_FALLBACK_IO;
    if (status == QW_STATUS_ERR_FORMAT) return QW_TIFF_STREAM_FALLBACK_FORMAT;
    if (status == QW_STATUS_ERR_RESOURCE_LIMIT) {
        if (budget_output) return QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT;
        if (budget_working) return QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        return QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
    }
    if (status == QW_STATUS_ERR_UNSUPPORTED) {
        return orientation_bad ? QW_TIFF_STREAM_FALLBACK_ORIENTATION
                               : QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
    }
    return QW_TIFF_STREAM_FALLBACK_NONE;
}

/* -------------------------------------------------------- decode core ----- */

/* Conservative per-block scratch bound for the working preflight. */
static uint64_t ts_scratch_bound(const TsPage *page, uint64_t decoded_bytes,
                                 uint64_t comp_size)
{
    const QwTiffImageInfo *info = &page->info;
    uint64_t bound = 0u;
    if (info->compression == QW_TIFF_COMPRESSION_CCITT_G3 ||
        info->compression == QW_TIFF_COMPRESSION_CCITT_G4) {
        bound = decoded_bytes;
    } else if (info->compression == QW_TIFF_COMPRESSION_JPEG ||
               info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) {
        bound = (uint64_t)page->tables_size + comp_size + 8u;
    }
    if (info->predictor == 3u) {
        uint64_t row = page->geom.tiled ? page->geom.tile_row_bytes
                                        : page->geom.source_row_bytes;
        if (row > bound) bound = row;
    }
    return bound;
}

static QwStatus ts_decode_core(TsCtx *ctx, const QwTiffStreamOptions *options,
                               const TsPage *page, TsBlockCache *cache,
                               uint8_t *out_rgba, size_t out_size, TsRun *run,
                               uint64_t meta_in_working,
                               uint64_t meta_in_index, int *out_cached_used)
{
    const QwTiffImageInfo *info = &page->info;
    const TsGeom *geom = &page->geom;
    uint32_t out_w, out_h;
    uint64_t out_bytes;
    uint32_t scale_num = options->scale_num;
    uint32_t scale_den = options->scale_den;
    int rational = options->sampling == 2u;
    TsAxis axis_x, axis_y;
    uint64_t sx0, sx1, sy0, sy1;
    uint64_t bx0, bx1, by0, by1;
    uint64_t max_comp = 0u;
    uint64_t max_scratch = 0u;
    uint64_t temp_peak;
    uint64_t working;
    uint8_t *block_buf = NULL;
    uint8_t *comp_buf = NULL;
    uint32_t bx, by;
    QwTiffPixelEnv env;
    int scratch_unknown = 0;
    int cache_used = 0;
    QwStatus status = QW_STATUS_OK;

    run->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    if (info->compression == QW_TIFF_COMPRESSION_JPEG ||
        info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) {
        scratch_unknown = 1;
    }
    /* --- window / output geometry --- */
    if (options->x >= info->width || options->y >= info->height ||
        options->width > info->width - options->x ||
        options->height > info->height - options->y) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    out_w = options->out_width ? options->out_width : options->width;
    out_h = options->out_height ? options->out_height : options->height;
    if (!out_w || !out_h) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if ((uint64_t)out_h > UINT64_MAX / ((uint64_t)out_w * 4u)) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT;
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    out_bytes = (uint64_t)out_w * (uint64_t)out_h * 4u;
    if (out_bytes > SIZE_MAX || out_bytes != (uint64_t)out_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    run->out_w = out_w;
    run->out_h = out_h;
    run->output_pixels = (uint64_t)out_w * out_h;
    run->output_bytes = out_bytes;
    if (options->max_output_bytes &&
        out_bytes > options->max_output_bytes) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT;
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    if (rational) {
        uint64_t scaled_x;
        uint64_t scaled_y;
        if (options->scale_origin_x > INT64_MAX - (int64_t)out_w ||
            options->scale_origin_y > INT64_MAX - (int64_t)out_h ||
            options->scale_origin_x < INT64_MIN + (int64_t)out_w ||
            options->scale_origin_y < INT64_MIN + (int64_t)out_h) {
            run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        scaled_x = ts_rational_scaled(info->width, scale_num, scale_den);
        scaled_y = ts_rational_scaled(info->height, scale_num, scale_den);
        if (scaled_x > UINT32_MAX || scaled_y > UINT32_MAX) {
            run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        ts_axis_init_rational(&axis_x, out_w, info->width, scale_num,
                              scale_den, (uint32_t)scaled_x,
                              options->scale_origin_x);
        ts_axis_init_rational(&axis_y, out_h, info->height, scale_num,
                              scale_den, (uint32_t)scaled_y,
                              options->scale_origin_y);
        if (axis_x.lo >= axis_x.hi || axis_y.lo >= axis_y.hi) {
            /* Everything transparent: no block is needed or read. */
            if (options->max_working_bytes &&
                meta_in_working > options->max_working_bytes) {
                run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
                return QW_STATUS_ERR_RESOURCE_LIMIT;
            }
            memset(out_rgba, 0, (size_t)out_bytes);
            run->working_peak = meta_in_working;
            run->temp_peak = 0u;
            run->block_peak = 0u;
            run->index_bytes = meta_in_index;
            run->bytes_requested = ctx->bytes_requested;
            run->bytes_read = ctx->bytes_read;
            if (scratch_unknown) {
                run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
            }
            return QW_STATUS_OK;
        }
    } else {
        ts_axis_init_nearest(&axis_x, options->x, options->width, out_w);
        ts_axis_init_nearest(&axis_y, options->y, options->height, out_h);
    }

    /* --- source rectangle touched by the request --- */
    if (!rational) {
        sx0 = options->x;
        sx1 = (uint64_t)options->x + options->width;
        sy0 = options->y;
        sy1 = (uint64_t)options->y + options->height;
    } else {
        sx0 = ts_axis_value(&axis_x, axis_x.lo);
        sx1 = (uint64_t)ts_axis_value(&axis_x, axis_x.hi - 1u) + 1u;
        sy0 = ts_axis_value(&axis_y, axis_y.lo);
        sy1 = (uint64_t)ts_axis_value(&axis_y, axis_y.hi - 1u) + 1u;
    }
    if (geom->tiled) {
        bx0 = sx0 / geom->block_width;
        bx1 = (sx1 - 1u) / geom->block_width + 1u;
        by0 = sy0 / geom->block_height;
        by1 = (sy1 - 1u) / geom->block_height + 1u;
    } else {
        bx0 = 0u;
        bx1 = 1u;
        by0 = sy0 / geom->strip_rows;
        by1 = (sy1 - 1u) / geom->strip_rows + 1u;
    }

    /* --- pass 1: per-block geometry, descriptors and the working bound --- */
    for (by = (uint32_t)by0; by < (uint32_t)by1; ++by) {
        for (bx = (uint32_t)bx0; bx < (uint32_t)bx1; ++bx) {
            uint64_t block = (uint64_t)by * geom->across + bx;
            uint64_t x0, x1, y0, y1;
            uint32_t rows, width_used;
            size_t row_bytes, decoded_bytes;
            uint32_t ox0, ox1, oy0, oy1;
            uint64_t off, len, scratch;
            if (ctx->cancel && ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            ts_block_shape(page, block, &x0, &x1, &y0, &y1, &rows, &row_bytes,
                           &decoded_bytes, &width_used);
            (void)width_used;
            ox0 = ts_axis_first_at_least(&axis_x, (uint32_t)x0);
            ox1 = ts_axis_first_at_least(&axis_x, (uint32_t)x1);
            oy0 = ts_axis_first_at_least(&axis_y, (uint32_t)y0);
            oy1 = ts_axis_first_at_least(&axis_y, (uint32_t)y1);
            if (ox0 >= ox1 || oy0 >= oy1) continue;
            status = ts_block_descriptor(ctx, page, cache, block, &off, &len);
            if (status != QW_STATUS_OK) goto fail;
            (void)off;
            scratch = ts_scratch_bound(page, (uint64_t)decoded_bytes, len);
            if (len > max_comp) max_comp = len;
            if (scratch > max_scratch) max_scratch = scratch;
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
        }
    }
    if (max_comp > UINT64_MAX - max_scratch) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    temp_peak = max_comp + max_scratch;
    if (meta_in_working > UINT64_MAX - geom->block_max_bytes ||
        meta_in_working + geom->block_max_bytes > UINT64_MAX - temp_peak) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    working = meta_in_working + geom->block_max_bytes + temp_peak;
    run->working_peak = working;
    run->temp_peak = temp_peak;
    run->block_peak = geom->block_max_bytes;
    if (options->max_working_bytes && working > options->max_working_bytes) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    run->index_bytes = meta_in_index;

    /* --- allocations (all budget checks are already done) --- */
    memset(out_rgba, 0, (size_t)out_bytes);
    block_buf = (uint8_t *)malloc(geom->block_max_bytes
                                      ? (size_t)geom->block_max_bytes
                                      : 1u);
    if (!block_buf) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    if (max_comp) {
        comp_buf = (uint8_t *)malloc((size_t)max_comp);
        if (!comp_buf) {
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto fail;
        }
    }
    env.info = info;
    env.big_endian = page->big_endian;
    env.palette = page->palette;
    env.palette_entries = page->palette_entries;

    /* --- pass 2: decode each needed block once and scatter its pixels --- */
    for (by = (uint32_t)by0; by < (uint32_t)by1; ++by) {
        for (bx = (uint32_t)bx0; bx < (uint32_t)bx1; ++bx) {
            uint64_t block = (uint64_t)by * geom->across + bx;
            uint64_t x0, x1, y0, y1;
            uint32_t rows, width_used;
            size_t row_bytes, decoded_bytes;
            uint32_t ox0, ox1, oy0, oy1;
            uint64_t off, len;
            QwTiffScratchStats scratch;
            uint32_t oy;
            int cached_desc = 0;
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            ts_block_shape(page, block, &x0, &x1, &y0, &y1, &rows, &row_bytes,
                           &decoded_bytes, &width_used);
            ox0 = ts_axis_first_at_least(&axis_x, (uint32_t)x0);
            ox1 = ts_axis_first_at_least(&axis_x, (uint32_t)x1);
            oy0 = ts_axis_first_at_least(&axis_y, (uint32_t)y0);
            oy1 = ts_axis_first_at_least(&axis_y, (uint32_t)y1);
            if (ox0 >= ox1 || oy0 >= oy1) continue;
            if (cache && cache->desc && cache->valid &&
                block < cache->blocks_total && cache->valid[block]) {
                cached_desc = 1;
            }
            status = ts_block_descriptor(ctx, page, cache, block, &off, &len);
            if (status != QW_STATUS_OK) goto fail;
            if (cached_desc) cache_used = 1;
            if (len > max_comp) { /* cannot happen: pass 1 saw every block */
                status = QW_STATUS_ERR_FORMAT;
                goto fail;
            }
            if (len) {
                status = ts_read(ctx, off, comp_buf, (size_t)len);
                if (status != QW_STATUS_OK) goto fail;
            }
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            memset(&scratch, 0, sizeof(scratch));
            status = tiff_decode_block_buffer(
                comp_buf, (size_t)len, page->tables, page->tables_size, info,
                page->big_endian, width_used, rows, row_bytes, block_buf,
                decoded_bytes, &scratch);
            if (status != QW_STATUS_OK) goto fail;
            if (scratch.codec_internal_unknown) scratch_unknown = 1;
            run->blocks_decoded++;
            if (geom->tiled) {
                run->tiles_decoded++;
            } else {
                run->strips_decoded++;
            }
            run->source_rows += rows;
            run->source_pixels += (uint64_t)width_used * (uint64_t)rows;
            run->decoded_bytes += decoded_bytes;
            for (oy = oy0; oy < oy1; ++oy) {
                uint32_t sy = ts_axis_value(&axis_y, oy);
                const uint8_t *row =
                    block_buf + (size_t)(sy - (uint32_t)y0) * row_bytes;
                uint8_t *out_row = out_rgba + (size_t)oy * out_w * 4u;
                uint32_t ox;
                if (ctx->cancel && ts_poll(ctx)) {
                    status = QW_STATUS_ERR_CANCELLED;
                    goto fail;
                }
                for (ox = ox0; ox < ox1; ++ox) {
                    uint32_t sx = ts_axis_value(&axis_x, ox);
                    uint8_t rgba[4];
                    uint32_t lx = sx - (uint32_t)x0;
                    if (!tiff_pixel_rgba(&env, row, lx, rgba)) {
                        status = QW_STATUS_ERR_FORMAT;
                        goto fail;
                    }
                    memcpy(out_row + (size_t)ox * 4u, rgba, 4u);
                }
            }
        }
    }
    if (ctx->cancel && ts_poll(ctx)) {
        status = QW_STATUS_ERR_CANCELLED;
        goto fail;
    }
    free(block_buf);
    free(comp_buf);
    if (scratch_unknown) run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
    if (out_cached_used) *out_cached_used = cache_used;
    run->bytes_requested = ctx->bytes_requested;
    run->bytes_read = ctx->bytes_read;
    return QW_STATUS_OK;

fail:
    free(block_buf);
    free(comp_buf);
    run->bytes_requested = ctx->bytes_requested;
    run->bytes_read = ctx->bytes_read;
    if (run->fallback == QW_TIFF_STREAM_FALLBACK_NONE) {
        run->fallback = ts_fallback_for_status(status, 0, 1, 0);
    }
    if (scratch_unknown) {
        run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
    }
    return status;
}

/* ------------------------------------------------------------- probe ------ */

static int ts_estimate_working(const QwTiffImageInfo *info,
                               const TsGeom *geom, uint64_t palette_bytes,
                               uint64_t tables_bytes, uint64_t *out)
{
    uint64_t comp_est;
    uint64_t scratch_est;
    uint64_t row_bytes =
        geom->tiled ? geom->tile_row_bytes : geom->source_row_bytes;
    uint64_t total;
    if (geom->block_max_bytes > (UINT64_MAX - 4096u) / 2u) return 0;
    comp_est = 2u * geom->block_max_bytes + 4096u;
    scratch_est = geom->block_max_bytes;
    if (row_bytes > scratch_est) scratch_est = row_bytes;
    if (info->compression == QW_TIFF_COMPRESSION_JPEG ||
        info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) {
        if (tables_bytes > UINT64_MAX - comp_est - 8u) return 0;
        if (tables_bytes + comp_est + 8u > scratch_est) {
            scratch_est = tables_bytes + comp_est + 8u;
        }
    }
    if (palette_bytes > UINT64_MAX - tables_bytes) return 0;
    if (geom->block_max_bytes > UINT64_MAX - comp_est ||
        geom->block_max_bytes + comp_est > UINT64_MAX - scratch_est) {
        return 0;
    }
    total = palette_bytes + tables_bytes + geom->block_max_bytes + comp_est +
            scratch_est;
    *out = total;
    return 1;
}

QwStatus qwtiff_stream_probe(const QwTiffStreamOptions *options,
                             QwTiffStreamProbe *out_probe)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    uint32_t page_count = 0u;
    QwStatus status;
    TsTagCtx tag_ctx;
    QwTiffTagSource source;
    QwTiffImageInfo info;
    TsGeom geom;
    uint64_t value;
    uint64_t table_bytes = 0u;
    uint64_t palette_bytes = 0u;
    int info_ok = 0;

    if (!out_probe) return QW_STATUS_ERR_INVALID_ARGUMENT;
    memset(out_probe, 0, sizeof(*out_probe));
    out_probe->struct_size = sizeof(*out_probe);
    out_probe->index_limit_bytes = QW_TIFF_STREAM_INDEX_LIMIT_BYTES;
    out_probe->session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
    if (!options || options->struct_size != sizeof(*options) ||
        options->flags != 0u || options->reserved != 0u ||
        !options->read_at) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_init(&ctx, options->read_at, options->user, options->total_size,
                options->cancel, options->cancel_user);
    memset(&header, 0, sizeof(header));
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) return status;
    status = ts_walk_count(&ctx, &header, &page_count);
    if (status != QW_STATUS_OK) return status;
    if (options->page_index >= page_count) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    status = ts_scan_page(&ctx, &header, options->page_index, &dir);
    if (status != QW_STATUS_OK) return status;
    out_probe->page_index = options->page_index;
    out_probe->page_count = page_count;
    out_probe->next_ifd_offset = dir.next_ifd;

    tag_ctx.ctx = &ctx;
    tag_ctx.dir = &dir;
    tag_ctx.big_endian = header.big_endian;
    source.context = &tag_ctx;
    source.find = ts_source_find;
    source.item = ts_source_item;

    /* Raw geometry (available even when the page is not streamable). */
    if (tiff_source_tag_scalar(&source, TIFF_TAG_IMAGE_WIDTH, 0u, &value,
                               NULL)) {
        out_probe->width = value <= UINT32_MAX ? (uint32_t)value : 0u;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_IMAGE_LENGTH, 0u, &value,
                               NULL)) {
        out_probe->height = value <= UINT32_MAX ? (uint32_t)value : 0u;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_BITS_PER_SAMPLE, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->bits_per_sample = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_SAMPLES_PER_PIXEL, 1u,
                               &value, NULL) && value <= UINT16_MAX) {
        out_probe->samples_per_pixel = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_COMPRESSION, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->compression = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_PHOTOMETRIC, 0u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->photometric = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_ORIENTATION, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->orientation = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_PREDICTOR, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->predictor = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_SAMPLE_FORMAT, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->sample_format = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_EXTRA_SAMPLES, 0u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->extra_sample_type = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_ROWS_PER_STRIP, 0u, &value,
                               NULL) && value <= UINT32_MAX) {
        out_probe->rows_per_strip = (uint32_t)value;
    }
    if (ts_field(&dir, TIFF_TAG_TILE_OFFSETS)) {
        out_probe->tiled = 1u;
        if (tiff_source_tag_scalar(&source, TIFF_TAG_TILE_WIDTH, 0u, &value,
                                   NULL) && value <= UINT32_MAX) {
            out_probe->tile_width = (uint32_t)value;
        }
        if (tiff_source_tag_scalar(&source, TIFF_TAG_TILE_LENGTH, 0u, &value,
                                   NULL) && value <= UINT32_MAX) {
            out_probe->tile_length = (uint32_t)value;
        }
    }
    out_probe->big_tiff = (uint16_t)header.big_tiff;
    out_probe->big_endian = (uint16_t)header.big_endian;
    out_probe->output_width = out_probe->orientation >= 5u
                                  ? out_probe->height
                                  : out_probe->width;
    out_probe->output_height = out_probe->orientation >= 5u
                                   ? out_probe->width
                                   : out_probe->height;
    if (out_probe->rows_per_strip == 0u && !out_probe->tiled) {
        out_probe->rows_per_strip = out_probe->height;
    }

    memset(&info, 0, sizeof(info));
    status = tiff_parse_image_info_from(&source, 1, &info);
    if (status == QW_STATUS_ERR_FORMAT) return status;
    if (status == QW_STATUS_OK) {
        info_ok = 1;
    }
    if (!info_ok) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->output_channels = (uint16_t)info.output_channels;
    out_probe->output_width =
        info.orientation >= 5u ? info.height : info.width;
    out_probe->output_height =
        info.orientation >= 5u ? info.width : info.height;
    memset(&geom, 0, sizeof(geom));
    status = ts_geometry(&info, &geom);
    if (status != QW_STATUS_OK) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->blocks_total = geom.blocks_total;
    out_probe->block_bytes = geom.block_max_bytes;
    if (info.photometric == QW_TIFF_PHOTOMETRIC_PALETTE) {
        palette_bytes = (UINT64_C(1) << info.bits_per_sample) * 3u;
    }
    {
        TsField *tables = ts_field(&dir, TIFF_TAG_JPEG_TABLES);
        if (tables && (info.compression == QW_TIFF_COMPRESSION_JPEG ||
                       info.compression == QW_TIFF_COMPRESSION_JPEG_OLD)) {
            table_bytes = tables->count * (uint64_t)ts_type_size(tables->type);
        }
    }
    if (!ts_estimate_working(&info, &geom, palette_bytes, table_bytes,
                             &out_probe->working_bytes)) {
        out_probe->working_bytes = 0u;
    }
    if (info.orientation != 1u) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_ORIENTATION;
        return QW_STATUS_OK;
    }
    if (ts_is_cmyk_jpeg(&info) || out_probe->working_bytes == 0u) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->stream_supported = 1u;
    out_probe->fallback = QW_TIFF_STREAM_FALLBACK_NONE;
    return QW_STATUS_OK;
}

uint64_t qwtiff_stream_working_bytes(const QwTiffStreamProbe *probe)
{
    return probe ? probe->working_bytes : 0u;
}

/* ---------------------------------------------------- stateless decode ---- */

QwStatus qwtiff_decode_region_stream(uint32_t page_index,
                                     const QwTiffStreamOptions *options,
                                     uint8_t *out_rgba, size_t out_size,
                                     QwTiffStreamStats *out_stats)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    TsPage page;
    TsRun run;
    uint32_t page_count = 0u;
    QwStatus status;
    int orientation_bad = 0;

    memset(&page, 0, sizeof(page));
    memset(&run, 0, sizeof(run));
    if (out_stats) {
        memset(out_stats, 0, sizeof(*out_stats));
        out_stats->struct_size = sizeof(*out_stats);
        out_stats->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    }
    status = ts_validate_options(options, NULL);
    if (status != QW_STATUS_OK) return status;
    if (!out_rgba) return QW_STATUS_ERR_INVALID_ARGUMENT;
    ts_ctx_init(&ctx, options->read_at, options->user, options->total_size,
                options->cancel, options->cancel_user);
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) goto done;
    status = ts_walk_count(&ctx, &header, &page_count);
    if (status != QW_STATUS_OK) goto done;
    if (page_index >= page_count) {
        status = QW_STATUS_ERR_INVALID_ARGUMENT;
        goto done;
    }
    status = ts_scan_page(&ctx, &header, page_index, &dir);
    if (status != QW_STATUS_OK) goto done;
    status = ts_page_build(&ctx, &header, &dir, options->max_working_bytes,
                           &page);
    if (status != QW_STATUS_OK) goto done;
    ts_run_from_page(&run, &page);
    if (page.info.orientation != 1u) {
        orientation_bad = 1;
        status = QW_STATUS_ERR_UNSUPPORTED;
        goto done;
    }
    if (ts_is_cmyk_jpeg(&page.info)) {
        status = QW_STATUS_ERR_UNSUPPORTED;
        goto done;
    }
    if (page.tables_invalid) {
        status = QW_STATUS_ERR_DECODE;
        goto done;
    }
    status = ts_decode_core(&ctx, options, &page, NULL, out_rgba, out_size,
                            &run, page.meta_bytes, 0u, NULL);
done:
    run.bytes_requested = ctx.bytes_requested;
    run.bytes_read = ctx.bytes_read;
    if (run.page) {
        if (status == QW_STATUS_OK) {
            run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
            run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
        } else if (run.fallback == QW_TIFF_STREAM_FALLBACK_NONE ||
                   run.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING) {
            run.fallback = ts_fallback_for_status(status, orientation_bad, 1, 0);
        }
    } else {
        run.fallback = ts_fallback_for_status(status, 0, 1, 0);
        if (status == QW_STATUS_ERR_UNSUPPORTED) {
            run.fallback = orientation_bad
                               ? QW_TIFF_STREAM_FALLBACK_ORIENTATION
                               : QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        }
    }
    if (status == QW_STATUS_OK) {
        run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
        run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
    }
    if (run.page) {
        run.flags = (uint32_t)(run.flags | QW_TIFF_STREAM_STATS_INPUT_EXACT);
    }
    ts_stats_fill(out_stats, &run);
    if (out_stats) {
        out_stats->page_index = page_index;
        out_stats->sampling = options ? options->sampling : 0u;
        out_stats->flags = (uint32_t)(run.flags |
                                      QW_TIFF_STREAM_STATS_INPUT_EXACT);
        if (run.fallback) out_stats->path = 0u;
    }
    ts_page_release(&page);
    return status;
}

/* ------------------------------------------------------------ sessions --- */

typedef struct TsCachedPage {
    int used;
    uint32_t page_index;
    uint64_t last_used;
    TsPage page;
    TsBlockDesc *desc;
    uint8_t *valid;
    uint64_t index_bytes; /* heap bytes charged to the session index */
} TsCachedPage;

struct QwTiffStreamSession {
    QwTiffStreamReadAt read_at;
    void *user;
    uint64_t total_size;
    TsCachedPage pages[QW_TIFF_STREAM_SESSION_PAGES];
    uint64_t clock;
    uint64_t index_bytes;
};

uint64_t qwtiff_stream_session_fixed_bytes(void)
{
    return (uint64_t)sizeof(struct QwTiffStreamSession);
}

uint64_t qwtiff_stream_index_limit_bytes(void)
{
    return QW_TIFF_STREAM_INDEX_LIMIT_BYTES;
}

static void ts_cached_page_release(TsCachedPage *cached)
{
    if (!cached) return;
    ts_page_release(&cached->page);
    free(cached->desc);
    free(cached->valid);
    memset(cached, 0, sizeof(*cached));
}

QwStatus qwtiff_stream_session_create(const QwTiffStreamOptions *options,
                                      QwTiffStreamSession **out_session)
{
    QwTiffStreamSession *session;
    if (!out_session) return QW_STATUS_ERR_INVALID_ARGUMENT;
    *out_session = NULL;
    if (!options || !options->read_at || !options->total_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    session = (QwTiffStreamSession *)calloc(1u, sizeof(*session));
    if (!session) return QW_STATUS_ERR_OUT_OF_MEMORY;
    session->read_at = options->read_at;
    session->user = options->user;
    session->total_size = options->total_size;
    *out_session = session;
    return QW_STATUS_OK;
}

void qwtiff_stream_session_close(QwTiffStreamSession *session)
{
    unsigned i;
    if (!session) return;
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        ts_cached_page_release(&session->pages[i]);
    }
    free(session);
}

uint64_t qwtiff_stream_session_index_bytes(const QwTiffStreamSession *session)
{
    return session ? session->index_bytes : 0u;
}

static QwStatus ts_session_get_page(QwTiffStreamSession *session,
                                    uint32_t page_index,
                                    TsCachedPage **out_cached,
                                    TsPage *temp_page, int *temp_used,
                                    TsCtx *ctx)
{
    unsigned i;
    TsCachedPage *target = NULL;
    TsHeader header;
    TsDir dir;
    uint32_t page_count = 0u;
    QwStatus status;

    *out_cached = NULL;
    *temp_used = 0;
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        if (session->pages[i].used &&
            session->pages[i].page_index == page_index) {
            session->clock++;
            session->pages[i].last_used = session->clock;
            *out_cached = &session->pages[i];
            return QW_STATUS_OK;
        }
    }
    status = ts_parse_header(ctx, &header);
    if (status != QW_STATUS_OK) return status;
    status = ts_walk_count(ctx, &header, &page_count);
    if (status != QW_STATUS_OK) return status;
    if (page_index >= page_count) return QW_STATUS_ERR_INVALID_ARGUMENT;
    status = ts_scan_page(ctx, &header, page_index, &dir);
    if (status != QW_STATUS_OK) return status;

    /* Choose an LRU slot; prefer a free slot. */
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        if (!session->pages[i].used) {
            target = &session->pages[i];
            break;
        }
        if (!target || session->pages[i].last_used < target->last_used) {
            target = &session->pages[i];
        }
    }
    {
        TsPage built;
        uint64_t reserved_after;
        uint64_t index_with;
        status = ts_page_build(ctx, &header, &dir, 0u, &built);
        if (status != QW_STATUS_OK) return status;
        reserved_after = session->index_bytes;
        if (target->used) {
            reserved_after -= target->index_bytes;
        }
        if (built.geom.blocks_total >
            SIZE_MAX / (uint64_t)(sizeof(TsBlockDesc) + 1u)) {
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        index_with = built.geom.blocks_total *
                     (uint64_t)(sizeof(TsBlockDesc) + 1u);
        if (built.meta_bytes > QW_TIFF_STREAM_INDEX_LIMIT_BYTES ||
            index_with > QW_TIFF_STREAM_INDEX_LIMIT_BYTES - built.meta_bytes) {
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        index_with += built.meta_bytes;
        if (reserved_after > QW_TIFF_STREAM_INDEX_LIMIT_BYTES ||
            index_with > QW_TIFF_STREAM_INDEX_LIMIT_BYTES - reserved_after) {
            /* Index budget exhausted for this page: use it per call. */
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        ts_cached_page_release(target);
        target->used = 1;
        target->page_index = page_index;
        session->clock++;
        target->last_used = session->clock;
        target->page = built;
        target->desc = (TsBlockDesc *)calloc(
            built.geom.blocks_total ? (size_t)built.geom.blocks_total : 1u,
            sizeof(TsBlockDesc));
        target->valid = (uint8_t *)calloc(
            built.geom.blocks_total ? (size_t)built.geom.blocks_total : 1u,
            1u);
        if (!target->desc || !target->valid) {
            ts_cached_page_release(target);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        target->index_bytes = index_with;
        session->index_bytes = reserved_after + target->index_bytes;
        *out_cached = target;
        return QW_STATUS_OK;
    }
}

QwStatus qwtiff_stream_session_decode(QwTiffStreamSession *session,
                                      const QwTiffStreamOptions *options,
                                      uint8_t *out_rgba, size_t out_size,
                                      QwTiffStreamStats *out_stats)
{
    TsCtx ctx;
    TsRun run;
    TsCachedPage *cached = NULL;
    TsPage temp_page;
    int temp_used = 0;
    QwStatus status;
    int orientation_bad = 0;
    int cache_used = 0;
    uint64_t meta_index;
    uint64_t meta_working;
    TsBlockCache cache;
    TsBlockCache *cache_ptr = NULL;

    memset(&temp_page, 0, sizeof(temp_page));
    memset(&run, 0, sizeof(run));
    if (out_stats) {
        memset(out_stats, 0, sizeof(*out_stats));
        out_stats->struct_size = sizeof(*out_stats);
        out_stats->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    }
    if (!session) return QW_STATUS_ERR_INVALID_ARGUMENT;
    status = ts_validate_options(options, NULL);
    if (status != QW_STATUS_OK) return status;
    if (!out_rgba || options->read_at != session->read_at ||
        options->user != session->user ||
        options->total_size != session->total_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_init(&ctx, session->read_at, session->user, session->total_size,
                options->cancel, options->cancel_user);
    status = ts_session_get_page(session, options->page_index, &cached,
                                 &temp_page, &temp_used, &ctx);
    if (status != QW_STATUS_OK) goto done;
    {
        TsPage *page = cached ? &cached->page : &temp_page;
        ts_run_from_page(&run, page);
        if (page->info.orientation != 1u) {
            orientation_bad = 1;
            status = QW_STATUS_ERR_UNSUPPORTED;
            goto done;
        }
        if (ts_is_cmyk_jpeg(&page->info)) {
            status = QW_STATUS_ERR_UNSUPPORTED;
            goto done;
        }
        if (page->tables_invalid) {
            status = QW_STATUS_ERR_DECODE;
            goto done;
        }
        if (cached) {
            meta_index = cached->index_bytes;
            meta_working = 0u;
            cache.blocks_total = cached->page.geom.blocks_total;
            cache.desc = cached->desc;
            cache.valid = cached->valid;
            cache_ptr = &cache;
            cache_used = 1;
        } else {
            meta_index = 0u;
            meta_working = page->meta_bytes;
        }
        run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
        status = ts_decode_core(&ctx, options, page, cache_ptr, out_rgba,
                                out_size, &run, meta_working, meta_index,
                                &cache_used);
        if (status == QW_STATUS_OK) {
            run.flags |= QW_TIFF_STREAM_STATS_INPUT_EXACT;
            if (cache_used) run.flags |= QW_TIFF_STREAM_STATS_SESSION_INDEX;
            run.index_bytes = session->index_bytes;
            run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
        }
    }
done:
    run.bytes_requested = ctx.bytes_requested;
    run.bytes_read = ctx.bytes_read;
    if (run.page) {
        if (status == QW_STATUS_OK) {
            run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
            run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
        } else if (run.fallback == QW_TIFF_STREAM_FALLBACK_NONE ||
                   run.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING) {
            run.fallback = ts_fallback_for_status(status, orientation_bad, 1, 0);
        }
    } else {
        run.fallback = ts_fallback_for_status(status, 0, 1, 0);
        if (status == QW_STATUS_ERR_UNSUPPORTED) {
            run.fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        }
    }
    if (run.page) {
        run.flags = (uint32_t)(run.flags | QW_TIFF_STREAM_STATS_INPUT_EXACT);
    }
    if (temp_used) {
        run.index_bytes = session->index_bytes;
        run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
    }
    ts_stats_fill(out_stats, &run);
    if (out_stats) {
        out_stats->page_index = options ? options->page_index : 0u;
        out_stats->sampling = options ? options->sampling : 0u;
        out_stats->flags = (uint32_t)(run.flags |
                                      QW_TIFF_STREAM_STATS_INPUT_EXACT);
        if (run.fallback) out_stats->path = 0u;
    }
    if (temp_used) ts_page_release(&temp_page);
    return status;
}

/* ------------------------------------------ positional page access -------- */

static void ts_ctx_from_reader(TsCtx *ctx, QwTiffReader *reader)
{
    ts_ctx_init(ctx, reader->read_at, reader->context, reader->size, NULL,
                NULL);
}

static int ts_reader_valid(QwTiffReader *reader)
{
    return reader && reader->read_at &&
           (reader->struct_size == 0u ||
            reader->struct_size == sizeof(QwTiffReader));
}

QwStatus qwtiff_page_count_from(QwTiffReader *reader, size_t *out_count)
{
    TsCtx ctx;
    TsHeader header;
    uint32_t count = 0u;
    QwStatus status;
    if (out_count) *out_count = 0u;
    if (!out_count || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_from_reader(&ctx, reader);
    status = ts_parse_header(&ctx, &header);
    if (status == QW_STATUS_OK) {
        status = ts_walk_count(&ctx, &header, &count);
    }
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    if (status == QW_STATUS_OK) *out_count = (size_t)count;
    return status;
}

QwStatus qwtiff_page_info_from(QwTiffReader *reader, size_t page_index,
                               QwTiffPageInfo *out_info)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    TsTagCtx tag_ctx;
    QwTiffTagSource source;
    QwTiffDirectoryMeta meta;
    uint32_t count = 0u;
    QwStatus status;
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!out_info || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_from_reader(&ctx, reader);
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) goto done;
    status = ts_walk_count(&ctx, &header, &count);
    if (status != QW_STATUS_OK) goto done;
    if (page_index >= (size_t)count) {
        status = QW_STATUS_ERR_INVALID_ARGUMENT;
        goto done;
    }
    status = ts_scan_page(&ctx, &header, (uint32_t)page_index, &dir);
    if (status != QW_STATUS_OK) goto done;
    tag_ctx.ctx = &ctx;
    tag_ctx.dir = &dir;
    tag_ctx.big_endian = header.big_endian;
    source.context = &tag_ctx;
    source.find = ts_source_find;
    source.item = ts_source_item;
    meta.ifd_offset = dir.offset;
    meta.entry_count = dir.entry_count;
    meta.next_ifd = dir.next_ifd;
    meta.big_tiff = header.big_tiff;
    meta.big_endian = header.big_endian;
    if (!tiff_read_raw_page_info_from(&source, &meta, out_info)) {
        status = QW_STATUS_ERR_FORMAT;
    }
done:
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    return status;
}

QwStatus qwtiff_decode_page_from(QwTiffReader *reader, size_t page_index,
                                 QwTiffImage *out_image)
{
    TsCtx ctx;
    uint8_t *buffer;
    uint64_t total;
    QwStatus status;
    if (out_image) memset(out_image, 0, sizeof(*out_image));
    if (!out_image || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (!reader->size || reader->size > SIZE_MAX) {
        return QW_STATUS_ERR_FORMAT;
    }
    total = reader->size;
    buffer = (uint8_t *)malloc((size_t)total);
    if (!buffer) return QW_STATUS_ERR_OUT_OF_MEMORY;
    ts_ctx_from_reader(&ctx, reader);
    status = ts_read(&ctx, 0u, buffer, (size_t)total);
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    if (status != QW_STATUS_OK) {
        free(buffer);
        return status;
    }
    status = qwtiff_decode_page(buffer, (size_t)total, page_index, out_image);
    free(buffer);
    return status;
}
