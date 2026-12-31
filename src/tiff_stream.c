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
 * Orientation is never applied here.  Coordinates are stored (unrotated).  By
 * default a page whose Orientation tag is 2..8 is refused (UNSUPPORTED,
 * fallback ORIENTATION) so the caller can fall back to an upright whole-page
 * decode; setting QW_TIFF_STREAM_FLAG_STORED_ORIENTATION opts in to decoding
 * the stored pixels of otherwise-supported oriented pages, leaving the
 * rotation/flip to the caller.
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
    int reverse_tie; /* display-space tie floor on an orientation-reversed axis */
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

static int ts_orientation_reverses_x(uint16_t orientation)
{
    return orientation == 2u || orientation == 3u ||
           orientation == 7u || orientation == 8u;
}

static int ts_orientation_reverses_y(uint16_t orientation)
{
    return orientation == 3u || orientation == 4u ||
           orientation == 6u || orientation == 7u;
}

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
        {
            uint64_t numerator =
                ((uint64_t)2u * (uint64_t)scaled + 1u) *
                (uint64_t)axis->src_len;
            uint64_t denominator =
                (uint64_t)2u * (uint64_t)axis->scaled_n;
            value = axis->reverse_tie ? (numerator - 1u) / denominator
                                      : numerator / denominator;
        }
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
                                  int64_t origin, int reverse_tie)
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
    axis->reverse_tie = reverse_tie;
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
        (options->flags & ~(QW_TIFF_STREAM_FLAG_STORED_ORIENTATION |
                            QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL)) != 0u ||
        options->reserved != 0u ||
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

#include "tiff_stream_decode.inc"
