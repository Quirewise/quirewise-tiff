/* TIFF / BigTIFF writer: single-page and multi-page encoding.
 *
 * The historical Image writer (image_encode.c image_encode_tiff) emitted one
 * little-endian baseline strip of 8-bit gray or RGB, Deflate-compressed when
 * that shrank the strip. Its default behaviour is preserved by the "auto"
 * compression mode here. This module adds real multi-page output, BigTIFF,
 * big-endian stores, 16-bit integer samples, strips and tiles, horizontal
 * predictor, orientation tags, PackBits, LZW and CCITT Group 3/4 encoding.
 *
 * Layout strategy: every page's encoded blocks are emitted first, followed by
 * its out-of-line arrays and its IFD. The IFD chain links directories in input
 * order. All offsets are computed before the directory is written, so no
 * second pass over the data is needed. */

#include "tiff_internal.h"

#include "quirewise/ccitt/ccitt.h"
#include "quirewise/deflate/deflate.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define QW_TIFF_MAX_BLOCKS ((uint32_t)1000000u)

/* ------------------------------------------------------------ byte buffer --- */

typedef struct TiffBuf {
    uint8_t *data;
    size_t size;
    size_t capacity;
    int failed;
} TiffBuf;

static void tiff_buf_reserve(TiffBuf *buf, size_t extra)
{
    size_t needed;
    size_t capacity;
    uint8_t *grown;
    if (buf->failed) return;
    if (extra > SIZE_MAX - buf->size) {
        buf->failed = 1;
        return;
    }
    needed = buf->size + extra;
    if (needed <= buf->capacity) return;
    capacity = buf->capacity ? buf->capacity : 256u;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2u) {
            capacity = needed;
            break;
        }
        capacity *= 2u;
    }
    grown = (uint8_t *)realloc(buf->data, capacity);
    if (!grown) {
        buf->failed = 1;
        return;
    }
    buf->data = grown;
    buf->capacity = capacity;
}

static void tiff_buf_put(TiffBuf *buf, const void *data, size_t size)
{
    if (size == 0u) return;
    tiff_buf_reserve(buf, size);
    if (buf->failed) return;
    memcpy(buf->data + buf->size, data, size);
    buf->size += size;
}

static void tiff_buf_zero(TiffBuf *buf, size_t size)
{
    if (size == 0u) return;
    tiff_buf_reserve(buf, size);
    if (buf->failed) return;
    memset(buf->data + buf->size, 0, size);
    buf->size += size;
}

static void tiff_put_u16(uint8_t *p, uint16_t value, int big_endian)
{
    if (big_endian) {
        p[0] = (uint8_t)(value >> 8);
        p[1] = (uint8_t)value;
    } else {
        p[0] = (uint8_t)value;
        p[1] = (uint8_t)(value >> 8);
    }
}

static void tiff_put_u32(uint8_t *p, uint32_t value, int big_endian)
{
    if (big_endian) {
        p[0] = (uint8_t)(value >> 24);
        p[1] = (uint8_t)(value >> 16);
        p[2] = (uint8_t)(value >> 8);
        p[3] = (uint8_t)value;
    } else {
        p[0] = (uint8_t)value;
        p[1] = (uint8_t)(value >> 8);
        p[2] = (uint8_t)(value >> 16);
        p[3] = (uint8_t)(value >> 24);
    }
}

static void tiff_put_u64(uint8_t *p, uint64_t value, int big_endian)
{
    int i;
    if (big_endian) {
        for (i = 0; i < 8; ++i) {
            p[i] = (uint8_t)(value >> (8 * (7 - i)));
        }
    } else {
        for (i = 0; i < 8; ++i) {
            p[i] = (uint8_t)(value >> (8 * i));
        }
    }
}

static void tiff_buf_u16(TiffBuf *buf, uint16_t value, int big_endian)
{
    uint8_t bytes[2];
    tiff_put_u16(bytes, value, big_endian);
    tiff_buf_put(buf, bytes, sizeof(bytes));
}

static void tiff_buf_u32(TiffBuf *buf, uint32_t value, int big_endian)
{
    uint8_t bytes[4];
    tiff_put_u32(bytes, value, big_endian);
    tiff_buf_put(buf, bytes, sizeof(bytes));
}

static void tiff_buf_u64(TiffBuf *buf, uint64_t value, int big_endian)
{
    uint8_t bytes[8];
    tiff_put_u64(bytes, value, big_endian);
    tiff_buf_put(buf, bytes, sizeof(bytes));
}

static void tiff_buf_align2(TiffBuf *buf)
{
    if (buf->size & 1u) tiff_buf_zero(buf, 1u);
}

/* ------------------------------------------------------------- bit writer --- */

typedef struct TiffBitWriter {
    TiffBuf *buf;
    uint32_t acc;
    unsigned bits;
} TiffBitWriter;

static void tiff_bw_put(TiffBitWriter *writer, uint32_t value, unsigned count)
{
    unsigned i;
    for (i = 0u; i < count; ++i) {
        writer->acc = (writer->acc << 1) |
                      ((value >> (count - 1u - i)) & 1u);
        writer->bits++;
        if (writer->bits == 8u) {
            uint8_t byte = (uint8_t)writer->acc;
            tiff_buf_put(writer->buf, &byte, 1u);
            writer->acc = 0u;
            writer->bits = 0u;
        }
    }
}

static void tiff_bw_put_bytes(TiffBitWriter *writer, const uint8_t *data,
                              size_t size)
{
    size_t i;
    for (i = 0u; i < size; ++i) {
        tiff_bw_put(writer, data[i], 8u);
    }
}

static void tiff_bw_align(TiffBitWriter *writer)
{
    if (writer->bits) tiff_bw_put(writer, 0u, 8u - writer->bits);
}

static void tiff_bw_flush(TiffBitWriter *writer)
{
    if (writer->bits) {
        uint8_t byte = (uint8_t)(writer->acc << (8u - writer->bits));
        tiff_buf_put(writer->buf, &byte, 1u);
        writer->acc = 0u;
        writer->bits = 0u;
    }
}

/* ----------------------------------------------------------- LZW encoder --- */

#define QW_TIFF_LZW_HASH_SIZE 8192u

static void tiff_lzw_emit(TiffBuf *out, uint32_t *acc, unsigned *bits,
                          unsigned code, unsigned width)
{
    *acc = (*acc << width) | (uint32_t)code;
    *bits += width;
    while (*bits >= 8u) {
        uint8_t byte;
        *bits -= 8u;
        byte = (uint8_t)((*acc >> *bits) & 0xFFu);
        tiff_buf_put(out, &byte, 1u);
    }
}

static int tiff_lzw_find(const int32_t *hash, const uint16_t *prefix,
                         const uint8_t *suffix, unsigned left,
                         unsigned right)
{
    unsigned key = (left << 8) | right;
    unsigned index = (key * 2654435761u) >> 19;
    for (;;) {
        int32_t code = hash[index];
        if (code < 0) return -1;
        if (prefix[code] == left && suffix[code] == right) return code;
        index = (index + 1u) & (QW_TIFF_LZW_HASH_SIZE - 1u);
    }
}

/*
 * TIFF LZW: MSB-first codes, Clear 256, EOI 257, first free code 258, width
 * 9..12, "early change" width transitions matching the decoder in
 * tiff_decode.c. When the 4096-entry table fills, a Clear code is emitted and
 * the dictionary is reset.
 */
static QwStatus tiff_lzw_compress(const uint8_t *source, size_t size,
                                  uint8_t **out_data, size_t *out_size)
{
    TiffBuf out;
    int32_t *hash = NULL;
    uint16_t *prefix = NULL;
    uint8_t *suffix = NULL;
    uint32_t acc = 0u;
    unsigned bits = 0u;
    unsigned width = 9u;
    unsigned next = 258u;
    int current;
    size_t i;
    QwStatus status = QW_STATUS_OK;

    memset(&out, 0, sizeof(out));
    *out_data = NULL;
    *out_size = 0u;
    if (!source || size == 0u) return QW_STATUS_ERR_INVALID_ARGUMENT;
    hash = (int32_t *)malloc(QW_TIFF_LZW_HASH_SIZE * sizeof(*hash));
    prefix = (uint16_t *)malloc(4096u * sizeof(*prefix));
    suffix = (uint8_t *)malloc(4096u * sizeof(*suffix));
    if (!hash || !prefix || !suffix) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }
    memset(hash, 0xFF, QW_TIFF_LZW_HASH_SIZE * sizeof(*hash));
    tiff_lzw_emit(&out, &acc, &bits, 256u, width);

    current = source[0];
    for (i = 1u; i < size; ++i) {
        int symbol = source[i];
        int code = tiff_lzw_find(hash, prefix, suffix, (unsigned)current,
                                 (unsigned)symbol);
        if (code >= 0) {
            current = code;
            continue;
        }
        tiff_lzw_emit(&out, &acc, &bits, (unsigned)current, width);
        if (next < 4096u) {
            unsigned key = ((unsigned)current << 8) | (unsigned)symbol;
            unsigned index = (key * 2654435761u) >> 19;
            while (hash[index] >= 0) {
                index = (index + 1u) & (QW_TIFF_LZW_HASH_SIZE - 1u);
            }
            prefix[next] = (uint16_t)current;
            suffix[next] = (uint8_t)symbol;
            hash[index] = (int32_t)next;
            next++;
            if (width < 12u && next == (1u << width)) ++width;
            if (next == 4096u) {
                tiff_lzw_emit(&out, &acc, &bits, 256u, width);
                memset(hash, 0xFF, QW_TIFF_LZW_HASH_SIZE * sizeof(*hash));
                next = 258u;
                width = 9u;
            }
        }
        current = symbol;
    }
    tiff_lzw_emit(&out, &acc, &bits, (unsigned)current, width);
    if (width < 12u && next == ((1u << width) - 1u)) ++width;
    tiff_lzw_emit(&out, &acc, &bits, 257u, width);
    if (bits) {
        uint8_t byte = (uint8_t)((acc & 0xFFu) << (8u - bits));
        tiff_buf_put(&out, &byte, 1u);
    }
    if (out.failed) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }
    *out_data = out.data;
    *out_size = out.size;
    out.data = NULL;
done:
    free(out.data);
    free(hash);
    free(prefix);
    free(suffix);
    return status;
}

/* ------------------------------------------------------- PackBits encoder --- */

static void tiff_packbits_row(TiffBuf *out, const uint8_t *row, size_t size)
{
    size_t i = 0u;
    while (i < size) {
        size_t run = 1u;
        while (i + run < size && row[i + run] == row[i] && run < 128u) {
            run++;
        }
        if (run >= 3u) {
            uint8_t header = (uint8_t)(int8_t)(-(int)run + 1);
            tiff_buf_put(out, &header, 1u);
            tiff_buf_put(out, row + i, 1u);
            i += run;
        } else {
            size_t start = i;
            size_t literal = 0u;
            while (i < size && literal < 128u) {
                size_t r = 1u;
                while (i + r < size && row[i + r] == row[i] && r < 128u) {
                    r++;
                }
                if (r >= 3u) break;
                i++;
                literal++;
            }
            {
                uint8_t header = (uint8_t)(literal - 1u);
                tiff_buf_put(out, &header, 1u);
                tiff_buf_put(out, row + start, literal);
            }
        }
    }
}

/* -------------------------------------------------------------- predictor --- */

static void tiff_apply_predictor2(uint8_t *block, size_t row_bytes,
                                  uint32_t rows, uint16_t samples,
                                  uint16_t bits, int big_endian)
{
    uint32_t y;
    for (y = 0u; y < rows; ++y) {
        uint8_t *row = block + (size_t)y * row_bytes;
        size_t sample_count = row_bytes / (bits == 16u ? 2u : 1u);
        size_t i;
        /* In-place forward differencing must run right-to-left so that the
         * previous sample is still the original value. */
        for (i = sample_count; i-- > samples;) {
            if (bits == 8u) {
                row[i] = (uint8_t)(row[i] - row[i - samples]);
            } else {
                size_t pos = i * 2u;
                size_t prev = (i - samples) * 2u;
                uint16_t current = big_endian
                    ? (uint16_t)(((uint16_t)row[pos] << 8) | row[pos + 1u])
                    : (uint16_t)(((uint16_t)row[pos + 1u] << 8) | row[pos]);
                uint16_t previous = big_endian
                    ? (uint16_t)(((uint16_t)row[prev] << 8) | row[prev + 1u])
                    : (uint16_t)(((uint16_t)row[prev + 1u] << 8) | row[prev]);
                uint16_t difference = (uint16_t)(current - previous);
                if (big_endian) {
                    row[pos] = (uint8_t)(difference >> 8);
                    row[pos + 1u] = (uint8_t)difference;
                } else {
                    row[pos] = (uint8_t)difference;
                    row[pos + 1u] = (uint8_t)(difference >> 8);
                }
            }
        }
    }
}

/* --------------------------------------------------------------- planning --- */

typedef struct TiffBlockPlan {
    int tiled;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
    uint16_t bits;
    uint32_t tile_width;
    uint32_t tile_length;
    uint32_t across;
    uint32_t down;
    uint32_t rows_per_strip;
    uint32_t block_count;
    size_t row_bytes;
    size_t tile_row_bytes;
} TiffBlockPlan;

typedef struct TiffEncodedPage {
    const QwTiffImage *image;
    uint32_t width;
    uint32_t height;
    uint32_t channels;
    uint16_t bits;
    uint16_t compression;
    uint16_t photometric;
    uint16_t orientation;
    uint16_t predictor;
    uint8_t tiled;
    uint32_t tile_width;
    uint32_t tile_length;
    uint32_t rows_per_strip;
    uint32_t block_count;
    uint8_t **blocks;
    size_t *block_sizes;
    uint64_t *block_offsets;
} TiffEncodedPage;

static void tiff_free_encoded_page(TiffEncodedPage *page)
{
    uint32_t i;
    if (page->blocks) {
        for (i = 0u; i < page->block_count; ++i) free(page->blocks[i]);
    }
    free(page->blocks);
    free(page->block_sizes);
    free(page->block_offsets);
    page->blocks = NULL;
    page->block_sizes = NULL;
    page->block_offsets = NULL;
    page->block_count = 0u;
}

static QwStatus tiff_plan_blocks(const QwTiffImage *image,
                                 const QwTiffEncodeOptions *options,
                                 uint32_t channels, uint16_t bits,
                                 TiffBlockPlan *plan)
{
    size_t bytes_per_pixel = (size_t)channels * (bits / 8u);
    memset(plan, 0, sizeof(*plan));
    plan->width = image->width;
    plan->height = image->height;
    plan->channels = channels;
    plan->bits = bits;
    if (image->width > SIZE_MAX / bytes_per_pixel) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    plan->row_bytes = (size_t)image->width * bytes_per_pixel;
    if (options->tile_width > 0u) {
        size_t across;
        size_t down;
        if (options->tile_width > SIZE_MAX / bytes_per_pixel) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        plan->tiled = 1;
        plan->tile_width = options->tile_width;
        plan->tile_length = options->tile_length;
        plan->tile_row_bytes =
            (size_t)options->tile_width * bytes_per_pixel;
        across = ((size_t)image->width + options->tile_width - 1u) /
                 options->tile_width;
        down = ((size_t)image->height + options->tile_length - 1u) /
               options->tile_length;
        if (down && across > SIZE_MAX / down) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        if (across * down > QW_TIFF_MAX_BLOCKS) {
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        plan->across = (uint32_t)across;
        plan->down = (uint32_t)down;
        plan->block_count = (uint32_t)(across * down);
        return QW_STATUS_OK;
    }
    plan->rows_per_strip = options->rows_per_strip;
    if (plan->rows_per_strip == 0u ||
        plan->rows_per_strip > image->height) {
        plan->rows_per_strip = image->height;
    }
    plan->block_count =
        (image->height - 1u) / plan->rows_per_strip + 1u;
    return QW_STATUS_OK;
}

static uint32_t tiff_block_rows(const TiffBlockPlan *plan, uint32_t index)
{
    if (plan->tiled) return plan->tile_length;
    {
        uint32_t first = index * plan->rows_per_strip;
        uint32_t rows = plan->height - first;
        return rows > plan->rows_per_strip ? plan->rows_per_strip : rows;
    }
}

/* Builds the uncompressed sample bytes for one block in file byte order. */
static QwStatus tiff_build_raw_block(const QwTiffImage *image,
                                     const TiffBlockPlan *plan,
                                     uint32_t block_index, int big_endian,
                                     uint8_t **out, size_t *out_size)
{
    uint32_t block_w;
    uint32_t block_rows;
    uint32_t origin_x = 0u;
    uint32_t origin_y = 0u;
    size_t row_bytes;
    size_t total;
    uint8_t *raw;
    uint32_t y;

    if (plan->tiled) {
        uint32_t ty = block_index / plan->across;
        uint32_t tx = block_index % plan->across;
        block_w = plan->tile_width;
        block_rows = plan->tile_length;
        origin_x = tx * plan->tile_width;
        origin_y = ty * plan->tile_length;
        row_bytes = plan->tile_row_bytes;
    } else {
        block_w = plan->width;
        block_rows = tiff_block_rows(plan, block_index);
        origin_y = block_index * plan->rows_per_strip;
        row_bytes = plan->row_bytes;
    }
    if (block_rows && row_bytes > SIZE_MAX / block_rows) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    total = row_bytes * block_rows;
    raw = (uint8_t *)calloc(total ? total : 1u, 1u);
    if (!raw) return QW_STATUS_ERR_OUT_OF_MEMORY;

    if (plan->bits == 8u) {
        size_t pixel_bytes = plan->channels;
        for (y = 0u; y < block_rows; ++y) {
            uint32_t src_y = origin_y + y;
            uint32_t copy_width;
            uint8_t *dest = raw + (size_t)y * row_bytes;
            const uint8_t *source;
            if (src_y >= plan->height) break;
            source = image->pixels +
                     ((size_t)src_y * plan->width + origin_x) * pixel_bytes;
            copy_width = plan->width - origin_x;
            if (copy_width > block_w) copy_width = block_w;
            memcpy(dest, source, (size_t)copy_width * pixel_bytes);
        }
    } else {
        const uint16_t *source16 = (const uint16_t *)(const void *)image->pixels;
        uint32_t x;
        uint32_t c;
        for (y = 0u; y < block_rows; ++y) {
            uint32_t src_y = origin_y + y;
            uint32_t copy_width;
            uint8_t *dest = raw + (size_t)y * row_bytes;
            if (src_y >= plan->height) break;
            copy_width = plan->width - origin_x;
            if (copy_width > block_w) copy_width = block_w;
            for (x = 0u; x < copy_width; ++x) {
                size_t src_base =
                    ((size_t)src_y * plan->width + origin_x + x) *
                    plan->channels;
                size_t dst_base = (size_t)x * plan->channels * 2u;
                for (c = 0u; c < plan->channels; ++c) {
                    tiff_put_u16(dest + dst_base + (size_t)c * 2u,
                                 source16[src_base + c], big_endian);
                }
            }
        }
    }
    *out = raw;
    *out_size = total;
    return QW_STATUS_OK;
}

/*
 * Packs a bilevel block for CCITT. Bits are MSB-first, 1 = white (matching
 * PhotometricInterpretation BlackIsZero semantics used by the reader and
 * libtiff), 0 = black. Samples below 128 become black; pixels outside the
 * image in a padded tile are white.
 */
static QwStatus tiff_build_bilevel_block(const QwTiffImage *image,
                                         const TiffBlockPlan *plan,
                                         uint32_t block_index, uint8_t **out,
                                         size_t *out_size, uint32_t *out_width,
                                         uint32_t *out_rows)
{
    uint32_t block_w;
    uint32_t block_rows;
    uint32_t origin_x = 0u;
    uint32_t origin_y = 0u;
    size_t stride;
    uint8_t *bits;
    uint32_t y;

    if (plan->tiled) {
        uint32_t ty = block_index / plan->across;
        uint32_t tx = block_index % plan->across;
        block_w = plan->tile_width;
        block_rows = plan->tile_length;
        origin_x = tx * plan->tile_width;
        origin_y = ty * plan->tile_length;
    } else {
        block_w = plan->width;
        block_rows = tiff_block_rows(plan, block_index);
        origin_y = block_index * plan->rows_per_strip;
    }
    stride = ((size_t)block_w + 7u) / 8u;
    if (block_rows && stride > SIZE_MAX / block_rows) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    bits = (uint8_t *)malloc(stride * block_rows);
    if (!bits) return QW_STATUS_ERR_OUT_OF_MEMORY;
    memset(bits, 0xFF, stride * block_rows); /* white background/fill */
    for (y = 0u; y < block_rows; ++y) {
        uint32_t src_y = origin_y + y;
        uint32_t x;
        if (src_y >= plan->height) break;
        for (x = 0u; x < block_w; ++x) {
            uint32_t src_x = origin_x + x;
            uint8_t sample;
            if (src_x >= plan->width) break;
            sample = image->pixels[(size_t)src_y * plan->width + src_x];
            if (sample < 128u) {
                bits[(size_t)y * stride + (x >> 3)] &=
                    (uint8_t)~(0x80u >> (x & 7u));
            }
        }
    }
    *out = bits;
    *out_size = stride * block_rows;
    *out_width = block_w;
    *out_rows = block_rows;
    return QW_STATUS_OK;
}

static QwStatus tiff_g3_1d_encode(const uint8_t *bits, uint32_t width,
                                  uint32_t rows, uint8_t **out,
                                  size_t *out_size)
{
    TiffBuf buf;
    TiffBitWriter writer;
    size_t stride = ((size_t)width + 7u) / 8u;
    size_t row_capacity = qwccitt_g3_1d_bound(width, 1u);
    uint8_t *row_encoded;
    uint32_t y;

    memset(&buf, 0, sizeof(buf));
    *out = NULL;
    *out_size = 0u;
    if (row_capacity == 0u) return QW_STATUS_ERR_RESOURCE_LIMIT;
    row_encoded = (uint8_t *)malloc(row_capacity);
    if (!row_encoded) return QW_STATUS_ERR_OUT_OF_MEMORY;
    writer.buf = &buf;
    writer.acc = 0u;
    writer.bits = 0u;
    for (y = 0u; y < rows; ++y) {
        size_t encoded_size = 0u;
        /* EOL (000000000001) starts on a byte boundary: T4Options bit 2. */
        tiff_bw_align(&writer);
        tiff_bw_put(&writer, 1u, 12u);
        if (qwccitt_g3_1d_encode(bits + (size_t)y * stride, stride, width, 1u,
                                 row_encoded, row_capacity,
                                 &encoded_size) != QW_STATUS_OK) {
            free(row_encoded);
            free(buf.data);
            return QW_STATUS_ERR_DECODE;
        }
        tiff_bw_put_bytes(&writer, row_encoded, encoded_size);
    }
    tiff_bw_flush(&writer);
    free(row_encoded);
    if (buf.failed) {
        free(buf.data);
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    *out = buf.data;
    *out_size = buf.size;
    return QW_STATUS_OK;
}

/* Applies predictor (when requested) and compression to one raw block. */
static QwStatus tiff_compress_block(const uint8_t *raw, size_t raw_size,
                                    size_t row_bytes, uint32_t rows,
                                    uint16_t channels, uint16_t bits,
                                    const QwTiffEncodeOptions *options,
                                    uint16_t compression, int big_endian,
                                    uint8_t **out, size_t *out_size)
{
    uint8_t *working = NULL;
    const uint8_t *source = raw;
    QwStatus status = QW_STATUS_OK;

    *out = NULL;
    *out_size = 0u;
    if (options->predictor == 2u && compression != QW_TIFF_COMPRESSION_NONE &&
        compression != QW_TIFF_COMPRESSION_PACKBITS) {
        working = (uint8_t *)malloc(raw_size ? raw_size : 1u);
        if (!working) return QW_STATUS_ERR_OUT_OF_MEMORY;
        memcpy(working, raw, raw_size);
        tiff_apply_predictor2(working, row_bytes, rows, channels, bits,
                              big_endian);
        source = working;
    }
    if (compression == QW_TIFF_COMPRESSION_NONE) {
        working = (uint8_t *)malloc(raw_size ? raw_size : 1u);
        if (!working) {
            free(working);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        memcpy(working, raw, raw_size);
        *out = working;
        *out_size = raw_size;
        return QW_STATUS_OK;
    }
    if (compression == QW_TIFF_COMPRESSION_PACKBITS) {
        TiffBuf packed;
        uint32_t y;
        memset(&packed, 0, sizeof(packed));
        for (y = 0u; y < rows; ++y) {
            tiff_packbits_row(&packed, raw + (size_t)y * row_bytes, row_bytes);
        }
        free(working);
        if (packed.failed) {
            free(packed.data);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        *out = packed.data;
        *out_size = packed.size;
        return QW_STATUS_OK;
    }
    if (compression == QW_TIFF_COMPRESSION_DEFLATE) {
        size_t bound = qwdeflate_zlib_bound(raw_size);
        uint8_t *compressed;
        size_t produced = 0u;
        if (bound == SIZE_MAX) {
            free(working);
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        compressed = (uint8_t *)malloc(bound ? bound : 1u);
        if (!compressed) {
            free(working);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        if (qwdeflate_deflate_zlib(source, raw_size, compressed, bound,
                                   &produced) != QW_STATUS_OK) {
            free(working);
            free(compressed);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        free(working);
        *out = compressed;
        *out_size = produced;
        return QW_STATUS_OK;
    }
    if (compression == QW_TIFF_COMPRESSION_LZW) {
        status = tiff_lzw_compress(source, raw_size, out, out_size);
        free(working);
        return status;
    }
    free(working);
    return QW_STATUS_ERR_UNSUPPORTED;
}

static QwStatus tiff_build_page_blocks(const QwTiffImage *image,
                                       const TiffBlockPlan *plan,
                                       const QwTiffEncodeOptions *options,
                                       uint16_t compression,
                                       TiffEncodedPage *page)
{
    uint32_t index;
    int big_endian = options->big_endian ? 1 : 0;
    page->block_count = plan->block_count;
    page->blocks = (uint8_t **)calloc(plan->block_count, sizeof(*page->blocks));
    page->block_sizes =
        (size_t *)calloc(plan->block_count, sizeof(*page->block_sizes));
    page->block_offsets =
        (uint64_t *)calloc(plan->block_count, sizeof(*page->block_offsets));
    if (!page->blocks || !page->block_sizes || !page->block_offsets) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    for (index = 0u; index < plan->block_count; ++index) {
        QwStatus status;
        if (compression == QW_TIFF_COMPRESSION_CCITT_G3 ||
            compression == QW_TIFF_COMPRESSION_CCITT_G4) {
            uint8_t *bits = NULL;
            size_t bits_size = 0u;
            uint32_t block_w = 0u;
            uint32_t block_rows = 0u;
            status = tiff_build_bilevel_block(image, plan, index, &bits,
                                              &bits_size, &block_w,
                                              &block_rows);
            if (status != QW_STATUS_OK) return status;
            if (compression == QW_TIFF_COMPRESSION_CCITT_G4) {
                size_t bound = qwccitt_g4_bound(block_w, block_rows);
                size_t produced = 0u;
                uint8_t *encoded;
                if (bound == 0u) {
                    free(bits);
                    return QW_STATUS_ERR_RESOURCE_LIMIT;
                }
                encoded = (uint8_t *)malloc(bound);
                if (!encoded) {
                    free(bits);
                    return QW_STATUS_ERR_OUT_OF_MEMORY;
                }
                if (qwccitt_g4_encode(bits, bits_size, block_w, block_rows,
                                      encoded, bound,
                                      &produced) != QW_STATUS_OK) {
                    free(bits);
                    free(encoded);
                    return QW_STATUS_ERR_DECODE;
                }
                free(bits);
                page->blocks[index] = encoded;
                page->block_sizes[index] = produced;
            } else if (options->g3_two_dimensional) {
                size_t bound = qwccitt_g3_2d_bound(block_w, block_rows);
                size_t produced = 0u;
                uint8_t *encoded;
                if (bound == 0u) {
                    free(bits);
                    return QW_STATUS_ERR_RESOURCE_LIMIT;
                }
                encoded = (uint8_t *)malloc(bound);
                if (!encoded) {
                    free(bits);
                    return QW_STATUS_ERR_OUT_OF_MEMORY;
                }
                if (qwccitt_g3_2d_encode(bits, bits_size, block_w, block_rows,
                                         encoded, bound,
                                         &produced) != QW_STATUS_OK) {
                    free(bits);
                    free(encoded);
                    return QW_STATUS_ERR_DECODE;
                }
                free(bits);
                page->blocks[index] = encoded;
                page->block_sizes[index] = produced;
            } else {
                uint8_t *encoded = NULL;
                size_t produced = 0u;
                status = tiff_g3_1d_encode(bits, block_w, block_rows, &encoded,
                                           &produced);
                free(bits);
                if (status != QW_STATUS_OK) return status;
                page->blocks[index] = encoded;
                page->block_sizes[index] = produced;
            }
        } else {
            uint8_t *raw = NULL;
            size_t raw_size = 0u;
            uint32_t rows;
            size_t row_bytes;
            status = tiff_build_raw_block(image, plan, index, big_endian,
                                          &raw, &raw_size);
            if (status != QW_STATUS_OK) return status;
            if (plan->tiled) {
                rows = plan->tile_length;
                row_bytes = plan->tile_row_bytes;
            } else {
                rows = tiff_block_rows(plan, index);
                row_bytes = plan->row_bytes;
            }
            status = tiff_compress_block(raw, raw_size, row_bytes, rows,
                                         (uint16_t)plan->channels, plan->bits,
                                         options, compression, big_endian,
                                         &page->blocks[index],
                                         &page->block_sizes[index]);
            free(raw);
            if (status != QW_STATUS_OK) return status;
        }
    }
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------ IFD writer --- */

#define QW_TIFF_MAX_ENTRIES 24u

typedef struct TiffEntry {
    uint16_t tag;
    uint16_t type;
    uint64_t count;
    int inline_value;
    uint8_t inline_bytes[8];
    uint64_t offset;
} TiffEntry;

static int tiff_entry_item_size(uint16_t type)
{
    if (type == 3u) return 2;
    if (type == 4u) return 4;
    if (type == 16u) return 8;
    return 0;
}

static void tiff_entry_scalar(TiffEntry *entry, uint16_t tag, uint16_t type,
                              uint64_t value, int big_endian, int big_tiff)
{
    size_t slot = big_tiff ? 8u : 4u;
    uint8_t raw[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int item = tiff_entry_item_size(type);
    memset(entry, 0, sizeof(*entry));
    entry->tag = tag;
    entry->type = type;
    entry->count = 1u;
    entry->inline_value = 1;
    if (item == 2) {
        tiff_put_u16(raw, (uint16_t)value, big_endian);
    } else if (item == 4) {
        tiff_put_u32(raw, (uint32_t)value, big_endian);
    } else {
        tiff_put_u64(raw, value, big_endian);
    }
    memcpy(entry->inline_bytes, raw, slot);
}

static QwStatus tiff_entry_array(TiffBuf *buf, TiffEntry *entry, uint16_t tag,
                                 uint16_t type, const uint64_t *values,
                                 size_t count, int big_endian, int big_tiff)
{
    int item = tiff_entry_item_size(type);
    size_t total;
    size_t slot = big_tiff ? 8u : 4u;
    size_t i;
    if (item == 0 || count == 0u || count > SIZE_MAX / (size_t)item) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    total = count * (size_t)item;
    memset(entry, 0, sizeof(*entry));
    entry->tag = tag;
    entry->type = type;
    entry->count = count;
    if (total <= slot) {
        uint8_t raw[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        for (i = 0u; i < count; ++i) {
            size_t position = i * (size_t)item;
            if (position + (size_t)item > sizeof(raw)) {
                return QW_STATUS_ERR_RESOURCE_LIMIT;
            }
            if (item == 2) {
                tiff_put_u16(raw + position, (uint16_t)values[i], big_endian);
            } else if (item == 4) {
                tiff_put_u32(raw + position, (uint32_t)values[i], big_endian);
            } else {
                tiff_put_u64(raw + position, values[i], big_endian);
            }
        }
        entry->inline_value = 1;
        memcpy(entry->inline_bytes, raw, slot);
        return QW_STATUS_OK;
    }
    tiff_buf_align2(buf);
    entry->inline_value = 0;
    entry->offset = (uint64_t)buf->size;
    if (!big_tiff && entry->offset > UINT32_MAX) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    for (i = 0u; i < count; ++i) {
        if (item == 2) {
            tiff_buf_u16(buf, (uint16_t)values[i], big_endian);
        } else if (item == 4) {
            tiff_buf_u32(buf, (uint32_t)values[i], big_endian);
        } else {
            tiff_buf_u64(buf, values[i], big_endian);
        }
    }
    if (buf->failed) return QW_STATUS_ERR_OUT_OF_MEMORY;
    return QW_STATUS_OK;
}

/* --------------------------------------------------------- options resolve --- */

static QwStatus tiff_resolve_options(const QwTiffEncodeOptions *input,
                                     QwTiffEncodeOptions *resolved)
{
    qwtiff_encode_options_default(resolved);
    if (input) *resolved = *input;
    if (resolved->reserved0 != 0u || resolved->reserved1 != 0u) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (resolved->big_endian > 1u || resolved->big_tiff > 1u) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (resolved->orientation == 0u) resolved->orientation = 1u;
    if (resolved->orientation > 8u) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if (resolved->predictor == 0u) resolved->predictor = 1u;
    if (resolved->predictor > 3u) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if (resolved->predictor == 3u) return QW_STATUS_ERR_UNSUPPORTED;
    if (resolved->g3_two_dimensional > 1u) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    switch (resolved->compression) {
    case 0u:
    case QW_TIFF_COMPRESSION_NONE:
    case QW_TIFF_COMPRESSION_DEFLATE:
    case QW_TIFF_COMPRESSION_PACKBITS:
    case QW_TIFF_COMPRESSION_LZW:
    case QW_TIFF_COMPRESSION_CCITT_G3:
    case QW_TIFF_COMPRESSION_CCITT_G4:
        break;
    default:
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if ((resolved->tile_width == 0u) != (resolved->tile_length == 0u)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (resolved->tile_width > QW_TIFF_MAX_DIMENSION ||
        resolved->tile_length > QW_TIFF_MAX_DIMENSION ||
        resolved->rows_per_strip > QW_TIFF_MAX_DIMENSION) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    if (resolved->predictor == 2u &&
        resolved->compression != 0u &&
        resolved->compression != QW_TIFF_COMPRESSION_DEFLATE &&
        resolved->compression != QW_TIFF_COMPRESSION_LZW) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    return QW_STATUS_OK;
}

/* ---------------------------------------------------------- page encoding --- */

static QwStatus tiff_build_encoded_page(const QwTiffImage *image,
                                        const QwTiffEncodeOptions *options,
                                        TiffEncodedPage *page)
{
    QwTiffPixelFormat format;
    uint32_t channels;
    uint16_t bits;
    TiffBlockPlan plan;
    uint16_t compression = options->compression;
    QwStatus status;

    memset(page, 0, sizeof(*page));
    if (!image->pixels || image->width == 0u || image->height == 0u ||
        image->channels == 0u) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    format = (QwTiffPixelFormat)image->format;
    switch (format) {
    case QW_TIFF_PIXEL_GRAY8:
        channels = 1u;
        bits = 8u;
        break;
    case QW_TIFF_PIXEL_RGB24:
        channels = 3u;
        bits = 8u;
        break;
    case QW_TIFF_PIXEL_GRAY16:
        channels = 1u;
        bits = 16u;
        break;
    case QW_TIFF_PIXEL_RGB48:
        channels = 3u;
        bits = 16u;
        break;
    default:
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (image->channels != channels) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if (!tiff_dimensions_within_limits(image->width, image->height)) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    page->image = image;
    page->width = image->width;
    page->height = image->height;
    page->channels = channels;
    page->bits = bits;
    page->photometric = (uint16_t)(channels == 1u
                                       ? QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO
                                       : QW_TIFF_PHOTOMETRIC_RGB);
    page->orientation = options->orientation;
    page->predictor = options->predictor;
    page->tiled = (uint8_t)(options->tile_width > 0u);
    page->tile_width = options->tile_width;
    page->tile_length = options->tile_length;

    status = tiff_plan_blocks(image, options, channels, bits, &plan);
    if (status != QW_STATUS_OK) return status;

    if (compression == QW_TIFF_COMPRESSION_CCITT_G3 ||
        compression == QW_TIFF_COMPRESSION_CCITT_G4) {
        if (bits != 8u || channels != 1u) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        if (page->tiled) return QW_STATUS_ERR_UNSUPPORTED;
        /* Bilevel data is stored with BitsPerSample = 1 even though the
         * caller supplies 8-bit GRAY8 samples. */
        page->bits = 1u;
    }

    if (compression == 0u) {
        if (options->predictor == 2u) {
            compression = QW_TIFF_COMPRESSION_DEFLATE;
        } else {
            size_t raw_total = plan.tiled
                                   ? (size_t)plan.block_count *
                                         plan.tile_row_bytes * plan.tile_length
                                   : plan.row_bytes * plan.height;
            size_t deflate_total = 0u;
            uint32_t i;
            status = tiff_build_page_blocks(image, &plan, options,
                                            QW_TIFF_COMPRESSION_DEFLATE, page);
            if (status != QW_STATUS_OK) {
                tiff_free_encoded_page(page);
                return status;
            }
            for (i = 0u; i < page->block_count; ++i) {
                if (page->block_sizes[i] > SIZE_MAX - deflate_total) {
                    deflate_total = SIZE_MAX;
                    break;
                }
                deflate_total += page->block_sizes[i];
            }
            if (deflate_total < raw_total) {
                compression = QW_TIFF_COMPRESSION_DEFLATE;
            } else {
                tiff_free_encoded_page(page);
                status = tiff_build_page_blocks(image, &plan, options,
                                                QW_TIFF_COMPRESSION_NONE, page);
                if (status != QW_STATUS_OK) {
                    tiff_free_encoded_page(page);
                    return status;
                }
                compression = QW_TIFF_COMPRESSION_NONE;
            }
        }
    }
    if (!page->blocks) {
        status = tiff_build_page_blocks(image, &plan, options, compression,
                                        page);
        if (status != QW_STATUS_OK) {
            tiff_free_encoded_page(page);
            return status;
        }
    }
    page->compression = compression;
    page->predictor = (uint16_t)(compression == QW_TIFF_COMPRESSION_DEFLATE ||
                                         compression == QW_TIFF_COMPRESSION_LZW
                                     ? options->predictor
                                     : 1u);
    page->rows_per_strip = plan.rows_per_strip;
    page->block_count = plan.block_count;
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------- output pass --- */

static QwStatus tiff_write_file(const TiffEncodedPage *pages,
                                size_t page_count,
                                const QwTiffEncodeOptions *options,
                                uint8_t **out_data, size_t *out_size)
{
    TiffBuf buf;
    int big_endian = options->big_endian ? 1 : 0;
    int big_tiff = options->big_tiff ? 1 : 0;
    uint64_t *ifd_offsets = NULL;
    uint64_t *next_slots = NULL;
    uint64_t header_slot;
    QwStatus status = QW_STATUS_OK;
    size_t p;
    int big = big_tiff;

    memset(&buf, 0, sizeof(buf));
    ifd_offsets = (uint64_t *)calloc(page_count, sizeof(*ifd_offsets));
    next_slots = (uint64_t *)calloc(page_count, sizeof(*next_slots));
    if (!ifd_offsets || !next_slots) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }

    /* Header. */
    {
        uint8_t order[2];
        order[0] = big_endian ? 'M' : 'I';
        order[1] = big_endian ? 'M' : 'I';
        tiff_buf_put(&buf, order, 2u);
        if (big) {
            tiff_buf_u16(&buf, 43u, big_endian);
            tiff_buf_u16(&buf, 8u, big_endian);
            tiff_buf_u16(&buf, 0u, big_endian);
            header_slot = (uint64_t)buf.size;
            tiff_buf_u64(&buf, 0u, big_endian);
        } else {
            tiff_buf_u16(&buf, 42u, big_endian);
            header_slot = (uint64_t)buf.size;
            tiff_buf_u32(&buf, 0u, big_endian);
        }
    }
    for (p = 0u; p < page_count; ++p) {
        const TiffEncodedPage *page = &pages[p];
        TiffEntry entries[QW_TIFF_MAX_ENTRIES];
        size_t entry_count = 0u;
        uint64_t *offsets = NULL;
        uint64_t *counts = NULL;
        uint64_t *bits_values = NULL;
        uint32_t block;
        uint64_t ifd_offset;
        size_t entry;
        uint16_t offset_type = big ? 16u : 4u;

        offsets = (uint64_t *)calloc(page->block_count, sizeof(*offsets));
        counts = (uint64_t *)calloc(page->block_count, sizeof(*counts));
        bits_values = (uint64_t *)calloc(page->channels, sizeof(*bits_values));
        if (!offsets || !counts || !bits_values) {
            free(offsets);
            free(counts);
            free(bits_values);
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto done;
        }
        for (block = 0u; block < page->block_count; ++block) {
            tiff_buf_align2(&buf);
            offsets[block] = (uint64_t)buf.size;
            if (!big && offsets[block] > UINT32_MAX) {
                free(offsets);
                free(counts);
                free(bits_values);
                status = QW_STATUS_ERR_RESOURCE_LIMIT;
                goto done;
            }
            counts[block] = (uint64_t)page->block_sizes[block];
            tiff_buf_put(&buf, page->blocks[block], page->block_sizes[block]);
            if (buf.failed) {
                free(offsets);
                free(counts);
                free(bits_values);
                status = QW_STATUS_ERR_OUT_OF_MEMORY;
                goto done;
            }
        }
        {
            uint16_t c;
            for (c = 0u; c < page->channels; ++c) bits_values[c] = page->bits;
        }

        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_IMAGE_WIDTH, 4u,
                          page->width, big_endian, big);
        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_IMAGE_LENGTH, 4u,
                          page->height, big_endian, big);
        status = tiff_entry_array(&buf, &entries[entry_count++],
                                  TIFF_TAG_BITS_PER_SAMPLE, 3u, bits_values,
                                  page->channels, big_endian, big);
        if (status != QW_STATUS_OK) goto page_fail;
        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_COMPRESSION, 3u,
                          page->compression, big_endian, big);
        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_PHOTOMETRIC, 3u,
                          page->photometric, big_endian, big);
        if (!page->tiled) {
            status = tiff_entry_array(&buf, &entries[entry_count++],
                                      TIFF_TAG_STRIP_OFFSETS, offset_type,
                                      offsets, page->block_count, big_endian,
                                      big);
            if (status != QW_STATUS_OK) goto page_fail;
        }
        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_ORIENTATION, 3u,
                          page->orientation, big_endian, big);
        tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_SAMPLES_PER_PIXEL,
                          3u, page->channels, big_endian, big);
        if (!page->tiled) {
            tiff_entry_scalar(&entries[entry_count++],
                              TIFF_TAG_ROWS_PER_STRIP, 4u,
                              page->rows_per_strip, big_endian, big);
            status = tiff_entry_array(&buf, &entries[entry_count++],
                                      TIFF_TAG_STRIP_BYTE_COUNTS, offset_type,
                                      counts, page->block_count, big_endian,
                                      big);
            if (status != QW_STATUS_OK) goto page_fail;
        }
        tiff_entry_scalar(&entries[entry_count++],
                          TIFF_TAG_PLANAR_CONFIGURATION, 3u, 1u, big_endian,
                          big);
        if (page->compression == QW_TIFF_COMPRESSION_CCITT_G3) {
            tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_T4_OPTIONS,
                              4u,
                              options->g3_two_dimensional ? 1u : 4u,
                              big_endian, big);
        }
        if (page->predictor == 2u) {
            tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_PREDICTOR, 3u,
                              2u, big_endian, big);
        }
        if (page->tiled) {
            tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_TILE_WIDTH,
                              4u, page->tile_width, big_endian, big);
            tiff_entry_scalar(&entries[entry_count++], TIFF_TAG_TILE_LENGTH,
                              4u, page->tile_length, big_endian, big);
            status = tiff_entry_array(&buf, &entries[entry_count++],
                                      TIFF_TAG_TILE_OFFSETS, offset_type,
                                      offsets, page->block_count, big_endian,
                                      big);
            if (status != QW_STATUS_OK) goto page_fail;
            status = tiff_entry_array(&buf, &entries[entry_count++],
                                      TIFF_TAG_TILE_BYTE_COUNTS, offset_type,
                                      counts, page->block_count, big_endian,
                                      big);
            if (status != QW_STATUS_OK) goto page_fail;
        }

        tiff_buf_align2(&buf);
        ifd_offset = (uint64_t)buf.size;
        if (!big && ifd_offset > UINT32_MAX) {
            status = QW_STATUS_ERR_RESOURCE_LIMIT;
            goto page_fail;
        }
        ifd_offsets[p] = ifd_offset;
        if (big) {
            tiff_buf_u64(&buf, (uint64_t)entry_count, big_endian);
        } else {
            tiff_buf_u16(&buf, (uint16_t)entry_count, big_endian);
        }
        for (entry = 0u; entry < entry_count; ++entry) {
            const TiffEntry *item = &entries[entry];
            uint8_t tag_bytes[2];
            uint8_t type_bytes[2];
            tiff_put_u16(tag_bytes, item->tag, big_endian);
            tiff_put_u16(type_bytes, item->type, big_endian);
            tiff_buf_put(&buf, tag_bytes, 2u);
            tiff_buf_put(&buf, type_bytes, 2u);
            if (big) {
                tiff_buf_u64(&buf, item->count, big_endian);
            } else {
                tiff_buf_u32(&buf, (uint32_t)item->count, big_endian);
            }
            if (item->inline_value) {
                tiff_buf_put(&buf, item->inline_bytes, big ? 8u : 4u);
            } else if (big) {
                tiff_buf_u64(&buf, item->offset, big_endian);
            } else {
                tiff_buf_u32(&buf, (uint32_t)item->offset, big_endian);
            }
        }
        next_slots[p] = (uint64_t)buf.size;
        if (big) {
            tiff_buf_u64(&buf, 0u, big_endian);
        } else {
            tiff_buf_u32(&buf, 0u, big_endian);
        }
        if (buf.failed) {
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto page_fail;
        }
        free(offsets);
        free(counts);
        free(bits_values);
        continue;

page_fail:
        free(offsets);
        free(counts);
        free(bits_values);
        if (status == QW_STATUS_OK) status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }

    if (buf.failed) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }
    if (!big && buf.size > UINT32_MAX) {
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto done;
    }
    /* Patch first-IFD pointer and next-IFD links. */
    if (big) {
        tiff_put_u64(buf.data + header_slot, ifd_offsets[0], big_endian);
        for (p = 0u; p < page_count; ++p) {
            uint64_t next = (p + 1u < page_count) ? ifd_offsets[p + 1u] : 0u;
            tiff_put_u64(buf.data + next_slots[p], next, big_endian);
        }
    } else {
        tiff_put_u32(buf.data + header_slot, (uint32_t)ifd_offsets[0],
                     big_endian);
        for (p = 0u; p < page_count; ++p) {
            uint32_t next =
                (p + 1u < page_count) ? (uint32_t)ifd_offsets[p + 1u] : 0u;
            tiff_put_u32(buf.data + next_slots[p], next, big_endian);
        }
    }
    *out_data = buf.data;
    *out_size = buf.size;
    buf.data = NULL;
    status = QW_STATUS_OK;

done:
    free(buf.data);
    free(ifd_offsets);
    free(next_slots);
    return status;
}

QwStatus qwtiff_encode_pages(const QwTiffImage *pages, size_t page_count,
                             const QwTiffEncodeOptions *options,
                             uint8_t **out_data, size_t *out_size)
{
    QwTiffEncodeOptions resolved;
    TiffEncodedPage *encoded = NULL;
    QwStatus status;
    size_t p;

    if (!out_data || !out_size) return QW_STATUS_ERR_INVALID_ARGUMENT;
    *out_data = NULL;
    *out_size = 0u;
    if (!pages || page_count == 0u || page_count > QW_TIFF_MAX_PAGES) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    status = tiff_resolve_options(options, &resolved);
    if (status != QW_STATUS_OK) return status;

    encoded = (TiffEncodedPage *)calloc(page_count, sizeof(*encoded));
    if (!encoded) return QW_STATUS_ERR_OUT_OF_MEMORY;
    for (p = 0u; p < page_count; ++p) {
        status = tiff_build_encoded_page(&pages[p], &resolved, &encoded[p]);
        if (status != QW_STATUS_OK) {
            size_t i;
            for (i = 0u; i <= p; ++i) tiff_free_encoded_page(&encoded[i]);
            free(encoded);
            return status;
        }
    }
    status = tiff_write_file(encoded, page_count, &resolved, out_data,
                             out_size);
    for (p = 0u; p < page_count; ++p) tiff_free_encoded_page(&encoded[p]);
    free(encoded);
    if (status != QW_STATUS_OK) {
        *out_data = NULL;
        *out_size = 0u;
    }
    return status;
}

QwStatus qwtiff_encode_image(const QwTiffImage *image,
                             const QwTiffEncodeOptions *options,
                             uint8_t **out_data, size_t *out_size)
{
    if (!out_data || !out_size) return QW_STATUS_ERR_INVALID_ARGUMENT;
    *out_data = NULL;
    *out_size = 0u;
    if (!image) return QW_STATUS_ERR_INVALID_ARGUMENT;
    return qwtiff_encode_pages(image, 1u, options, out_data, out_size);
}
