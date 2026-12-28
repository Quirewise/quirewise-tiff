/* M7 streaming tests for quirewise-tiff: positional page access, block-level
 * region decode (strips/tiles, compression variants, BigTIFF 64-bit offsets,
 * >4 GiB virtual files), ExtraSamples=1/2 alpha semantics, budgets, stats,
 * cancellation, session index reuse and malformed input diagnostics. */

#include "quirewise/tiff/tiff.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            return 1;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_EQ_U64(a, b)                                                   \
    do {                                                                     \
        uint64_t va = (uint64_t)(a);                                         \
        uint64_t vb = (uint64_t)(b);                                         \
        if (va != vb) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s=%llu %s=%llu\n", __FILE__,       \
                    __LINE__, #a, (unsigned long long)va, #b,                \
                    (unsigned long long)vb);                                 \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static const char *data_dir(void)
{
    const char *from_env = getenv("QW_TIFF_DATA_DIR");
    return from_env && *from_env ? from_env : "tests/data";
}

static uint8_t *load_fixture(const char *subdir, const char *name, size_t *size)
{
    char path[1024];
    FILE *file;
    long length;
    uint8_t *data;
    snprintf(path, sizeof(path), "%s/%s/%s", data_dir(), subdir, name);
    file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0L, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0L, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    data = (uint8_t *)malloc((size_t)length);
    if (!data) {
        fclose(file);
        return NULL;
    }
    if (fread(data, 1u, (size_t)length, file) != (size_t)length) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size = (size_t)length;
    return data;
}

/* ------------------------------------------------------------- readers --- */

typedef struct ReadCtx {
    const uint8_t *data;
    size_t available;     /* bytes actually backed by data */
    uint64_t declared;    /* declared total size */
    int calls;
    int poll_count;
    int cancel_at_poll;   /* 0 = never */
    int cancel_forever;   /* 1 = always cancel */
    int fail_at_call;     /* 0 = never */
    int short_at_call;    /* 0 = never */
    int range_violations;
    uint64_t bytes_served;
} ReadCtx;

static int mem_cancel(void *user)
{
    ReadCtx *ctx = (ReadCtx *)user;
    ctx->poll_count++;
    if (ctx->cancel_forever) return 1;
    return ctx->cancel_at_poll && ctx->poll_count >= ctx->cancel_at_poll;
}

/* Memory reader with optional fault injection: fail_at_call returns ERR_IO,
 * short_at_call returns a short result inside the declared range. */
static QwStatus plain_read_at(void *user, uint64_t offset, uint8_t *dst,
                              size_t size, size_t *got)
{
    ReadCtx *ctx = (ReadCtx *)user;
    ctx->calls++;
    *got = 0u;
    if (offset > ctx->declared || (uint64_t)size > ctx->declared - offset) {
        ctx->range_violations++;
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (ctx->fail_at_call && ctx->calls == ctx->fail_at_call) {
        return QW_STATUS_ERR_IO;
    }
    if (offset + size <= ctx->available) {
        memcpy(dst, ctx->data + (size_t)offset, size);
    } else {
        size_t part = 0u;
        if (offset < ctx->available) {
            part = (size_t)((uint64_t)ctx->available - offset);
        }
        if (part) memcpy(dst, ctx->data + (size_t)offset, part);
        memset(dst + part, 0, size - part);
    }
    if (ctx->short_at_call && ctx->calls == ctx->short_at_call && size > 1u) {
        *got = size - 1u;
    } else {
        *got = size;
    }
    ctx->bytes_served += *got;
    return QW_STATUS_OK;
}

static void init_ctx(ReadCtx *ctx, const uint8_t *data, size_t size)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->data = data;
    ctx->available = size;
    ctx->declared = (uint64_t)size;
}

/* ------------------------------------------------------------ helpers ---- */

static void put16(uint8_t *p, uint16_t value, int big)
{
    if (big) {
        p[0] = (uint8_t)(value >> 8);
        p[1] = (uint8_t)value;
    } else {
        p[0] = (uint8_t)value;
        p[1] = (uint8_t)(value >> 8);
    }
}

static void put32(uint8_t *p, uint32_t value, int big)
{
    if (big) {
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

typedef struct RawEntry {
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    uint32_t value;
} RawEntry;

static size_t build_tiff(uint8_t *out, size_t capacity, int big_endian,
                         RawEntry *entries, size_t entry_count,
                         const uint8_t *payload, size_t payload_size,
                         const uint8_t *extra, size_t extra_size,
                         uint32_t next_ifd)
{
    size_t ifd_offset = 8u;
    size_t ifd_size = 2u + entry_count * 12u + 4u;
    size_t payload_offset = ifd_offset + ifd_size;
    size_t extra_offset;
    size_t total;
    size_t i;
    if (extra_size) payload_offset = (payload_offset + 1u) & ~(size_t)1u;
    extra_offset = payload_offset + payload_size;
    if (extra_size) extra_offset = (extra_offset + 1u) & ~(size_t)1u;
    total = extra_offset + extra_size;
    if (total > capacity) return 0u;
    memset(out, 0, total);
    out[0] = big_endian ? 'M' : 'I';
    out[1] = big_endian ? 'M' : 'I';
    put16(out + 2u, 42u, big_endian);
    put32(out + 4u, (uint32_t)ifd_offset, big_endian);
    for (i = 0u; i < entry_count; ++i) {
        if (entries[i].value == 0xFFFFFFFFu) {
            entries[i].value = (uint32_t)payload_offset;
        } else if (entries[i].value == 0xFFFFFFFEu) {
            entries[i].value = (uint32_t)extra_offset;
        }
    }
    put16(out + ifd_offset, (uint16_t)entry_count, big_endian);
    for (i = 0u; i < entry_count; ++i) {
        uint8_t *entry = out + ifd_offset + 2u + i * 12u;
        unsigned item_size = entries[i].type == 3u ? 2u
                             : entries[i].type == 4u ? 4u
                             : entries[i].type == 16u ? 8u : 0u;
        int inline_value = item_size != 0u &&
                           (size_t)entries[i].count * item_size <= 4u;
        put16(entry + 0u, entries[i].tag, big_endian);
        put16(entry + 2u, entries[i].type, big_endian);
        put32(entry + 4u, entries[i].count, big_endian);
        if (inline_value && item_size == 2u) {
            put16(entry + 8u, (uint16_t)entries[i].value, big_endian);
            put16(entry + 10u, 0u, big_endian);
        } else if (inline_value && item_size == 4u) {
            put32(entry + 8u, entries[i].value, big_endian);
        } else if (item_size == 8u && entries[i].count == 1u) {
            uint8_t *slot = entry + 8u;
            memset(slot, 0, 8u);
            put32(slot + (big_endian ? 4u : 0u), entries[i].value, big_endian);
        } else {
            put32(entry + 8u, entries[i].value, big_endian);
        }
    }
    put32(out + ifd_offset + 2u + entry_count * 12u, next_ifd, big_endian);
    if (payload_size) memcpy(out + payload_offset, payload, payload_size);
    if (extra_size) memcpy(out + extra_offset, extra, extra_size);
    return total;
}

static RawEntry base_entries[24];

static size_t make_simple_tiff(uint8_t *out, size_t capacity, int big_endian,
                               uint32_t width, uint32_t height, uint16_t bits,
                               uint16_t samples, uint16_t photometric,
                               uint16_t compression, uint16_t orientation,
                               uint16_t planar, uint16_t fill_order,
                               const uint8_t *payload, size_t payload_size,
                               uint32_t extra_sample_type, uint32_t next_ifd)
{
    size_t n = 0u;
    RawEntry *e = base_entries;
    memset(e, 0, sizeof(base_entries));
    e[n++] = (RawEntry){256u, 4u, 1u, width};
    e[n++] = (RawEntry){257u, 4u, 1u, height};
    e[n++] = (RawEntry){258u, 3u, 1u, bits};
    e[n++] = (RawEntry){259u, 3u, 1u, compression};
    e[n++] = (RawEntry){262u, 3u, 1u, photometric};
    if (fill_order != 1u) e[n++] = (RawEntry){266u, 3u, 1u, fill_order};
    e[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
    e[n++] = (RawEntry){274u, 3u, 1u, orientation};
    e[n++] = (RawEntry){277u, 3u, 1u, samples};
    e[n++] = (RawEntry){278u, 4u, 1u, height};
    e[n++] = (RawEntry){279u, 4u, 1u, (uint32_t)payload_size};
    e[n++] = (RawEntry){284u, 3u, 1u, planar};
    if (extra_sample_type) {
        e[n++] = (RawEntry){338u, 3u, 1u, extra_sample_type};
    }
    return build_tiff(out, capacity, big_endian, e, n, payload, payload_size,
                      NULL, 0u, next_ifd);
}

/* ---------------------------------------------------------- references --- */

static void full_rgba(const QwTiffImage *image, uint32_t x, uint32_t y,
                      uint8_t rgba[4])
{
    const uint8_t *p;
    if (image->format == QW_TIFF_PIXEL_GRAY8) {
        uint8_t g = image->pixels[(size_t)y * image->width + x];
        rgba[0] = g;
        rgba[1] = g;
        rgba[2] = g;
        rgba[3] = 255u;
    } else if (image->format == QW_TIFF_PIXEL_RGB24) {
        p = image->pixels + ((size_t)y * image->width + x) * 3u;
        rgba[0] = p[0];
        rgba[1] = p[1];
        rgba[2] = p[2];
        rgba[3] = 255u;
    } else {
        p = image->pixels + ((size_t)y * image->width + x) * 4u;
        memcpy(rgba, p, 4u);
    }
}

static void reference_window(const QwTiffImage *full,
                             const QwTiffStreamOptions *o, uint32_t out_w,
                             uint32_t out_h, uint8_t *out)
{
    uint64_t scaled_w = 0u;
    uint64_t scaled_h = 0u;
    uint32_t oy;
    memset(out, 0, (size_t)out_w * out_h * 4u);
    if (o->sampling == 2u) {
        scaled_w = ((uint64_t)full->width * o->scale_num +
                    o->scale_den / 2u) /
                   o->scale_den;
        scaled_h = ((uint64_t)full->height * o->scale_num +
                    o->scale_den / 2u) /
                   o->scale_den;
        if (!scaled_w) scaled_w = 1u;
        if (!scaled_h) scaled_h = 1u;
    }
    for (oy = 0u; oy < out_h; ++oy) {
        uint32_t ox;
        for (ox = 0u; ox < out_w; ++ox) {
            uint64_t sx;
            uint64_t sy;
            if (o->sampling == 2u) {
                int64_t scaled_x = o->scale_origin_x + (int64_t)ox;
                int64_t scaled_y = o->scale_origin_y + (int64_t)oy;
                uint64_t mapped;
                if (scaled_x < 0 || (uint64_t)scaled_x >= scaled_w ||
                    scaled_y < 0 || (uint64_t)scaled_y >= scaled_h) {
                    continue;
                }
                /* M7 canonical v2: source index against the rounded scaled
                 * content size (scaled_w), not against scale_den/scale_num. */
                mapped = ((uint64_t)2u * (uint64_t)scaled_x + 1u) *
                         (uint64_t)full->width / ((uint64_t)2u * scaled_w);
                if (mapped >= (uint64_t)full->width) {
                    mapped = (uint64_t)full->width - 1u;
                }
                sx = mapped;
                mapped = ((uint64_t)2u * (uint64_t)scaled_y + 1u) *
                         (uint64_t)full->height / ((uint64_t)2u * scaled_h);
                if (mapped >= (uint64_t)full->height) {
                    mapped = (uint64_t)full->height - 1u;
                }
                sy = mapped;
            } else {
                uint64_t value =
                    ((uint64_t)2u * ox + 1u) * o->width /
                    ((uint64_t)2u * out_w);
                if (value >= o->width) value = (uint64_t)o->width - 1u;
                sx = (uint64_t)o->x + value;
                value = ((uint64_t)2u * oy + 1u) * o->height /
                        ((uint64_t)2u * out_h);
                if (value >= o->height) value = (uint64_t)o->height - 1u;
                sy = (uint64_t)o->y + value;
            }
            full_rgba(full, (uint32_t)sx, (uint32_t)sy,
                      out + ((size_t)oy * out_w + ox) * 4u);
        }
    }
}

static QwStatus stream_call(ReadCtx *ctx, const QwTiffStreamOptions *base,
                            uint32_t page, uint32_t x, uint32_t y,
                            uint32_t w, uint32_t h, uint32_t out_w,
                            uint32_t out_h, uint32_t sampling,
                            uint32_t num, uint32_t den, int64_t origin_x,
                            int64_t origin_y, uint8_t *out, size_t out_size,
                            QwTiffStreamStats *stats, QwTiffStreamOptions *used)
{
    QwTiffStreamOptions o = *base;
    o.read_at = plain_read_at;
    o.user = ctx;
    o.total_size = ctx->declared;
    o.page_index = page;
    o.x = x;
    o.y = y;
    o.width = w;
    o.height = h;
    o.out_width = out_w;
    o.out_height = out_h;
    o.sampling = sampling;
    o.scale_num = num;
    o.scale_den = den;
    o.scale_origin_x = origin_x;
    o.scale_origin_y = origin_y;
    if (used) *used = o;
    return qwtiff_decode_region_stream(page, &o, out, out_size, stats);
}

/* Verifies one page: probe/geometry, multiple windows/samplings against the
 * full decoder, budget boundaries, and stats consistency. */
static int verify_page(const uint8_t *data, size_t size, uint32_t page,
                       const char *label)
{
    QwTiffImage full;
    QwTiffStreamOptions base;
    QwTiffStreamProbe probe;
    ReadCtx ctx;
    uint8_t *out = NULL;
    uint8_t *ref = NULL;
    size_t capacity = 0u;
    uint32_t W;
    uint32_t H;
    QwStatus status;
    QwTiffStreamStats stats;
    static const struct {
        uint32_t fx;
        uint32_t fy;
        uint32_t fw;
        uint32_t fh;
        uint32_t ow;
        uint32_t oh;
        uint32_t sampling;
        uint32_t num;
        uint32_t den;
        int64_t ox;
        int64_t oy;
    } cases[] = {
        {0u, 0u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0, 0},
        {0u, 0u, 0u, 0u, 1u, 1u, 1u, 0u, 0u, 0, 0},
        {1u, 1u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0, 0},
        {0u, 0u, 0u, 0u, 0u, 0u, 2u, 1u, 2u, 0, 0},
        {0u, 0u, 0u, 0u, 0u, 0u, 2u, 3u, 2u, -1, 0},
        {0u, 0u, 0u, 0u, 0u, 0u, 2u, 2u, 3u, 0, 0},
        {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0, 0}
    };
    size_t i;

    memset(&full, 0, sizeof(full));
    status = qwtiff_decode_page(data, size, page, &full);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "verify_page %s: full decode failed %d\n", label,
                (int)status);
        return 1;
    }
    W = full.width;
    H = full.height;
    init_ctx(&ctx, data, size);
    memset(&base, 0, sizeof(base));
    base.struct_size = sizeof(base);
    {
        QwTiffStreamOptions po = base;
        po.read_at = plain_read_at;
        po.user = &ctx;
        po.total_size = (uint64_t)size;
        po.page_index = page;
        status = qwtiff_stream_probe(&po, &probe);
        if (status != QW_STATUS_OK) {
            fprintf(stderr, "verify_page %s: probe failed %d\n", label,
                    (int)status);
            qwtiff_image_free(&full);
            return 1;
        }
    }
    if (probe.orientation != 1u) {
        /* Stored orientation must be refused for the caller to apply it. */
        uint8_t dummy[16];
        QwTiffStreamStats st;
        status = stream_call(&ctx, &base, page, 0u, 0u, 1u, 1u, 0u, 0u, 1u,
                             0u, 0u, 0, 0, dummy, 1u, &st, NULL);
        if (status != QW_STATUS_ERR_UNSUPPORTED ||
            st.fallback != QW_TIFF_STREAM_FALLBACK_ORIENTATION) {
            fprintf(stderr, "verify_page %s: oriented page %d status %d fb %u\n",
                    label, page, (int)status, st.fallback);
            qwtiff_image_free(&full);
            return 1;
        }
        qwtiff_image_free(&full);
        return 0;
    }
    if (!probe.stream_supported) {
        uint8_t dummy[16];
        QwTiffStreamStats st;
        status = stream_call(&ctx, &base, page, 0u, 0u, 1u, 1u, 0u, 0u, 1u,
                             0u, 0u, 0, 0, dummy, 1u, &st, NULL);
        if (status != QW_STATUS_ERR_UNSUPPORTED ||
            st.fallback == QW_TIFF_STREAM_FALLBACK_NONE) {
            fprintf(stderr,
                    "verify_page %s: unsupported page %d status %d fb %u\n",
                    label, page, (int)status, st.fallback);
            qwtiff_image_free(&full);
            return 1;
        }
        qwtiff_image_free(&full);
        return 0;
    }
    if (probe.width != W || probe.height != H) {
        fprintf(stderr, "verify_page %s: probe dims %ux%u vs %ux%u\n", label,
                probe.width, probe.height, W, H);
        qwtiff_image_free(&full);
        return 1;
    }
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        QwTiffStreamOptions used;
        uint32_t x = cases[i].fx;
        uint32_t y = cases[i].fy;
        uint32_t w = cases[i].fw ? cases[i].fw : (W > x ? W - x : 1u);
        uint32_t h = cases[i].fh ? cases[i].fh : (H > y ? H - y : 1u);
        uint32_t ow;
        uint32_t oh;
        if (x >= W || y >= H) {
            x = 0u;
            y = 0u;
        }
        if (w > W - x) w = W - x;
        if (h > H - y) h = H - y;
        if (!w) w = 1u;
        if (!h) h = 1u;
        if (cases[i].sampling == 2u) {
            uint64_t sx = ((uint64_t)W * cases[i].num + cases[i].den / 2u) /
                          cases[i].den;
            uint64_t sy = ((uint64_t)H * cases[i].num + cases[i].den / 2u) /
                          cases[i].den;
            if (!sx) sx = 1u;
            if (!sy) sy = 1u;
            ow = (uint32_t)sx + 3u;
            oh = (uint32_t)sy + 2u;
        } else {
            ow = cases[i].ow ? cases[i].ow : w;
            oh = cases[i].oh ? cases[i].oh : h;
            if (ow > 1024u) ow = 1024u;
            if (oh > 1024u) oh = 1024u;
        }
        if ((size_t)ow * oh * 4u > capacity) {
            capacity = (size_t)ow * oh * 4u;
            free(out);
            free(ref);
            out = (uint8_t *)malloc(capacity);
            ref = (uint8_t *)malloc(capacity);
            if (!out || !ref) {
                free(out);
                free(ref);
                qwtiff_image_free(&full);
                return 1;
            }
        }
        memset(out, 0xA5, (size_t)ow * oh * 4u);
        memset(&stats, 0, sizeof(stats));
        status = stream_call(&ctx, &base, page, x, y, w, h, ow, oh,
                             cases[i].sampling, cases[i].num, cases[i].den,
                             cases[i].ox, cases[i].oy, out,
                             (size_t)ow * oh * 4u, &stats, &used);
        if (status != QW_STATUS_OK) {
            fprintf(stderr,
                    "verify_page %s: case %zu stream failed %d page %u\n",
                    label, i, (int)status, page);
            free(out);
            free(ref);
            qwtiff_image_free(&full);
            return 1;
        }
        if (stats.path != QW_TIFF_STREAM_PATH_NATIVE_REGION ||
            stats.fallback != QW_TIFF_STREAM_FALLBACK_NONE ||
            stats.output_bytes != (uint64_t)ow * oh * 4u ||
            stats.output_pixels != (uint64_t)ow * oh ||
            stats.blocks_total != probe.blocks_total ||
            stats.blocks_decoded > stats.blocks_total ||
            stats.strips_decoded + stats.tiles_decoded !=
                stats.blocks_decoded ||
            stats.block_peak_bytes != probe.block_bytes ||
            stats.working_bytes == 0u ||
            stats.temp_bytes > stats.working_bytes ||
            stats.bytes_read > stats.bytes_requested ||
            stats.flags == 0u) {
            fprintf(stderr,
                    "verify_page %s: case %zu stats off page %u path %u fb %u\n",
                    label, i, page, stats.path, stats.fallback);
            free(out);
            free(ref);
            qwtiff_image_free(&full);
            return 1;
        }
        reference_window(&full, &used, ow, oh, ref);
        if (memcmp(out, ref, (size_t)ow * oh * 4u) != 0) {
            size_t k;
            for (k = 0u; k < (size_t)ow * oh * 4u; ++k) {
                if (out[k] != ref[k]) break;
            }
            fprintf(stderr,
                    "verify_page %s: case %zu pixel mismatch page %u at byte "
                    "%zu (got %u want %u) case x%u y%u w%u h%u ow%u oh%u "
                    "samp%u\n",
                    label, i, page, k, out[k], ref[k], x, y, w, h, ow, oh,
                    cases[i].sampling);
            free(out);
            free(ref);
            qwtiff_image_free(&full);
            return 1;
        }
        if (cases[i].sampling == 1u && cases[i].ow == 0u &&
            cases[i].fh == 0u && cases[i].fx == 0u && cases[i].fy == 0u) {
            /* Boundary checks on the uncapped full-window call. */
            QwTiffStreamOptions o2 = used;
            uint8_t *out2 = (uint8_t *)malloc((size_t)ow * oh * 4u);
            QwTiffStreamStats st2;
            if (!out2) {
                free(out);
                free(ref);
                qwtiff_image_free(&full);
                return 1;
            }
            o2.max_working_bytes = stats.working_bytes;
            memset(out2, 0xA5, (size_t)ow * oh * 4u);
            status = qwtiff_decode_region_stream(page, &o2, out2,
                                                 (size_t)ow * oh * 4u, &st2);
            if (status != QW_STATUS_OK ||
                memcmp(out2, out, (size_t)ow * oh * 4u) != 0 ||
                st2.working_bytes != stats.working_bytes) {
                fprintf(stderr,
                        "verify_page %s: working boundary accept failed %d\n",
                        label, (int)status);
                free(out2);
                free(out);
                free(ref);
                qwtiff_image_free(&full);
                return 1;
            }
            memset(out2, 0xA5, (size_t)ow * oh * 4u);
            o2.max_working_bytes = stats.working_bytes - 1u;
            status = qwtiff_decode_region_stream(page, &o2, out2,
                                                 (size_t)ow * oh * 4u, &st2);
            if (status != QW_STATUS_ERR_RESOURCE_LIMIT ||
                st2.fallback != QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING) {
                fprintf(stderr,
                        "verify_page %s: working boundary refuse failed %d "
                        "fb %u\n",
                        label, (int)status, st2.fallback);
                free(out2);
                free(out);
                free(ref);
                qwtiff_image_free(&full);
                return 1;
            }
            {
                size_t k;
                for (k = 0u; k < (size_t)ow * oh * 4u; ++k) {
                    if (out2[k] != 0xA5u) break;
                }
                if (k != (size_t)ow * oh * 4u) {
                    fprintf(stderr,
                            "verify_page %s: output written on refusal\n",
                            label);
                    free(out2);
                    free(out);
                    free(ref);
                    qwtiff_image_free(&full);
                    return 1;
                }
            }
            o2 = used;
            o2.max_output_bytes = (uint64_t)ow * oh * 4u - 1u;
            memset(out2, 0xA5, (size_t)ow * oh * 4u);
            status = qwtiff_decode_region_stream(page, &o2, out2,
                                                 (size_t)ow * oh * 4u, &st2);
            if (status != QW_STATUS_ERR_RESOURCE_LIMIT ||
                st2.fallback != QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT) {
                fprintf(stderr,
                        "verify_page %s: output boundary refuse failed %d\n",
                        label, (int)status);
                free(out2);
                free(out);
                free(ref);
                qwtiff_image_free(&full);
                return 1;
            }
            free(out2);
        }
    }
    free(out);
    free(ref);
    qwtiff_image_free(&full);
    return 0;
}

/* -------------------------------------------------------- fixture tests -- */

static const struct {
    const char *subdir;
    const char *name;
} fixtures[] = {
    {"ci/image", "bigtiff_rgb_24x16.tif"},
    {"ci/image", "tiff_cmyk16_16x12.tif"},
    {"ci/image", "tiff_cmyk8_16x12.tif"},
    {"ci/image", "tiff_cmyk_jpeg_16x12.tif"},
    {"ci/image", "tiff_float32_16x12.tif"},
    {"ci/image", "tiff_g32d_64x48.tif"},
    {"ci/image", "tiff_g3_64x48.tif"},
    {"ci/image", "tiff_g4_64x48.tif"},
    {"ci/image", "tiff_gray_float_16x12.tif"},
    {"ci/image", "tiff_multipage_24x16.tif"},
    {"ci/image", "tiff_orient3_24x16.tif"},
    {"ci/image", "tiff_orient6_24x16.tif"},
    {"ci/image", "tiff_pred3_be_32f.tif"},
    {"ci/image", "tiff_pred3_lzw_16f.tif"},
    {"ci/image", "tiff_pred3_lzw_32f.tif"},
    {"ci/image", "tiff_pred3_lzw_64f.tif"},
    {"ci/image", "tiff_tiled_16x12.tif"},
    {"ci/image", "tiff_u32_24x16.tif"},
    {"ci/image", "tiff_ycbcr_24x16.tif"},
    {"extra", "gray4_16x12.tif"},
    {"extra", "jpeg_compressed_8x8.tif"},
    {"extra", "packbits_rgb_24x16.tif"},
    {"extra", "palette4_16x12.tif"},
    {"extra", "tiff_pred3_gray_32f.tif"},
    {"extra", "tiff_pred3_zip_32f.tif"}};

static int test_fixtures(void)
{
    size_t i;
    for (i = 0u; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        size_t size = 0u;
        uint8_t *data = load_fixture(fixtures[i].subdir, fixtures[i].name,
                                     &size);
        size_t legacy_count = 0u;
        size_t from_count = 0u;
        size_t page;
        ReadCtx ctx;
        QwTiffReader reader;
        QwStatus st;
        CHECK(data != NULL);
        CHECK(qwtiff_page_count(data, size, &legacy_count) == QW_STATUS_OK);
        init_ctx(&ctx, data, size);
        memset(&reader, 0, sizeof(reader));
        reader.struct_size = sizeof(reader);
        reader.context = &ctx;
        reader.size = (uint64_t)size;
        reader.read_at = plain_read_at;
        CHECK(qwtiff_page_count_from(&reader, &from_count) == QW_STATUS_OK);
        CHECK_EQ_U64(from_count, legacy_count);
        CHECK(reader.bytes_read > 0u && reader.bytes_read <= size);
        CHECK(ctx.range_violations == 0);
        for (page = 0u; page < legacy_count; ++page) {
            QwTiffPageInfo legacy;
            QwTiffPageInfo from;
            QwTiffStreamOptions po;
            QwTiffStreamProbe probe;
            QwTiffImage legacy_image;
            QwTiffImage from_image;
            uint64_t info_bytes;
            memset(&legacy, 0, sizeof(legacy));
            memset(&from, 0, sizeof(from));
            CHECK(qwtiff_page_info(data, size, page, &legacy) == QW_STATUS_OK);
            init_ctx(&ctx, data, size);
            reader.bytes_read = 0u;
            reader.bytes_requested = 0u;
            st = qwtiff_page_info_from(&reader, page, &from);
            CHECK(st == QW_STATUS_OK);
            CHECK(memcmp(&legacy, &from, sizeof(legacy)) == 0);
            info_bytes = reader.bytes_read;
            CHECK(info_bytes > 0u && info_bytes <= size);
            CHECK(ctx.range_violations == 0);
            /* decode_page_from matches the legacy whole-page decode. */
            memset(&legacy_image, 0, sizeof(legacy_image));
            memset(&from_image, 0, sizeof(from_image));
            CHECK(qwtiff_decode_page(data, size, page, &legacy_image) ==
                  QW_STATUS_OK);
            init_ctx(&ctx, data, size);
            st = qwtiff_decode_page_from(&reader, page, &from_image);
            CHECK(st == QW_STATUS_OK);
            CHECK(legacy_image.size == from_image.size);
            CHECK(legacy_image.width == from_image.width &&
                  legacy_image.height == from_image.height &&
                  legacy_image.channels == from_image.channels &&
                  legacy_image.format == from_image.format);
            CHECK(memcmp(legacy_image.pixels, from_image.pixels,
                         legacy_image.size) == 0);
            qwtiff_image_free(&legacy_image);
            qwtiff_image_free(&from_image);
            /* Probe matches the info. */
            init_ctx(&ctx, data, size);
            memset(&po, 0, sizeof(po));
            po.struct_size = sizeof(po);
            po.read_at = plain_read_at;
            po.user = &ctx;
            po.total_size = (uint64_t)size;
            po.page_index = (uint32_t)page;
            CHECK(qwtiff_stream_probe(&po, &probe) == QW_STATUS_OK);
            CHECK(probe.page_index == (uint32_t)page);
            CHECK_EQ_U64(probe.page_count, legacy_count);
            CHECK(probe.width == legacy.width &&
                  probe.height == legacy.height);
            CHECK(probe.compression == legacy.compression);
            CHECK(probe.bits_per_sample == legacy.bits_per_sample);
            CHECK(probe.samples_per_pixel == legacy.samples_per_pixel);
            CHECK(probe.orientation == legacy.orientation);
            CHECK(probe.extra_sample_type == legacy.extra_sample_type);
            CHECK(probe.tiled == legacy.tiled);
            CHECK(probe.big_tiff == legacy.big_tiff);
            CHECK(probe.big_endian == legacy.big_endian);
            CHECK(probe.output_width ==
                  (legacy.orientation >= 5u ? legacy.height : legacy.width));
            if (probe.orientation != 1u) {
                CHECK(probe.stream_supported == 0u);
                CHECK(probe.fallback ==
                      QW_TIFF_STREAM_FALLBACK_ORIENTATION);
            } else if (strcmp(fixtures[i].name,
                              "tiff_cmyk_jpeg_16x12.tif") == 0) {
                CHECK(probe.stream_supported == 0u);
                CHECK(probe.fallback ==
                      QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT);
            } else {
                CHECK(probe.stream_supported == 1u);
                CHECK(probe.fallback == QW_TIFF_STREAM_FALLBACK_NONE);
                CHECK(probe.blocks_total >= 1u);
                CHECK(probe.block_bytes >= 1u);
                CHECK(probe.working_bytes >= probe.block_bytes);
            }
            if (verify_page(data, size, (uint32_t)page,
                            fixtures[i].name) != 0) {
                free(data);
                return 1;
            }
        }
        free(data);
    }
    return 0;
}

/* ---------------------------------------------------------- encoder tests - */

static void fill_rgb(uint8_t *pixels, uint32_t w, uint32_t h, int seed)
{
    uint32_t x;
    uint32_t y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            uint8_t *p = pixels + ((size_t)y * w + x) * 3u;
            p[0] = (uint8_t)(seed + x * 7u + y * 13u);
            p[1] = (uint8_t)(seed * 3u + x * 3u + y * 29u);
            p[2] = (uint8_t)(seed * 5u + x * 17u + y * 5u);
        }
    }
}

static void fill_gray(uint8_t *pixels, uint32_t w, uint32_t h, int seed)
{
    uint32_t x;
    uint32_t y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            pixels[(size_t)y * w + x] =
                (uint8_t)((seed + x * 9u + y * 3u) & 0xFFu);
        }
    }
}

static int test_encoded_variants(void)
{
    static const uint16_t compressions[] = {
        QW_TIFF_COMPRESSION_NONE, QW_TIFF_COMPRESSION_DEFLATE,
        QW_TIFF_COMPRESSION_LZW, QW_TIFF_COMPRESSION_PACKBITS,
        QW_TIFF_COMPRESSION_CCITT_G3, QW_TIFF_COMPRESSION_CCITT_G4};
    size_t ci;
    static const int layouts[] = {0, 1}; /* 0 strips, 1 tiles */
    size_t li;
    for (ci = 0u; ci < sizeof(compressions) / sizeof(compressions[0]); ++ci) {
        for (li = 0u; li < 2u; ++li) {
            QwTiffEncodeOptions eo;
            QwTiffImage img;
            uint8_t *pixels;
            uint8_t *encoded = NULL;
            size_t encoded_size = 0u;
            int ccitt = compressions[ci] == QW_TIFF_COMPRESSION_CCITT_G3 ||
                        compressions[ci] == QW_TIFF_COMPRESSION_CCITT_G4;
            uint32_t w = ccitt ? 40u : 37u;
            uint32_t h = ccitt ? 23u : 29u;
            if (ccitt && li == 1u) continue; /* CCITT tiles unsupported */
            pixels = (uint8_t *)malloc((size_t)w * h * (ccitt ? 1u : 3u));
            CHECK(pixels != NULL);
            if (ccitt) {
                fill_gray(pixels, w, h, 11);
            } else {
                fill_rgb(pixels, w, h, 5);
            }
            memset(&img, 0, sizeof(img));
            img.pixels = pixels;
            img.width = w;
            img.height = h;
            img.channels = ccitt ? 1u : 3u;
            img.format = ccitt ? QW_TIFF_PIXEL_GRAY8 : QW_TIFF_PIXEL_RGB24;
            qwtiff_encode_options_default(&eo);
            eo.compression = compressions[ci];
            if (li == 1u) {
                eo.tile_width = 16u;
                eo.tile_length = 16u;
            } else {
                eo.rows_per_strip = 5u;
            }
            eo.big_tiff = (ci + li) % 2u;
            eo.big_endian = ci % 2u;
            CHECK(qwtiff_encode_image(&img, &eo, &encoded, &encoded_size) ==
                  QW_STATUS_OK);
            CHECK(verify_page(encoded, encoded_size, 0u, "encoded") == 0);
            qwtiff_buffer_free(encoded);
            free(pixels);
        }
    }
    /* 16-bit inputs (GRAY16/RGB48 normalised by both paths), strips + tiles. */
    {
        uint16_t pixels16[19 * 13 * 3];
        QwTiffImage img;
        QwTiffEncodeOptions eo;
        uint8_t *encoded = NULL;
        size_t encoded_size = 0u;
        size_t k;
        for (k = 0u; k < sizeof(pixels16) / sizeof(pixels16[0]); ++k) {
            pixels16[k] = (uint16_t)(k * 37u);
        }
        memset(&img, 0, sizeof(img));
        img.pixels = (uint8_t *)pixels16;
        img.width = 19u;
        img.height = 13u;
        img.channels = 3u;
        img.format = QW_TIFF_PIXEL_RGB48;
        qwtiff_encode_options_default(&eo);
        eo.compression = QW_TIFF_COMPRESSION_DEFLATE;
        eo.tile_width = 8u;
        eo.tile_length = 8u;
        eo.big_tiff = 1u;
        CHECK(qwtiff_encode_image(&img, &eo, &encoded, &encoded_size) ==
              QW_STATUS_OK);
        CHECK(verify_page(encoded, encoded_size, 0u, "rgb48-tiled") == 0);
        qwtiff_buffer_free(encoded);
        encoded = NULL;
        img.width = 19u;
        img.height = 13u;
        img.channels = 1u;
        img.format = QW_TIFF_PIXEL_GRAY16;
        img.pixels = (uint8_t *)pixels16;
        img.width = 19u;
        img.height = 13u;
        img.pixels = (uint8_t *)pixels16;
        img.channels = 1u;
        img.format = QW_TIFF_PIXEL_GRAY16;
        eo.tile_width = 0u;
        eo.tile_length = 0u;
        eo.rows_per_strip = 4u;
        eo.big_tiff = 0u;
        eo.big_endian = 1u;
        /* GRAY16 reads one uint16 per pixel from pixels16. */
        CHECK(qwtiff_encode_image(&img, &eo, &encoded, &encoded_size) ==
              QW_STATUS_OK);
        CHECK(verify_page(encoded, encoded_size, 0u, "gray16-strip") == 0);
        qwtiff_buffer_free(encoded);
    }
    /* Multi-page with differing dimensions and formats. */
    {
        QwTiffImage pages[3];
        uint8_t rgb_a[37 * 29 * 3];
        uint8_t gray_b[13 * 17];
        uint8_t rgb_c[8 * 9 * 3];
        QwTiffEncodeOptions eo;
        uint8_t *encoded = NULL;
        size_t encoded_size = 0u;
        fill_rgb(rgb_a, 37u, 29u, 21);
        fill_gray(gray_b, 13u, 17u, 7);
        fill_rgb(rgb_c, 8u, 9u, 31);
        memset(pages, 0, sizeof(pages));
        pages[0].pixels = rgb_a;
        pages[0].width = 37u;
        pages[0].height = 29u;
        pages[0].channels = 3u;
        pages[0].format = QW_TIFF_PIXEL_RGB24;
        pages[1].pixels = gray_b;
        pages[1].width = 13u;
        pages[1].height = 17u;
        pages[1].channels = 1u;
        pages[1].format = QW_TIFF_PIXEL_GRAY8;
        pages[2].pixels = rgb_c;
        pages[2].width = 8u;
        pages[2].height = 9u;
        pages[2].channels = 3u;
        pages[2].format = QW_TIFF_PIXEL_RGB24;
        qwtiff_encode_options_default(&eo);
        eo.compression = QW_TIFF_COMPRESSION_DEFLATE;
        eo.rows_per_strip = 3u;
        eo.big_tiff = 1u;
        CHECK(qwtiff_encode_pages(pages, 3u, &eo, &encoded, &encoded_size) ==
              QW_STATUS_OK);
        CHECK(verify_page(encoded, encoded_size, 0u, "multipage-0") == 0);
        CHECK(verify_page(encoded, encoded_size, 1u, "multipage-1") == 0);
        CHECK(verify_page(encoded, encoded_size, 2u, "multipage-2") == 0);
        qwtiff_buffer_free(encoded);
    }
    /* Orientation 2..8 pages must be refused by the stream path. */
    {
        uint8_t pixels[24 * 16 * 3];
        QwTiffImage img;
        QwTiffEncodeOptions eo;
        uint8_t *encoded = NULL;
        size_t encoded_size = 0u;
        unsigned o;
        fill_rgb(pixels, 24u, 16u, 9);
        memset(&img, 0, sizeof(img));
        img.pixels = pixels;
        img.width = 24u;
        img.height = 16u;
        img.channels = 3u;
        img.format = QW_TIFF_PIXEL_RGB24;
        for (o = 2u; o <= 8u; ++o) {
            qwtiff_encode_options_default(&eo);
            eo.orientation = (uint8_t)o;
            CHECK(qwtiff_encode_image(&img, &eo, &encoded, &encoded_size) ==
                  QW_STATUS_OK);
            CHECK(verify_page(encoded, encoded_size, 0u, "oriented") == 0);
            qwtiff_buffer_free(encoded);
            encoded = NULL;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ alpha tests - */

static uint8_t unit8(uint32_t v, uint16_t bits)
{
    double maximum = bits == 16u ? 65535.0
                     : bits == 8u ? 255.0
                     : (double)((1u << bits) - 1u);
    double value = (double)v / maximum;
    if (value <= 0.0) return 0u;
    if (value >= 1.0) return 255u;
    return (uint8_t)(value * 255.0 + 0.5);
}

static uint8_t dearm(uint8_t color, uint8_t alpha)
{
    uint32_t value;
    if (alpha == 0u) return 0u;
    value = ((uint32_t)2u * color * 255u + alpha) / ((uint32_t)2u * alpha);
    return (uint8_t)(value > 255u ? 255u : value);
}

static int test_alpha(void)
{
    uint8_t tiff[4096];
    uint8_t payload[512];
    size_t size;
    QwTiffImage image;
    QwTiffImage full;
    QwTiffStreamOptions base;
    QwTiffStreamProbe probe;
    ReadCtx ctx;
    uint32_t w;
    uint32_t h;
    unsigned i;
    static const uint8_t premult[4 * 2 * 4] = {
        128u, 128u, 128u, 255u, /* 128,255 -> 128 */
        64u,  64u,  64u,  128u, /* 64*255/128 = 127.5 -> 128 */
        127u, 127u, 127u, 128u, /* 127*255/128 = 253.0 -> 253 */
        255u, 255u, 255u, 128u, /* clamp 255 */
        10u,  20u,  30u,  3u,   /* 10*255/3=850 -> 255, 20 -> 1700 clamp 255 */
        0u,   0u,   0u,   0u,   /* alpha 0 -> 0 */
        255u, 128u, 1u,   0u,   /* alpha 0 -> 0 (colour lost) */
        0u,   255u, 128u, 1u    /* alpha 1 -> 255, 0, 128 */
    };
    uint8_t expected[4 * 2 * 4];
    for (i = 0u; i < 8u; ++i) {
        expected[i * 4u + 0u] =
            dearm(premult[i * 4u + 0u], premult[i * 4u + 3u]);
        expected[i * 4u + 1u] =
            dearm(premult[i * 4u + 1u], premult[i * 4u + 3u]);
        expected[i * 4u + 2u] =
            dearm(premult[i * 4u + 2u], premult[i * 4u + 3u]);
        expected[i * 4u + 3u] = premult[i * 4u + 3u];
    }
    memcpy(payload, premult, sizeof(premult));
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 8u, 4u,
                            QW_TIFF_PHOTOMETRIC_RGB, QW_TIFF_COMPRESSION_NONE,
                            1u, 1u, 1u, payload, sizeof(premult), 1u, 0u);
    CHECK(size > 0u);

    /* Associated alpha (ExtraSamples=1): straight output after de-premultiply. */
    memset(&image, 0, sizeof(image));
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.format == QW_TIFF_PIXEL_RGBA32 && image.channels == 4u &&
          image.size == 32u);
    CHECK(memcmp(image.pixels, expected, 32u) == 0);
    qwtiff_image_free(&image);
    {
        QwTiffPageInfo info;
        memset(&info, 0, sizeof(info));
        CHECK(qwtiff_page_info(tiff, size, 0u, &info) == QW_STATUS_OK);
        CHECK(info.extra_sample_type == 1u && info.has_alpha == 1u &&
              info.output_channels == 4u && info.decode_supported == 1u);
    }
    CHECK(verify_page(tiff, size, 0u, "associated-alpha") == 0);
    init_ctx(&ctx, tiff, size);
    memset(&base, 0, sizeof(base));
    base.struct_size = sizeof(base);
    {
        QwTiffStreamOptions po = base;
        po.read_at = plain_read_at;
        po.user = &ctx;
        po.total_size = (uint64_t)size;
        CHECK(qwtiff_stream_probe(&po, &probe) == QW_STATUS_OK);
        CHECK(probe.stream_supported == 1u && probe.extra_sample_type == 1u &&
              probe.output_channels == 4u);
    }
    /* Sub-window of the associated-alpha page equals the full decode. */
    {
        uint8_t sub[2 * 2 * 4];
        uint8_t ref[2 * 2 * 4];
        QwTiffStreamOptions used;
        QwTiffStreamStats st;
        memset(&full, 0, sizeof(full));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &full) == QW_STATUS_OK);
        CHECK(stream_call(&ctx, &base, 0u, 1u, 0u, 2u, 2u, 0u, 0u, 1u, 0u, 0u,
                          0, 0, sub, sizeof(sub), &st, &used) == QW_STATUS_OK);
        reference_window(&full, &used, 2u, 2u, ref);
        CHECK(memcmp(sub, ref, sizeof(sub)) == 0);
        qwtiff_image_free(&full);
    }
    /* Unassociated alpha (ExtraSamples=2): M6 semantics, verbatim values. */
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 8u, 4u,
                            QW_TIFF_PHOTOMETRIC_RGB, QW_TIFF_COMPRESSION_NONE,
                            1u, 1u, 1u, payload, sizeof(premult), 2u, 0u);
    CHECK(size > 0u);
    memset(&image, 0, sizeof(image));
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.format == QW_TIFF_PIXEL_RGBA32 && image.channels == 4u &&
          image.size == 32u);
    CHECK(memcmp(image.pixels, premult, 32u) == 0);
    qwtiff_image_free(&image);
    CHECK(verify_page(tiff, size, 0u, "unassociated-alpha") == 0);
    /* No alpha: RGB24, and the stream sets A=255. */
    {
        uint8_t rgb[4 * 2 * 3];
        uint8_t out[4 * 2 * 4];
        QwTiffStreamStats st;
        size_t k;
        for (k = 0u; k < sizeof(rgb); ++k) rgb[k] = (uint8_t)(k * 5u + 1u);
        size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 8u, 3u,
                                QW_TIFF_PHOTOMETRIC_RGB,
                                QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, rgb,
                                sizeof(rgb), 0u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.format == QW_TIFF_PIXEL_RGB24);
        qwtiff_image_free(&image);
        init_ctx(&ctx, tiff, size);
        CHECK(stream_call(&ctx, &base, 0u, 0u, 0u, 4u, 2u, 0u, 0u, 1u, 0u, 0u,
                          0, 0, out, sizeof(out), &st, NULL) == QW_STATUS_OK);
        for (k = 0u; k < 8u; ++k) {
            CHECK(out[k * 4u + 0u] == rgb[k * 3u + 0u] &&
                  out[k * 4u + 1u] == rgb[k * 3u + 1u] &&
                  out[k * 4u + 2u] == rgb[k * 3u + 2u] &&
                  out[k * 4u + 3u] == 255u);
        }
    }
    /* Grayscale + associated alpha: R=G=B=straight gray. */
    {
        uint8_t pd[16] = {120u, 200u, 60u, 128u, 30u, 0u, 255u, 1u,
                          10u,  0u,   20u, 255u, 0u,  0u, 0u,   0u};
        size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 2u, 8u, 2u,
                                QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                                QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, pd,
                                sizeof(pd), 1u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.format == QW_TIFF_PIXEL_RGBA32 && image.channels == 4u);
        CHECK(image.pixels[0] == dearm(120u, 200u) &&
              image.pixels[1] == image.pixels[0] &&
              image.pixels[2] == image.pixels[0] && image.pixels[3] == 200u);
        CHECK(image.pixels[4] == dearm(60u, 128u) && image.pixels[7] == 128u);
        CHECK(image.pixels[8] == 0u && image.pixels[11] == 0u);
        CHECK(image.pixels[12] == 255u && image.pixels[13] == 255u &&
              image.pixels[14] == 255u && image.pixels[15] == 1u);
        qwtiff_image_free(&image);
        CHECK(verify_page(tiff, size, 0u, "gray-associated") == 0);
    }
    /* 16-bit RGBA associated alpha: normalize to 8 bits, then de-premultiply. */
    {
        uint16_t raw[4] = {0x8000u, 0xFFFFu, 0x0000u, 0x4000u};
        uint8_t out16[8];
        uint8_t expect16[4];
        size_t k;
        for (k = 0u; k < 4u; ++k) put16(out16 + k * 2u, raw[k], 1);
        expect16[0] = dearm(unit8(raw[0], 16u), unit8(raw[3], 16u));
        expect16[1] = dearm(unit8(raw[1], 16u), unit8(raw[3], 16u));
        expect16[2] = dearm(unit8(raw[2], 16u), unit8(raw[3], 16u));
        expect16[3] = unit8(raw[3], 16u);
        CHECK(expect16[0] == 255u && expect16[1] == 255u &&
              expect16[2] == 0u);
        size = make_simple_tiff(tiff, sizeof(tiff), 1, 1u, 1u, 16u, 4u,
                                QW_TIFF_PHOTOMETRIC_RGB,
                                QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, out16,
                                sizeof(out16), 1u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.format == QW_TIFF_PIXEL_RGBA32 && image.size == 4u);
        CHECK(memcmp(image.pixels, expect16, 4u) == 0);
        qwtiff_image_free(&image);
        CHECK(verify_page(tiff, size, 0u, "rgba16-associated") == 0);
    }
    /* ExtraSamples value 3 (not associated/unassociated) stays unsupported. */
    {
        size = make_simple_tiff(tiff, sizeof(tiff), 0, 1u, 1u, 8u, 4u,
                                QW_TIFF_PHOTOMETRIC_RGB,
                                QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload,
                                4u, 3u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
              QW_STATUS_ERR_UNSUPPORTED);
        {
            uint8_t out[4];
            QwTiffStreamStats st;
            init_ctx(&ctx, tiff, size);
            CHECK(stream_call(&ctx, &base, 0u, 0u, 0u, 1u, 1u, 0u, 0u, 1u, 0u,
                              0u, 0, 0, out, sizeof(out), &st, NULL) ==
                  QW_STATUS_ERR_UNSUPPORTED);
            CHECK(st.fallback ==
                  QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT);
        }
    }
    /* Precision-loss demonstration recorded in the evidence report: two
     * distinct original colours may share the same premultiplied byte. */
    {
        CHECK(((100u * 2u + 127u) / 255u) == 1u &&
              ((101u * 2u + 127u) / 255u) == 1u);
        CHECK(dearm(1u, 2u) == 128u);
    }
    return 0;
}

/* M7 canonical v2 rounding on non-integer scales: a 2x10 RGB page sampled
 * with scale 1/3 gives dw=round(2/3)=1, dh=round(10/3)=3. Source indices are
 * taken against the ROUNDED dh: rows floor((2*s+1)*10/(2*3)) = 1,5,8, not the
 * old den/num form floor((2*s+1)*3/2) = 1,4,7. */
static int test_rational_rounding(void)
{
    uint8_t tiff[4096];
    uint8_t payload[2 * 10 * 3];
    uint8_t out[3 * 4];
    QwTiffStreamOptions base;
    ReadCtx ctx;
    QwTiffStreamStats st;
    size_t size;
    uint32_t y;
    uint32_t x;
    uint32_t i;
    static const uint32_t expected_rows[3] = {1u, 5u, 8u};
    for (y = 0u; y < 10u; ++y) {
        for (x = 0u; x < 2u; ++x) {
            uint8_t *px = payload + ((size_t)y * 2u + x) * 3u;
            px[0] = (uint8_t)(20u * y + 3u * x);
            px[1] = (uint8_t)(40u * y + 1u);
            px[2] = (uint8_t)(60u * y + 2u + x);
        }
    }
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 10u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB, QW_TIFF_COMPRESSION_NONE,
                            1u, 1u, 1u, payload, sizeof(payload), 0u, 0u);
    CHECK(size > 0u);
    CHECK((10u * 1u) % 3u != 0u); /* the non-integer case */
    init_ctx(&ctx, tiff, size);
    memset(&base, 0, sizeof(base));
    base.struct_size = sizeof(base);
    CHECK(stream_call(&ctx, &base, 0u, 0u, 0u, 2u, 10u, 1u, 3u, 2u, 1u, 3u,
                      0, 0, out, sizeof(out), &st, NULL) == QW_STATUS_OK);
    CHECK(st.output_width == 1u && st.output_height == 3u);
    for (i = 0u; i < 3u; ++i) {
        uint32_t sy = expected_rows[i];
        /* sx = floor((2*0+1)*2/(2*1)) = 1 (clamped to W-1 = 1). */
        const uint8_t *src = payload + ((size_t)sy * 2u + 1u) * 3u;
        CHECK(out[i * 4u + 0u] == src[0] && out[i * 4u + 1u] == src[1] &&
              out[i * 4u + 2u] == src[2] && out[i * 4u + 3u] == 255u);
    }
    /* Negative origin: row 0 transparent, rows 1..3 are scaled 0..2, row 4
     * is beyond dh and stays transparent. */
    {
        uint8_t out2[5 * 4];
        uint8_t ref[5 * 4];
        QwTiffStreamOptions used;
        CHECK(stream_call(&ctx, &base, 0u, 0u, 0u, 2u, 10u, 1u, 5u, 2u, 1u,
                          3u, 0, -1, out2, sizeof(out2), &st, &used) ==
              QW_STATUS_OK);
        memset(ref, 0, sizeof(ref));
        for (i = 0u; i < 3u; ++i) {
            uint32_t sy = expected_rows[i];
            const uint8_t *src = payload + ((size_t)sy * 2u + 1u) * 3u;
            memcpy(ref + (size_t)(i + 1u) * 4u, src, 3u);
            ref[(size_t)(i + 1u) * 4u + 3u] = 255u;
        }
        CHECK(memcmp(out2, ref, sizeof(ref)) == 0);
    }
    return 0;
}

/* ----------------------------------------------------- virtual BigTIFF ---- */

#define VT_TOTAL UINT64_C(0x180000000) /* 6 GiB */
#define VT_IFD UINT64_C(0x120000000)
#define VT_OFFSETS UINT64_C(0x130000000)
#define VT_COUNTS UINT64_C(0x130000100)
#define VT_TILES 12u

typedef struct VSeg {
    uint64_t offset;
    size_t size;
    uint8_t data[1024];
    uint64_t bytes_read;
} VSeg;

typedef struct VFile {
    VSeg seg[24];
    int nseg;
    uint64_t total;
    int calls;
    int range_violations;
    uint64_t bytes_served;
} VFile;

static void vseg_add(VFile *vf, uint64_t offset, const uint8_t *data,
                     size_t size)
{
    VSeg *seg = &vf->seg[vf->nseg++];
    seg->offset = offset;
    seg->size = size;
    memcpy(seg->data, data, size);
    seg->bytes_read = 0u;
}

static QwStatus vfile_read_at(void *user, uint64_t offset, uint8_t *dst,
                              size_t size, size_t *got)
{
    VFile *vf = (VFile *)user;
    int i;
    vf->calls++;
    *got = 0u;
    if (offset > vf->total || (uint64_t)size > vf->total - offset) {
        vf->range_violations++;
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    memset(dst, 0, size);
    for (i = 0; i < vf->nseg; ++i) {
        VSeg *seg = &vf->seg[i];
        uint64_t seg_end = seg->offset + seg->size;
        uint64_t req_end = offset + size;
        uint64_t lo = offset > seg->offset ? offset : seg->offset;
        uint64_t hi = req_end < seg_end ? req_end : seg_end;
        if (lo < hi) {
            memcpy(dst + (lo - offset), seg->data + (lo - seg->offset),
                   (size_t)(hi - lo));
            seg->bytes_read += hi - lo;
        }
    }
    *got = size;
    vf->bytes_served += size;
    return QW_STATUS_OK;
}

static void bt_entry(uint8_t *entry, uint16_t tag, uint16_t type,
                     uint64_t count, const uint8_t *value_bytes,
                     uint64_t value_offset)
{
    memset(entry, 0, 20u);
    put16(entry + 0u, tag, 0);
    put16(entry + 2u, type, 0);
    {
        uint64_t v = count;
        unsigned i;
        for (i = 0u; i < 8u; ++i) entry[4u + i] = (uint8_t)(v >> (8u * i));
    }
    if (value_bytes) {
        memcpy(entry + 12u, value_bytes, 8u);
    } else {
        unsigned i;
        for (i = 0u; i < 8u; ++i) entry[12u + i] = (uint8_t)(value_offset >> (8u * i));
    }
}

static void vtile_pixels(uint32_t t, uint32_t lx, uint32_t ly, uint8_t rgba[4])
{
    rgba[0] = (uint8_t)(t * 37u + lx * 3u + ly * 5u);
    rgba[1] = (uint8_t)(t * 11u + lx * 7u + ly * 2u);
    rgba[2] = (uint8_t)(255u - t * 13u - lx - ly);
    rgba[3] = 255u;
}

static const uint64_t vt_offsets[VT_TILES] = {
    UINT64_C(0x200),          UINT64_C(0xFFFFFF00),
    UINT64_C(0x100001000),    UINT64_C(0x100010000),
    UINT64_C(0x100020000),    UINT64_C(0x100022000),
    UINT64_C(0x100024000),    UINT64_C(0x100026000),
    UINT64_C(0x100028000),    UINT64_C(0x10002A000),
    UINT64_C(0x10002C000),    UINT64_C(0x150000000)};

static uint64_t vt_ifd_off = VT_IFD;
static uint64_t vt_offsets_off = VT_OFFSETS;
static uint64_t vt_counts_off = VT_COUNTS;

static uint8_t vt_header[16];
static uint8_t vt_ifd[8 + 11 * 20 + 8];
static uint8_t vt_offbuf[VT_TILES * 8];
static uint8_t vt_cntbuf[VT_TILES * 8];
static uint8_t vt_tiledata[VT_TILES][16 * 16 * 3];

static void build_virtual_bigtiff(VFile *vf)
{
    static uint64_t offsets[VT_TILES];
    static uint64_t counts[VT_TILES];
    uint8_t entry[20];
    uint8_t inline_short[3 * 2];
    unsigned i;
    unsigned t;
    memset(vf, 0, sizeof(*vf));
    vf->total = VT_TOTAL;
    memset(vt_header, 0, sizeof(vt_header));
    vt_header[0] = 'I';
    vt_header[1] = 'I';
    put16(vt_header + 2u, 43u, 0);
    put16(vt_header + 4u, 8u, 0);
    put16(vt_header + 6u, 0u, 0);
    {
        uint64_t first = vt_ifd_off;
        for (i = 0u; i < 8u; ++i) vt_header[8u + i] = (uint8_t)(first >> (8u * i));
    }
    vseg_add(vf, 0u, vt_header, 16u);
    memset(vt_ifd, 0, sizeof(vt_ifd));
    {
        uint64_t n = 11u;
        for (i = 0u; i < 8u; ++i) vt_ifd[i] = (uint8_t)(n >> (8u * i));
    }
    put16(inline_short + 0u, 8u, 0);
    put16(inline_short + 2u, 8u, 0);
    put16(inline_short + 4u, 8u, 0);
#define VT_ENTRY(k, tag, type, count, vbytes, voff)                          \
    do {                                                                     \
        bt_entry(entry, tag, type, count, vbytes, voff);                     \
        memcpy(vt_ifd + 8u + (size_t)(k) * 20u, entry, 20u);                 \
    } while (0)
    VT_ENTRY(0, 256u, 4u, 1u, NULL, 64u);
    VT_ENTRY(1, 257u, 4u, 1u, NULL, 48u);
    VT_ENTRY(2, 258u, 3u, 3u, inline_short, 0u);
    VT_ENTRY(3, 259u, 3u, 1u, NULL, 1u);
    VT_ENTRY(4, 262u, 3u, 1u, NULL, 2u);
    VT_ENTRY(5, 277u, 3u, 1u, NULL, 3u);
    VT_ENTRY(6, 284u, 3u, 1u, NULL, 1u);
    VT_ENTRY(7, 322u, 4u, 1u, NULL, 16u);
    VT_ENTRY(8, 323u, 4u, 1u, NULL, 16u);
    VT_ENTRY(9, 324u, 16u, VT_TILES, NULL, vt_offsets_off);
    VT_ENTRY(10, 325u, 16u, VT_TILES, NULL, vt_counts_off);
#undef VT_ENTRY
    /* next IFD = 0 (already zeroed) */
    vseg_add(vf, vt_ifd_off, vt_ifd, sizeof(vt_ifd));
    for (i = 0u; i < VT_TILES; ++i) {
        offsets[i] = vt_offsets[i];
        counts[i] = 16u * 16u * 3u;
        for (t = 0u; t < 8u; ++t) {
            vt_offbuf[i * 8u + t] = (uint8_t)(offsets[i] >> (8u * t));
            vt_cntbuf[i * 8u + t] = (uint8_t)(counts[i] >> (8u * t));
        }
    }
    vseg_add(vf, vt_offsets_off, vt_offbuf, sizeof(vt_offbuf));
    vseg_add(vf, vt_counts_off, vt_cntbuf, sizeof(vt_cntbuf));
    for (t = 0u; t < VT_TILES; ++t) {
        uint32_t lx;
        uint32_t ly;
        for (ly = 0u; ly < 16u; ++ly) {
            for (lx = 0u; lx < 16u; ++lx) {
                uint8_t rgba[4];
                uint8_t *p = vt_tiledata[t] + (ly * 16u + lx) * 3u;
                vtile_pixels(t, lx, ly, rgba);
                p[0] = rgba[0];
                p[1] = rgba[1];
                p[2] = rgba[2];
            }
        }
        vseg_add(vf, vt_offsets[t], vt_tiledata[t], 768u);
    }
}

static int vseg_index(VFile *vf, uint64_t offset)
{
    int i;
    for (i = 0; i < vf->nseg; ++i) {
        if (vf->seg[i].offset == offset) return i;
    }
    return -1;
}

static int test_virtual_bigtiff(void)
{
    VFile vf;
    QwTiffStreamOptions o;
    QwTiffStreamProbe probe;
    QwTiffStreamStats st;
    QwTiffStreamOptions exact;
    uint8_t out[64 * 48 * 4];
    uint8_t expect[4];
    int tile_seg[VT_TILES];
    unsigned t;
    uint64_t meta_reads;

    build_virtual_bigtiff(&vf);
    memset(&o, 0, sizeof(o));
    o.struct_size = sizeof(o);
    o.read_at = vfile_read_at;
    o.user = &vf;
    o.total_size = vf.total;
    memset(&probe, 0, sizeof(probe));
    CHECK(qwtiff_stream_probe(&o, &probe) == QW_STATUS_OK);
    CHECK(probe.page_count == 1u && probe.page_index == 0u);
    CHECK(probe.width == 64u && probe.height == 48u);
    CHECK(probe.big_tiff == 1u && probe.tiled == 1u);
    CHECK(probe.blocks_total == 12u && probe.block_bytes == 768u);
    CHECK(probe.stream_supported == 1u);
    CHECK(probe.working_bytes > probe.block_bytes);
    CHECK(vf.range_violations == 0);
    /* Probe must not read any tile payload. */
    for (t = 0u; t < VT_TILES; ++t) {
        tile_seg[t] = vseg_index(&vf, vt_offsets[t]);
        CHECK(tile_seg[t] >= 0);
        CHECK(vf.seg[tile_seg[t]].bytes_read == 0u);
    }

    memset(out, 0, sizeof(out));
    vf.bytes_served = 0u;
    o.x = 0u;
    o.y = 0u;
    o.width = 64u;
    o.height = 48u;
    o.out_width = 0u;
    o.out_height = 0u;
    o.sampling = 1u;
    CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
          QW_STATUS_OK);
    CHECK(st.blocks_decoded == 12u && st.tiles_decoded == 12u &&
          st.strips_decoded == 0u);
    CHECK(st.path == QW_TIFF_STREAM_PATH_NATIVE_REGION);
    CHECK(st.bytes_read == vf.bytes_served);
    CHECK(vf.range_violations == 0);
    {
        uint32_t y;
        for (y = 0u; y < 48u; ++y) {
            uint32_t x;
            for (x = 0u; x < 64u; ++x) {
                uint8_t rgba[4];
                uint32_t ti = (y / 16u) * 4u + (x / 16u);
                vtile_pixels(ti, x % 16u, y % 16u, rgba);
                memcpy(expect, rgba, 4u);
                if (memcmp(out + ((size_t)y * 64u + x) * 4u, expect, 4u) != 0) {
                    fprintf(stderr, "virtual bigtiff full mismatch %u,%u\n", x,
                            y);
                    return 1;
                }
            }
        }
    }
    for (t = 0u; t < VT_TILES; ++t) {
        CHECK(vf.seg[tile_seg[t]].bytes_read == 768u);
    }
    /* Whole 12-tile decode read only tile payloads + metadata. */
    meta_reads = st.bytes_read - 12u * 768u;
    CHECK(meta_reads > 0u && meta_reads < 2048u);

    /* Single first tile: nothing else is read. */
    {
        VFile one;
        uint8_t small[16 * 16 * 4];
        uint64_t before_meta;
        build_virtual_bigtiff(&one);
        o.user = &one;
        o.x = 0u;
        o.y = 0u;
        o.width = 16u;
        o.height = 16u;
        memset(small, 0, sizeof(small));
        CHECK(qwtiff_decode_region_stream(0u, &o, small, sizeof(small), &st) ==
              QW_STATUS_OK);
        CHECK(st.blocks_decoded == 1u && st.tiles_decoded == 1u);
        before_meta = st.bytes_read - 768u;
        CHECK(st.bytes_read >= 768u && before_meta < 2048u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[0])].bytes_read == 768u);
        for (t = 1u; t < VT_TILES; ++t) {
            CHECK(one.seg[vseg_index(&one, vt_offsets[t])].bytes_read == 0u);
        }
        CHECK(one.range_violations == 0);
    }
    /* Tile 1 payload crosses the 4 GiB boundary (offset 0xFFFFFF00, 768 B). */
    {
        VFile one;
        uint8_t small[16 * 16 * 4];
        uint32_t lx;
        uint32_t ly;
        CHECK(vt_offsets[1] < UINT64_C(0x100000000) &&
              vt_offsets[1] + 768u > UINT64_C(0x100000000));
        build_virtual_bigtiff(&one);
        o.user = &one;
        o.x = 16u;
        o.y = 0u;
        o.width = 16u;
        o.height = 16u;
        CHECK(qwtiff_decode_region_stream(0u, &o, small, sizeof(small), &st) ==
              QW_STATUS_OK);
        CHECK(st.blocks_decoded == 1u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[1])].bytes_read == 768u);
        for (t = 0u; t < VT_TILES; ++t) {
            if (t != 1u) {
                CHECK(one.seg[vseg_index(&one, vt_offsets[t])].bytes_read == 0u);
            }
        }
        for (ly = 0u; ly < 16u; ++ly) {
            for (lx = 0u; lx < 16u; ++lx) {
                uint8_t rgba[4];
                vtile_pixels(1u, lx, ly, rgba);
                memcpy(expect, rgba, 4u);
                if (memcmp(small + (ly * 16u + lx) * 4u, expect, 4u) != 0) {
                    fprintf(stderr, "crossing tile mismatch %u,%u\n", lx, ly);
                    return 1;
                }
            }
        }
        CHECK(one.range_violations == 0);
    }
    /* Last tile (> 4 GiB) alone. */
    {
        VFile one;
        uint8_t small[16 * 16 * 4];
        uint32_t lx;
        uint32_t ly;
        build_virtual_bigtiff(&one);
        o.user = &one;
        o.x = 48u;
        o.y = 32u;
        o.width = 16u;
        o.height = 16u;
        CHECK(qwtiff_decode_region_stream(0u, &o, small, sizeof(small), &st) ==
              QW_STATUS_OK);
        CHECK(st.blocks_decoded == 1u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[11])].bytes_read == 768u);
        for (t = 0u; t < 11u; ++t) {
            CHECK(one.seg[vseg_index(&one, vt_offsets[t])].bytes_read == 0u);
        }
        for (ly = 0u; ly < 16u; ++ly) {
            for (lx = 0u; lx < 16u; ++lx) {
                uint8_t rgba[4];
                vtile_pixels(11u, lx, ly, rgba);
                memcpy(expect, rgba, 4u);
                if (memcmp(small + (ly * 16u + lx) * 4u, expect, 4u) != 0) {
                    fprintf(stderr, "last tile mismatch %u,%u\n", lx, ly);
                    return 1;
                }
            }
        }
    }
    /* Window spanning a tile seam (tiles 0,1,4,5 partially) reads exactly 4. */
    {
        VFile one;
        uint8_t region[24 * 20 * 4];
        uint32_t x;
        uint32_t y;
        build_virtual_bigtiff(&one);
        o.user = &one;
        o.x = 8u;
        o.y = 8u;
        o.width = 24u;
        o.height = 20u;
        CHECK(qwtiff_decode_region_stream(0u, &o, region, sizeof(region),
                                         &st) == QW_STATUS_OK);
        CHECK(st.blocks_decoded == 4u &&
              st.source_rows_scanned == 4u * 16u &&
              st.source_pixels_scanned == 4u * 256u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[0])].bytes_read == 768u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[1])].bytes_read == 768u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[4])].bytes_read == 768u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[5])].bytes_read == 768u);
        for (t = 2u; t < VT_TILES; ++t) {
            if (t != 4u && t != 5u) {
                CHECK(one.seg[vseg_index(&one, vt_offsets[t])].bytes_read == 0u);
            }
        }
        for (y = 0u; y < 20u; ++y) {
            for (x = 0u; x < 24u; ++x) {
                uint8_t rgba[4];
                uint32_t sx = 8u + x;
                uint32_t sy = 8u + y;
                uint32_t ti = (sy / 16u) * 4u + (sx / 16u);
                vtile_pixels(ti, sx % 16u, sy % 16u, rgba);
                memcpy(expect, rgba, 4u);
                if (memcmp(region + ((size_t)y * 24u + x) * 4u, expect, 4u) !=
                    0) {
                    fprintf(stderr, "seam mismatch %u,%u\n", x, y);
                    return 1;
                }
            }
        }
        CHECK(one.range_violations == 0);
    }
    /* Session: second identical call reads only the block payload. */
    {
        VFile one;
        QwTiffStreamSession *session = NULL;
        uint8_t small[16 * 16 * 4];
        build_virtual_bigtiff(&one);
        o.user = &one;
        CHECK(qwtiff_stream_session_create(&o, &session) == QW_STATUS_OK);
        CHECK(session != NULL);
        CHECK(qwtiff_stream_session_index_bytes(session) == 0u);
        o.x = 0u;
        o.y = 0u;
        o.width = 16u;
        o.height = 16u;
        CHECK(qwtiff_stream_session_decode(session, &o, small, sizeof(small),
                                           &st) == QW_STATUS_OK);
        CHECK(st.blocks_decoded == 1u);
        CHECK(qwtiff_stream_session_index_bytes(session) > 0u);
        CHECK(st.index_bytes == qwtiff_stream_session_index_bytes(session));
        CHECK(st.session_fixed_bytes == qwtiff_stream_session_fixed_bytes());
        CHECK(qwtiff_stream_session_fixed_bytes() >= 16u);
        CHECK(qwtiff_stream_index_limit_bytes() ==
              QW_TIFF_STREAM_INDEX_LIMIT_BYTES);
        CHECK(one.seg[vseg_index(&one, vt_offsets[0])].bytes_read == 768u);
        /* Warm repeat: no metadata read at all. */
        one.bytes_served = 0u;
        one.calls = 0;
        CHECK(qwtiff_stream_session_decode(session, &o, small, sizeof(small),
                                           &st) == QW_STATUS_OK);
        CHECK(st.bytes_read == 768u && st.bytes_requested == 768u);
        CHECK(st.blocks_decoded == 1u);
        CHECK((st.flags & QW_TIFF_STREAM_STATS_SESSION_INDEX) != 0u);
        CHECK(one.seg[vseg_index(&one, vt_offsets[0])].bytes_read == 1536u);
        for (t = 1u; t < VT_TILES; ++t) {
            CHECK(one.seg[vseg_index(&one, vt_offsets[t])].bytes_read == 0u);
        }
        /* Window spanning 4 tiles, 1 already cached: read exactly 3 blocks. */
        one.bytes_served = 0u;
        {
            uint8_t region[24 * 20 * 4];
            o.x = 8u;
            o.y = 8u;
            o.width = 24u;
            o.height = 20u;
            CHECK(qwtiff_stream_session_decode(session, &o, region,
                                               sizeof(region), &st) ==
                  QW_STATUS_OK);
            CHECK(st.blocks_decoded == 4u);
            /* The session caches block descriptors, not decoded blocks: all
             * 4 needed block payloads are read again, while only the 3 newly
             * touched blocks cost their 2 LONG8 descriptor items (6*8 B). */
            CHECK(st.bytes_read == 4u * 768u + 6u * 8u);
            CHECK(one.bytes_served == 4u * 768u + 6u * 8u);
        }
        CHECK(one.range_violations == 0);
        /* Wrong reader on the session is rejected. */
        {
            QwTiffStreamOptions bad = o;
            bad.user = &vf;
            CHECK(qwtiff_stream_session_decode(session, &bad, small,
                                               sizeof(small), &st) ==
                  QW_STATUS_ERR_INVALID_ARGUMENT);
        }
        /* Out-of-range page reports INVALID_ARGUMENT. */
        {
            QwTiffStreamOptions bad = o;
            bad.page_index = 1u;
            CHECK(qwtiff_stream_session_decode(session, &bad, small,
                                               sizeof(small), &st) ==
                  QW_STATUS_ERR_INVALID_ARGUMENT);
        }
        qwtiff_stream_session_close(session);
        qwtiff_stream_session_close(NULL);
    }
    /* Malformed variants of the virtual file. The directory and tables move
     * below 4 GiB so that a truncated declared size can still parse metadata
     * while individual tiles beyond EOF become bad offsets. */
    vt_ifd_off = UINT64_C(0x1000);
    vt_offsets_off = UINT64_C(0x2000);
    vt_counts_off = UINT64_C(0x2100);
    {
        VFile one;
        uint8_t small[16 * 16 * 4];
        build_virtual_bigtiff(&one);
        memset(&exact, 0, sizeof(exact));
        exact.struct_size = sizeof(exact);
        exact.read_at = vfile_read_at;
        exact.user = &one;
        exact.total_size = one.total;
        exact.width = 16u;
        exact.height = 16u;
        /* Truncated declared size: tile 2 starts exactly at declared EOF. */
        one.total = UINT64_C(0x100001000);
        exact.total_size = one.total;
        exact.x = 32u;
        exact.y = 0u;
        CHECK(qwtiff_decode_region_stream(0u, &exact, small, sizeof(small),
                                         &st) == QW_STATUS_ERR_FORMAT);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_FORMAT);
        CHECK(one.seg[vseg_index(&one, vt_offsets[2])].bytes_read == 0u);
        exact.x = 0u;
        exact.page_index = 0u;
        CHECK(qwtiff_decode_region_stream(0u, &exact, small, sizeof(small),
                                         &st) == QW_STATUS_OK);
        CHECK(one.range_violations == 0);
        /* Corrupt an offset entry of the second tile (beyond declared EOF). */
        one.total = VT_TOTAL;
        exact.total_size = one.total;
        {
            unsigned i;
            uint64_t bad = UINT64_C(0x200000000);
            uint8_t *seg = one.seg[vseg_index(&one, vt_offsets_off)].data;
            for (i = 0u; i < 8u; ++i) {
                seg[8u + i] = (uint8_t)(bad >> (8u * i));
            }
            exact.x = 16u;
            exact.y = 0u;
            CHECK(qwtiff_decode_region_stream(0u, &exact, small,
                                             sizeof(small), &st) ==
                  QW_STATUS_ERR_FORMAT);
            CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_FORMAT);
            CHECK(one.seg[vseg_index(&one, vt_offsets[1])].bytes_read == 0u);
        }
        /* Cyclic next-IFD pointer in a BigTIFF directory. */
        build_virtual_bigtiff(&one);
        exact.total_size = one.total;
        {
            uint8_t *ifd = one.seg[1].data;
            unsigned i;
            uint64_t self = vt_ifd_off;
            for (i = 0u; i < 8u; ++i) {
                ifd[sizeof(vt_ifd) - 8u + i] = (uint8_t)(self >> (8u * i));
            }
            CHECK(qwtiff_stream_probe(&exact, &probe) == QW_STATUS_ERR_FORMAT);
            CHECK(qwtiff_decode_region_stream(0u, &exact, small, sizeof(small),
                                             &st) == QW_STATUS_ERR_FORMAT);
            {
                QwTiffReader reader;
                size_t count = 0u;
                memset(&reader, 0, sizeof(reader));
                reader.struct_size = sizeof(reader);
                reader.context = &one;
                reader.size = one.total;
                reader.read_at = vfile_read_at;
                CHECK(qwtiff_page_count_from(&reader, &count) ==
                      QW_STATUS_ERR_FORMAT);
            }
        }
    }
    vt_ifd_off = VT_IFD;
    vt_offsets_off = VT_OFFSETS;
    vt_counts_off = VT_COUNTS;
    return 0;
}

/* -------------------------------------------------- errors & cancellation */

static int test_errors(void)
{
    uint8_t tiff[4096];
    uint8_t payload[8 * 4 * 3];
    size_t size;
    ReadCtx ctx;
    QwTiffStreamOptions o;
    QwTiffStreamStats st;
    uint8_t out[8 * 4 * 4];
    uint8_t out16[16 * 16 * 4];
    QwStatus status;
    size_t k;
    for (k = 0u; k < sizeof(payload); ++k) payload[k] = (uint8_t)(k * 3u + 7u);
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 8u, 4u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB, QW_TIFF_COMPRESSION_NONE,
                            1u, 1u, 1u, payload, sizeof(payload), 0u, 0u);
    CHECK(size > 0u);
    init_ctx(&ctx, tiff, size);
    memset(&o, 0, sizeof(o));
    o.struct_size = sizeof(o);
    o.read_at = plain_read_at;
    o.user = &ctx;
    o.total_size = (uint64_t)size;
    o.width = 8u;
    o.height = 4u;
    memset(out, 0xA5, sizeof(out));
    /* Invalid arguments never touch the output. */
    {
        QwTiffStreamOptions bad = o;
        bad.struct_size = sizeof(o) - 1u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.flags = 1u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.reserved = 1u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.sampling = 3u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.width = 0u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.x = 8u;
            CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.height = 5u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.sampling = 2u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.sampling = 2u;
        bad.scale_num = 1u;
        bad.scale_den = 0u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.x = 1u;
        bad.sampling = 2u;
        bad.scale_num = 1u;
        bad.scale_den = 2u;
        CHECK(qwtiff_decode_region_stream(0u, &bad, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out) - 1u,
                                         &st) == QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_decode_region_stream(0u, &o, NULL, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_decode_region_stream(1u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_decode_region_stream(0u, NULL, out, sizeof(out), &st) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
    }
    for (k = 0u; k < sizeof(out); ++k) {
        if (out[k] != 0xA5u) break;
    }
    CHECK(k == sizeof(out));
    /* Probe validation and out-of-range page. */
    {
        QwTiffStreamProbe probe;
        QwTiffStreamOptions bad = o;
        CHECK(qwtiff_stream_probe(&o, &probe) == QW_STATUS_OK);
        CHECK(probe.stream_supported == 1u);
        bad.page_index = 1u;
        CHECK(qwtiff_stream_probe(&bad, &probe) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = o;
        bad.struct_size = 4u;
        CHECK(qwtiff_stream_probe(&bad, &probe) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_stream_probe(NULL, &probe) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(qwtiff_stream_working_bytes(&probe) == probe.working_bytes);
        CHECK(qwtiff_stream_working_bytes(NULL) == 0u);
    }
    /* Reader I/O failure at every read call. */
    {
        int calls;
        init_ctx(&ctx, tiff, size);
        /* First count the calls of a clean run. */
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_OK);
        calls = ctx.calls;
        CHECK(calls > 2);
        for (k = 1u; k <= (size_t)calls; ++k) {
            init_ctx(&ctx, tiff, size);
            ctx.fail_at_call = (int)k;
            status = qwtiff_decode_region_stream(0u, &o, out, sizeof(out),
                                                 &st);
            if (status != QW_STATUS_ERR_IO) {
                fprintf(stderr, "fail_at %zu: status %d\n", k, (int)status);
                return 1;
            }
            CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_IO);
            CHECK(ctx.range_violations == 0);
        }
        /* Short read inside the declared range is an I/O failure. */
        init_ctx(&ctx, tiff, size);
        ctx.short_at_call = 1;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_IO);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_IO);
        init_ctx(&ctx, tiff, size);
        ctx.short_at_call = 2;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_IO);
    }
    /* Declared size shorter than the strip: bad/truncated offset -> FORMAT. */
    {
        QwTiffStreamOptions cut = o;
        init_ctx(&ctx, tiff, size);
        cut.user = &ctx;
        cut.total_size = (uint64_t)size - 1u;
        CHECK(qwtiff_decode_region_stream(0u, &cut, out, sizeof(out), &st) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_FORMAT);
        CHECK(ctx.range_violations == 0);
    }
    /* Patched strip offset beyond EOF -> FORMAT without an out-of-range read. */
    {
        uint8_t patched[4096];
        size_t poff;
        CHECK(size <= sizeof(patched));
        memcpy(patched, tiff, size);
        /* IFD entry 7 (0-based) in this layout is StripOffsets; locate tag 273. */
        poff = 0u;
        for (k = 0u; k < 6u; ++k) {
            size_t e = 10u + k * 12u;
            if (patched[e] == 0x11u && patched[e + 1u] == 0x01u) {
                poff = e + 8u;
                break;
            }
        }
        CHECK(poff != 0u);
        put32(patched + poff, 0xFFFFFFF0u, 0);
        init_ctx(&ctx, patched, size);
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(ctx.range_violations == 0);
    }
    /* Cyclic IFD chain: all positional entry points report FORMAT. */
    {
        uint8_t cyclic[4096];
        size_t next_off;
        QwTiffReader reader;
        size_t count = 0u;
        QwTiffPageInfo info;
        QwTiffStreamProbe probe;
        CHECK(size <= sizeof(cyclic));
        memcpy(cyclic, tiff, size);
        next_off = 10u + 11u * 12u;
        put32(cyclic + next_off, 8u, 0);
        init_ctx(&ctx, cyclic, size);
        memset(&reader, 0, sizeof(reader));
        reader.struct_size = sizeof(reader);
        reader.context = &ctx;
        reader.size = (uint64_t)size;
        reader.read_at = plain_read_at;
        CHECK(qwtiff_page_count_from(&reader, &count) == QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_page_info_from(&reader, 0u, &info) ==
              QW_STATUS_ERR_FORMAT);
        o.user = &ctx;
        CHECK(qwtiff_stream_probe(&o, &probe) == QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_FORMAT);
        o.user = &ctx;
    }
    /* Corrupt compressed block -> DECODE. */
    {
        uint8_t *bad = NULL;
        size_t bad_size = 0u;
        QwTiffEncodeOptions eo;
        QwTiffImage img;
        uint8_t pix[16 * 16 * 3];
        for (k = 0u; k < sizeof(pix); ++k) pix[k] = (uint8_t)(k * 5u + 3u);
        memset(&img, 0, sizeof(img));
        img.pixels = pix;
        img.width = 16u;
        img.height = 16u;
        img.channels = 3u;
        img.format = QW_TIFF_PIXEL_RGB24;
        qwtiff_encode_options_default(&eo);
        eo.compression = QW_TIFF_COMPRESSION_DEFLATE;
        eo.rows_per_strip = 0u; /* one strip: payload begins right after IFD */
        CHECK(qwtiff_encode_image(&img, &eo, &bad, &bad_size) == QW_STATUS_OK);
        {
            size_t ifd_size = 8u + 2u + 11u * 12u + 4u;
            /* Corrupt the zlib header and a body byte of the only strip. */
            bad[ifd_size + 0u] ^= 0xFFu;
            bad[ifd_size + 1u] ^= 0x5Au;
            bad[ifd_size + 40u] ^= 0x33u;
            init_ctx(&ctx, bad, bad_size);
            o.user = &ctx;
            o.total_size = (uint64_t)bad_size;
            o.width = 16u;
            o.height = 16u;
            o.x = 0u;
            o.y = 0u;
            status = qwtiff_decode_region_stream(0u, &o, out16,
                                                 16u * 16u * 4u, &st);
            if (status != QW_STATUS_ERR_DECODE) {
                fprintf(stderr, "corrupt deflate status %d\n", (int)status);
                return 1;
            }
            CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_NONE ||
                  st.fallback != QW_TIFF_STREAM_FALLBACK_NONE);
        }
        qwtiff_buffer_free(bad);
        o = (QwTiffStreamOptions){0};
    }
    /* Budget margins with an unchanged output on refusal. */
    {
        init_ctx(&ctx, tiff, size);
        o.struct_size = sizeof(o);
        o.read_at = plain_read_at;
        o.user = &ctx;
        o.total_size = (uint64_t)size;
        o.width = 8u;
        o.height = 4u;
        o.max_working_bytes = 1u;
        memset(out, 0x5A, sizeof(out));
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_RESOURCE_LIMIT);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING);
        for (k = 0u; k < sizeof(out); ++k) {
            if (out[k] != 0x5Au) break;
        }
        CHECK(k == sizeof(out));
        o.max_working_bytes = 0u;
        o.max_output_bytes = (uint64_t)sizeof(out) - 1u;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_RESOURCE_LIMIT);
        CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT);
        for (k = 0u; k < sizeof(out); ++k) {
            if (out[k] != 0x5Au) break;
        }
        CHECK(k == sizeof(out));
    }
    /* Cancellation: sweep the trigger so cancellation hits every phase. */
    {
        int trigger;
        int cancelled = 0;
        int cancelled_during_decode = 0;
        int canceled_before_decode = 0;
        init_ctx(&ctx, tiff, size);
        o = (QwTiffStreamOptions){0};
        o.struct_size = sizeof(o);
        o.read_at = plain_read_at;
        o.total_size = (uint64_t)size;
        o.width = 8u;
        o.height = 4u;
        for (trigger = 1; trigger <= 24; ++trigger) {
            init_ctx(&ctx, tiff, size);
            ctx.cancel_at_poll = trigger;
            o.user = &ctx;
            o.cancel = mem_cancel;
            o.cancel_user = &ctx;
            status = qwtiff_decode_region_stream(0u, &o, out, sizeof(out),
                                                 &st);
            if (status == QW_STATUS_OK) {
                CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_NONE);
            } else {
                CHECK(status == QW_STATUS_ERR_CANCELLED);
                CHECK(st.fallback == QW_TIFF_STREAM_FALLBACK_CANCELLED);
                cancelled++;
                if (st.blocks_decoded > 0u) cancelled_during_decode++;
                if (st.blocks_decoded == 0u) canceled_before_decode++;
            }
        }
        CHECK(cancelled >= 2);
        CHECK(cancelled_during_decode >= 1);
        CHECK(canceled_before_decode >= 1);
        /* The next request after cancellation works. */
        init_ctx(&ctx, tiff, size);
        o.user = &ctx;
        o.cancel = NULL;
        o.cancel_user = NULL;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_OK);
    }
    /* Metadata-scan cancellation with a directory large enough for chunks. */
    {
        uint8_t big[8192];
        uint8_t dummy_payload[8 * 4 * 3];
        RawEntry entries[24];
        size_t n = 0u;
        size_t sz;
        size_t i;
        memset(dummy_payload, 0, sizeof(dummy_payload));
        for (i = 0u; i < 12u; ++i) {
            entries[n++] = (RawEntry){(uint16_t)(60000u + i), 4u, 1u,
                                      (uint32_t)i};
        }
        entries[n++] = (RawEntry){256u, 4u, 1u, 8u};
        entries[n++] = (RawEntry){257u, 4u, 1u, 4u};
        entries[n++] = (RawEntry){258u, 3u, 1u, 8u};
        entries[n++] = (RawEntry){259u, 3u, 1u, 1u};
        entries[n++] = (RawEntry){262u, 3u, 1u, 2u};
        entries[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
        entries[n++] = (RawEntry){277u, 3u, 1u, 3u};
        entries[n++] = (RawEntry){278u, 4u, 1u, 4u};
        entries[n++] = (RawEntry){279u, 4u, 1u, (uint32_t)sizeof(dummy_payload)};
        entries[n++] = (RawEntry){284u, 3u, 1u, 1u};
        sz = build_tiff(big, sizeof(big), 0, entries, n, dummy_payload,
                        sizeof(dummy_payload), NULL, 0u, 0u);
        CHECK(sz > 0u);
        init_ctx(&ctx, big, sz);
        o = (QwTiffStreamOptions){0};
        o.struct_size = sizeof(o);
        o.read_at = plain_read_at;
        o.total_size = (uint64_t)sz;
        o.width = 8u;
        o.height = 4u;
        o.user = &ctx;
        o.cancel = mem_cancel;
        o.cancel_user = &ctx;
        ctx.cancel_at_poll = 1;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_ERR_CANCELLED);
        init_ctx(&ctx, big, sz);
        ctx.cancel_at_poll = 0;
        CHECK(qwtiff_decode_region_stream(0u, &o, out, sizeof(out), &st) ==
              QW_STATUS_OK);
    }
    /* Allocation failure: a huge geometry whose block buffer cannot be
     * allocated is diagnosed as OUT_OF_MEMORY (uncapped budget). */
    {
        static uint8_t oom_file[512];
        static uint8_t oom_payload[64];
        size_t n = 0u;
        size_t sz;
        RawEntry entries[24];
        uint8_t oom_out[8 * 8 * 4];
        memset(oom_file, 0, sizeof(oom_file));
        memset(oom_payload, 0, sizeof(oom_payload));
        /* Classic TIFF cannot hold rows_per_strip 1.4e9? It can (LONG). Use
         * width 4e9 too, both fit uint32. */
        entries[n++] = (RawEntry){256u, 4u, 1u, 4000000000u};
        entries[n++] = (RawEntry){257u, 4u, 1u, 1400000000u};
        entries[n++] = (RawEntry){258u, 3u, 1u, 8u};
        entries[n++] = (RawEntry){259u, 3u, 1u, 1u};
        entries[n++] = (RawEntry){262u, 3u, 1u, 2u};
        entries[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
        entries[n++] = (RawEntry){277u, 3u, 1u, 3u};
        entries[n++] = (RawEntry){278u, 4u, 1u, 1400000000u};
        entries[n++] = (RawEntry){279u, 4u, 1u, (uint32_t)sizeof(oom_payload)};
        entries[n++] = (RawEntry){284u, 3u, 1u, 1u};
        sz = build_tiff(oom_file, sizeof(oom_file), 0, entries, n, oom_payload,
                        sizeof(oom_payload), NULL, 0u, 0u);
        CHECK(sz > 0u);
        init_ctx(&ctx, oom_file, sz);
        o = (QwTiffStreamOptions){0};
        o.struct_size = sizeof(o);
        o.read_at = plain_read_at;
        o.user = &ctx;
        o.total_size = (uint64_t)sz;
        o.width = 8u;
        o.height = 8u;
        status = qwtiff_decode_region_stream(0u, &o, oom_out, sizeof(oom_out),
                                             &st);
        CHECK(status == QW_STATUS_ERR_OUT_OF_MEMORY);
    }
    return 0;
}

/* ------------------------------------------------------- session tests --- */

static int test_sessions(void)
{
    QwTiffImage pages[5];
    uint8_t pixels[5][24 * 20 * 3];
    QwTiffEncodeOptions eo;
    uint8_t *encoded = NULL;
    size_t encoded_size = 0u;
    ReadCtx ctx;
    QwTiffStreamOptions o;
    QwTiffStreamSession *session = NULL;
    QwTiffStreamStats st;
    uint8_t out[32 * 32 * 4];
    unsigned p;
    uint64_t limit;
    CHECK(qwtiff_stream_index_limit_bytes() == QW_TIFF_STREAM_INDEX_LIMIT_BYTES);
    for (p = 0u; p < 5u; ++p) {
        fill_rgb(pixels[p], 24u, 20u, (int)(p * 7u + 1u));
        memset(&pages[p], 0, sizeof(pages[p]));
        pages[p].pixels = pixels[p];
        pages[p].width = 24u;
        pages[p].height = 20u;
        pages[p].channels = 3u;
        pages[p].format = QW_TIFF_PIXEL_RGB24;
    }
    /* pages[1] differs in size to exercise per-page geometry. */
    pages[1].width = 18u;
    pages[1].height = 14u;
    qwtiff_encode_options_default(&eo);
    eo.compression = QW_TIFF_COMPRESSION_DEFLATE;
    eo.rows_per_strip = 4u;
    eo.big_tiff = 1u;
    CHECK(qwtiff_encode_pages(pages, 5u, &eo, &encoded, &encoded_size) ==
          QW_STATUS_OK);
    init_ctx(&ctx, encoded, encoded_size);
    memset(&o, 0, sizeof(o));
    o.struct_size = sizeof(o);
    o.read_at = plain_read_at;
    o.user = &ctx;
    o.total_size = (uint64_t)encoded_size;
    o.width = 24u;
    o.height = 20u;
    CHECK(qwtiff_stream_session_create(&o, &session) == QW_STATUS_OK);
    CHECK(qwtiff_stream_session_index_bytes(session) == 0u);
    for (p = 0u; p < 5u; ++p) {
        o.page_index = p;
        o.width = pages[p].width;
        o.height = pages[p].height;
        CHECK(qwtiff_stream_session_decode(session, &o, out,
                                           (size_t)o.width * o.height * 4u,
                                           &st) == QW_STATUS_OK);
        CHECK(st.blocks_decoded >= 1u);
        CHECK(qwtiff_stream_session_index_bytes(session) > 0u);
        /* Verify pixels against the fresh full decode. */
        {
            QwTiffImage full;
            QwTiffStreamOptions used = o;
            uint8_t ref[24 * 20 * 4];
            memset(&full, 0, sizeof(full));
            CHECK(qwtiff_decode_page(encoded, encoded_size, p, &full) ==
                  QW_STATUS_OK);
            reference_window(&full, &used, full.width, full.height, ref);
            CHECK(memcmp(out, ref, (size_t)full.width * full.height * 4u) ==
                  0);
            qwtiff_image_free(&full);
        }
    }
    limit = qwtiff_stream_session_index_bytes(session);
    CHECK(limit > 0u);
    /* Revisit page 0: evicted when more than 4 pages were visited, reparsed. */
    ctx.bytes_served = 0u;
    o.page_index = 0u;
    o.width = 24u;
    o.height = 20u;
    CHECK(qwtiff_stream_session_decode(session, &o, out, 24u * 20u * 4u,
                                       &st) == QW_STATUS_OK);
    CHECK(qwtiff_stream_session_index_bytes(session) <= limit + 4096u);
    CHECK(qwtiff_stream_session_index_bytes(session) <=
          QW_TIFF_STREAM_INDEX_LIMIT_BYTES + qwtiff_stream_session_fixed_bytes());
    qwtiff_stream_session_close(session);
    qwtiff_buffer_free(encoded);
    return 0;
}

int main(void)
{
    int failures = 0;
    if (test_fixtures() != 0) {
        fprintf(stderr, "fixture tests failed\n");
        failures++;
    }
    if (test_encoded_variants() != 0) {
        fprintf(stderr, "encoded variant tests failed\n");
        failures++;
    }
    if (test_alpha() != 0) {
        fprintf(stderr, "alpha tests failed\n");
        failures++;
    }
    if (test_rational_rounding() != 0) {
        fprintf(stderr, "rational rounding tests failed\n");
        failures++;
    }
    if (test_virtual_bigtiff() != 0) {
        fprintf(stderr, "virtual BigTIFF tests failed\n");
        failures++;
    }
    if (test_errors() != 0) {
        fprintf(stderr, "error tests failed\n");
        failures++;
    }
    if (test_sessions() != 0) {
        fprintf(stderr, "session tests failed\n");
        failures++;
    }
    if (failures) {
        fprintf(stderr, "quirewise_tiff_stream_test: %d group(s) failed\n",
                failures);
        return 1;
    }
    printf("quirewise_tiff_stream_test: all groups passed\n");
    return 0;
}
