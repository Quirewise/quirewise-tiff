/* quirewise-tiff writer tests: single/multi-page round trips across byte
 * orders, bit depths, compression schemes, strips/tiles, predictors,
 * orientation, BigTIFF, the historical Image writer defaults and error paths.
 *
 * These tests use only the public quirewise-tiff API. Independent offline
 * cross-checks against ImageMagick/tiffinfo are recorded in the release
 * verification record. */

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

#define VERIFY(cond)                                                         \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            return 0;                                                        \
        }                                                                    \
    } while (0)

static void put16(uint8_t *p, uint16_t value, int big_endian)
{
    if (big_endian) {
        p[0] = (uint8_t)(value >> 8);
        p[1] = (uint8_t)value;
    } else {
        p[0] = (uint8_t)value;
        p[1] = (uint8_t)(value >> 8);
    }
}

static void put32(uint8_t *p, uint32_t value, int big_endian)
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

/* ------------------------------------------------------------ test images --- */

static uint8_t *make_rgb24(uint32_t w, uint32_t h)
{
    uint8_t *pixels = (uint8_t *)malloc((size_t)w * h * 3u);
    uint32_t x;
    uint32_t y;
    if (!pixels) return NULL;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            size_t base = ((size_t)y * w + x) * 3u;
            pixels[base + 0u] = (uint8_t)((x * 11u + y * 5u) % 256u);
            pixels[base + 1u] = (uint8_t)((x * 3u + y * 13u + 40u) % 256u);
            pixels[base + 2u] = (uint8_t)((x * 7u + y * 17u + 80u) % 256u);
        }
    }
    return pixels;
}

static uint8_t *make_gray8(uint32_t w, uint32_t h)
{
    uint8_t *pixels = (uint8_t *)malloc((size_t)w * h);
    uint32_t x;
    uint32_t y;
    if (!pixels) return NULL;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            pixels[(size_t)y * w + x] =
                (uint8_t)((x * 13u + y * 29u) % 256u);
        }
    }
    return pixels;
}

static uint8_t *make_gray16(uint32_t w, uint32_t h)
{
    uint16_t *pixels =
        (uint16_t *)malloc((size_t)w * h * sizeof(uint16_t));
    uint32_t x;
    uint32_t y;
    if (!pixels) return NULL;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            pixels[(size_t)y * w + x] =
                (uint16_t)(((x * 7u + y * 13u) % 256u) * 257u);
        }
    }
    return (uint8_t *)pixels;
}

static uint8_t *make_rgb48(uint32_t w, uint32_t h)
{
    uint16_t *pixels =
        (uint16_t *)malloc((size_t)w * h * 3u * sizeof(uint16_t));
    uint32_t x;
    uint32_t y;
    uint32_t c;
    if (!pixels) return NULL;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            for (c = 0u; c < 3u; ++c) {
                pixels[((size_t)y * w + x) * 3u + c] =
                    (uint16_t)(((x * 11u + y * 5u + c * 40u) % 256u) * 257u);
            }
        }
    }
    return (uint8_t *)pixels;
}

/* The 64x64 pattern used by the historical Image writer test. */
static uint8_t *make_writer_pattern(uint32_t w, uint32_t h)
{
    uint8_t *pixels = (uint8_t *)malloc((size_t)w * h * 3u);
    size_t i;
    if (!pixels) return NULL;
    for (i = 0u; i < (size_t)w * h * 3u; ++i) {
        pixels[i] = (uint8_t)((i / 3u) % 251u);
    }
    return pixels;
}

static uint8_t *make_noise(uint32_t w, uint32_t h, uint32_t seed)
{
    uint8_t *pixels = (uint8_t *)malloc((size_t)w * h * 3u);
    uint32_t state = seed;
    size_t i;
    if (!pixels) return NULL;
    for (i = 0u; i < (size_t)w * h * 3u; ++i) {
        state = state * 1664525u + 1013904223u;
        pixels[i] = (uint8_t)(state >> 24);
    }
    return pixels;
}

static uint8_t *make_bilevel(uint32_t w, uint32_t h)
{
    uint8_t *pixels = (uint8_t *)malloc((size_t)w * h);
    uint32_t x;
    uint32_t y;
    if (!pixels) return NULL;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            int black = x < 2u || x + 2u >= w || y < 2u || y + 2u >= h ||
                        ((x / 8u + y / 8u) % 2u == 0u);
            pixels[(size_t)y * w + x] = black ? 0u : 255u;
        }
    }
    return pixels;
}

/* --------------------------------------------------------- expected pixels --- */

static uint8_t *expected_pixels(const QwTiffImage *image, int bilevel,
                                uint8_t orientation, uint32_t *out_w,
                                uint32_t *out_h, uint32_t *out_channels)
{
    size_t pixels = (size_t)image->width * image->height;
    uint32_t channels;
    uint8_t *base;
    uint8_t *result;
    uint32_t ow;
    uint32_t oh;
    size_t i;
    uint32_t x;
    uint32_t y;

    if (image->format == QW_TIFF_PIXEL_GRAY8 ||
        image->format == QW_TIFF_PIXEL_GRAY16) {
        channels = 1u;
    } else {
        channels = 3u;
    }
    base = (uint8_t *)malloc(pixels * channels);
    if (!base) return NULL;
    if (image->format == QW_TIFF_PIXEL_GRAY8) {
        for (i = 0u; i < pixels; ++i) {
            uint8_t v = image->pixels[i];
            if (bilevel) v = (uint8_t)(v < 128u ? 0u : 255u);
            base[i] = v;
        }
    } else if (image->format == QW_TIFF_PIXEL_RGB24) {
        memcpy(base, image->pixels, pixels * 3u);
    } else {
        const uint16_t *source = (const uint16_t *)(const void *)image->pixels;
        for (i = 0u; i < pixels * channels; ++i) {
            base[i] = (uint8_t)(((unsigned)source[i] * 255u + 32767u) / 65535u);
        }
    }
    ow = orientation >= 5u ? image->height : image->width;
    oh = orientation >= 5u ? image->width : image->height;
    result = (uint8_t *)malloc((size_t)ow * oh * channels);
    if (!result) {
        free(base);
        return NULL;
    }
    for (y = 0u; y < image->height; ++y) {
        for (x = 0u; x < image->width; ++x) {
            uint32_t dx;
            uint32_t dy;
            size_t src = ((size_t)y * image->width + x) * channels;
            size_t dst;
            switch (orientation) {
            case 2: dx = image->width - 1u - x; dy = y; break;
            case 3: dx = image->width - 1u - x; dy = image->height - 1u - y; break;
            case 4: dx = x; dy = image->height - 1u - y; break;
            case 5: dx = y; dy = x; break;
            case 6: dx = image->height - 1u - y; dy = x; break;
            case 7: dx = image->height - 1u - y; dy = image->width - 1u - x; break;
            case 8: dx = y; dy = image->width - 1u - x; break;
            default: dx = x; dy = y; break;
            }
            dst = ((size_t)dy * ow + dx) * channels;
            memcpy(result + dst, base + src, channels);
        }
    }
    free(base);
    *out_w = ow;
    *out_h = oh;
    *out_channels = channels;
    return result;
}

/* ------------------------------------------------------------- case runner --- */

typedef struct CaseSpec {
    const QwTiffImage *pages;
    size_t page_count;
    const QwTiffEncodeOptions *options;
    uint16_t expect_compression;
    uint8_t expect_big_tiff;
    uint8_t expect_big_endian;
    int expect_tiled;
    uint32_t expect_tile_w;
    uint32_t expect_tile_h;
    uint8_t expect_orientation;
    int bilevel;
    size_t max_size; /* 0 = no limit */
} CaseSpec;

static int verify_encoded(const CaseSpec *spec, const uint8_t *encoded,
                          size_t encoded_size)
{
    size_t count = 0u;
    size_t page;
    uint64_t previous_ifd = 0u;
    const QwTiffEncodeOptions *options = spec->options;
    uint8_t orientation = options ? options->orientation : 0u;
    if (orientation == 0u) orientation = 1u;

    VERIFY(qwtiff_probe(encoded, encoded_size) == 1);
    VERIFY(qwtiff_page_count(encoded, encoded_size, &count) == QW_STATUS_OK);
    VERIFY(count == spec->page_count);
    for (page = 0u; page < spec->page_count; ++page) {
        const QwTiffImage *input = &spec->pages[page];
        QwTiffPageInfo info;
        QwTiffImage decoded;
        uint8_t *expected;
        uint32_t ew = 0u;
        uint32_t eh = 0u;
        uint32_t ech = 0u;
        VERIFY(qwtiff_page_info(encoded, encoded_size, page, &info) ==
               QW_STATUS_OK);
        VERIFY(info.decode_supported == 1);
        VERIFY(info.width == input->width);
        VERIFY(info.height == input->height);
        VERIFY(info.orientation == orientation);
        VERIFY(info.compression == spec->expect_compression);
        VERIFY(info.big_tiff == spec->expect_big_tiff);
        VERIFY(info.big_endian == spec->expect_big_endian);
        VERIFY(info.tiled == (uint8_t)spec->expect_tiled);
        if (spec->expect_tiled) {
            VERIFY(info.tile_width == spec->expect_tile_w);
            VERIFY(info.tile_length == spec->expect_tile_h);
        }
        if (spec->expect_orientation) {
            VERIFY(info.orientation == spec->expect_orientation);
        }
        if (page > 0u) {
            VERIFY(info.ifd_offset > previous_ifd);
        }
        previous_ifd = info.ifd_offset;
        if (page + 1u < spec->page_count) {
            QwTiffPageInfo next;
            VERIFY(qwtiff_page_info(encoded, encoded_size, page + 1u, &next) ==
                   QW_STATUS_OK);
            VERIFY(info.next_ifd_offset == next.ifd_offset);
        } else {
            VERIFY(info.next_ifd_offset == 0u);
        }

        expected = expected_pixels(input, spec->bilevel, orientation, &ew, &eh,
                                   &ech);
        VERIFY(expected != NULL);
        memset(&decoded, 0, sizeof(decoded));
        if (qwtiff_decode_page(encoded, encoded_size, page, &decoded) !=
            QW_STATUS_OK) {
            free(expected);
            return 0;
        }
        if (decoded.width != ew || decoded.height != eh ||
            decoded.channels != ech ||
            decoded.format != (ech == 1u ? QW_TIFF_PIXEL_GRAY8
                                         : QW_TIFF_PIXEL_RGB24) ||
            decoded.size != (size_t)ew * eh * ech ||
            memcmp(decoded.pixels, expected, decoded.size) != 0) {
            fprintf(stderr,
                    "round-trip mismatch on page %zu (expected %ux%u ch=%u, "
                    "got %ux%u ch=%u)\n",
                    page, ew, eh, ech, decoded.width, decoded.height,
                    decoded.channels);
            free(expected);
            qwtiff_image_free(&decoded);
            return 0;
        }
        free(expected);
        qwtiff_image_free(&decoded);
        CHECK(decoded.pixels == NULL);
    }
    if (spec->max_size) VERIFY(encoded_size < spec->max_size);
    return 1;
}

static int run_case(const char *name, const CaseSpec *spec)
{
    uint8_t *encoded = NULL;
    size_t encoded_size = 0u;
    QwStatus status = qwtiff_encode_pages(spec->pages, spec->page_count,
                                          spec->options, &encoded,
                                          &encoded_size);
    int ok;
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "FAIL %s: encode status %d\n", name, (int)status);
        return 1;
    }
    ok = verify_encoded(spec, encoded, encoded_size);
    if (!ok) {
        fprintf(stderr, "FAIL %s: verification failed\n", name);
        qwtiff_buffer_free(encoded);
        return 1;
    }
    qwtiff_buffer_free(encoded);
    return 0;
}

/* -------------------------------------------------------------- test cases --- */

static int test_single_page(void)
{
    QwTiffImage rgb;
    QwTiffImage gray;
    QwTiffImage gray16;
    QwTiffImage rgb48;
    QwTiffImage bilevel;
    QwTiffImage pattern;
    QwTiffImage noise;
    QwTiffImage big;
    QwTiffEncodeOptions options;
    CaseSpec spec;
    int failures = 0;

    memset(&rgb, 0, sizeof(rgb));
    rgb.pixels = make_rgb24(24u, 16u);
    rgb.width = 24u;
    rgb.height = 16u;
    rgb.channels = 3u;
    rgb.format = QW_TIFF_PIXEL_RGB24;
    memset(&gray, 0, sizeof(gray));
    gray.pixels = make_gray8(24u, 16u);
    gray.width = 24u;
    gray.height = 16u;
    gray.channels = 1u;
    gray.format = QW_TIFF_PIXEL_GRAY8;
    memset(&gray16, 0, sizeof(gray16));
    gray16.pixels = make_gray16(32u, 24u);
    gray16.width = 32u;
    gray16.height = 24u;
    gray16.channels = 1u;
    gray16.format = QW_TIFF_PIXEL_GRAY16;
    memset(&rgb48, 0, sizeof(rgb48));
    rgb48.pixels = make_rgb48(24u, 16u);
    rgb48.width = 24u;
    rgb48.height = 16u;
    rgb48.channels = 3u;
    rgb48.format = QW_TIFF_PIXEL_RGB48;
    memset(&bilevel, 0, sizeof(bilevel));
    bilevel.pixels = make_bilevel(64u, 48u);
    bilevel.width = 64u;
    bilevel.height = 48u;
    bilevel.channels = 1u;
    bilevel.format = QW_TIFF_PIXEL_GRAY8;
    memset(&pattern, 0, sizeof(pattern));
    pattern.pixels = make_writer_pattern(64u, 64u);
    pattern.width = 64u;
    pattern.height = 64u;
    pattern.channels = 3u;
    pattern.format = QW_TIFF_PIXEL_RGB24;
    memset(&noise, 0, sizeof(noise));
    noise.pixels = make_noise(64u, 64u, 1234u);
    noise.width = 64u;
    noise.height = 64u;
    noise.channels = 3u;
    noise.format = QW_TIFF_PIXEL_RGB24;
    memset(&big, 0, sizeof(big));
    big.pixels = make_noise(128u, 96u, 99u);
    big.width = 128u;
    big.height = 96u;
    big.channels = 3u;
    big.format = QW_TIFF_PIXEL_RGB24;

    if (!rgb.pixels || !gray.pixels || !gray16.pixels || !rgb48.pixels ||
        !bilevel.pixels || !pattern.pixels || !noise.pixels || !big.pixels) {
        failures++;
        goto cleanup;
    }

#define SINGLE(tag, img, opts_expr, comp, bt, be, tiled, tw, th, orient, bival, maxs) \
    do {                                                                       \
        memset(&options, 0, sizeof(options));                                  \
        qwtiff_encode_options_default(&options);                               \
        { opts_expr; }                                                         \
        memset(&spec, 0, sizeof(spec));                                        \
        spec.pages = &(img);                                                   \
        spec.page_count = 1u;                                                  \
        spec.options = &options;                                               \
        spec.expect_compression = (comp);                                      \
        spec.expect_big_tiff = (bt);                                           \
        spec.expect_big_endian = (be);                                         \
        spec.expect_tiled = (tiled);                                           \
        spec.expect_tile_w = (tw);                                             \
        spec.expect_tile_h = (th);                                             \
        spec.expect_orientation = (orient);                                    \
        spec.bilevel = (bival);                                                \
        spec.max_size = (maxs);                                                \
        failures += run_case(tag, &spec);                                      \
    } while (0)

    SINGLE("rgb24-none", rgb, options.compression = QW_TIFF_COMPRESSION_NONE,
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-deflate", rgb,
           options.compression = QW_TIFF_COMPRESSION_DEFLATE,
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-packbits", rgb,
           options.compression = QW_TIFF_COMPRESSION_PACKBITS,
           QW_TIFF_COMPRESSION_PACKBITS, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-lzw", rgb, options.compression = QW_TIFF_COMPRESSION_LZW,
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
    /* This gradient does not shrink under Deflate, so auto keeps NONE. */
    SINGLE("rgb24-auto", rgb, (void)0, QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0,
           0, 1, 0, 0);
    SINGLE("rgb24-deflate-pred2", rgb,
           { options.compression = QW_TIFF_COMPRESSION_DEFLATE; options.predictor = 2u; },
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-lzw-pred2", rgb,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; },
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-be-none", rgb,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.big_endian = 1u; },
           QW_TIFF_COMPRESSION_NONE, 0, 1, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-be-lzw-pred2", rgb,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; options.big_endian = 1u; },
           QW_TIFF_COMPRESSION_LZW, 0, 1, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-bigtiff-none", rgb,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.big_tiff = 1u; },
           QW_TIFF_COMPRESSION_NONE, 1, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-bigtiff-lzw-pred2", rgb,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; options.big_tiff = 1u; },
           QW_TIFF_COMPRESSION_LZW, 1, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-rows5-none", rgb,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.rows_per_strip = 5u; },
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-rows5-deflate", rgb,
           { options.compression = QW_TIFF_COMPRESSION_DEFLATE; options.rows_per_strip = 5u; },
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb24-tile8-none", rgb,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.tile_width = 8u; options.tile_length = 8u; },
           QW_TIFF_COMPRESSION_NONE, 0, 0, 1, 8, 8, 1, 0, 0);
    SINGLE("rgb24-tile8-lzw-pred2", rgb,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; options.tile_width = 8u; options.tile_length = 8u; },
           QW_TIFF_COMPRESSION_LZW, 0, 0, 1, 8, 8, 1, 0, 0);
    SINGLE("rgb24-tile16-deflate", rgb,
           { options.compression = QW_TIFF_COMPRESSION_DEFLATE; options.tile_width = 16u; options.tile_length = 16u; },
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 1, 16, 16, 1, 0, 0);
    SINGLE("rgb24-orient3", rgb,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.orientation = 3u; },
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 3, 0, 0);
    SINGLE("rgb24-orient6", rgb,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.orientation = 6u; },
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 6, 0, 0);

    SINGLE("gray8-none", gray,
           options.compression = QW_TIFF_COMPRESSION_NONE,
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray8-deflate", gray,
           options.compression = QW_TIFF_COMPRESSION_DEFLATE,
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray8-packbits", gray,
           options.compression = QW_TIFF_COMPRESSION_PACKBITS,
           QW_TIFF_COMPRESSION_PACKBITS, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray8-lzw", gray, options.compression = QW_TIFF_COMPRESSION_LZW,
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray8-tile8", gray,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.tile_width = 8u; options.tile_length = 8u; },
           QW_TIFF_COMPRESSION_NONE, 0, 0, 1, 8, 8, 1, 0, 0);

    SINGLE("gray16-none", gray16,
           options.compression = QW_TIFF_COMPRESSION_NONE,
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray16-deflate", gray16,
           options.compression = QW_TIFF_COMPRESSION_DEFLATE,
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray16-lzw-pred2", gray16,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; },
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("gray16-be-none", gray16,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.big_endian = 1u; },
           QW_TIFF_COMPRESSION_NONE, 0, 1, 0, 0, 0, 1, 0, 0);
    SINGLE("gray16-bigtiff-lzw-pred2", gray16,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; options.big_tiff = 1u; },
           QW_TIFF_COMPRESSION_LZW, 1, 0, 0, 0, 0, 1, 0, 0);

    SINGLE("rgb48-none", rgb48,
           options.compression = QW_TIFF_COMPRESSION_NONE,
           QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb48-lzw-pred2", rgb48,
           { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; },
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb48-be-deflate-pred2", rgb48,
           { options.compression = QW_TIFF_COMPRESSION_DEFLATE; options.predictor = 2u; options.big_endian = 1u; },
           QW_TIFF_COMPRESSION_DEFLATE, 0, 1, 0, 0, 0, 1, 0, 0);
    SINGLE("rgb48-bigtiff-none", rgb48,
           { options.compression = QW_TIFF_COMPRESSION_NONE; options.big_tiff = 1u; },
           QW_TIFF_COMPRESSION_NONE, 1, 0, 0, 0, 0, 1, 0, 0);

    SINGLE("bilevel-g4", bilevel,
           options.compression = QW_TIFF_COMPRESSION_CCITT_G4,
           QW_TIFF_COMPRESSION_CCITT_G4, 0, 0, 0, 0, 0, 1, 1, 0);
    SINGLE("bilevel-g3-1d", bilevel,
           options.compression = QW_TIFF_COMPRESSION_CCITT_G3,
           QW_TIFF_COMPRESSION_CCITT_G3, 0, 0, 0, 0, 0, 1, 1, 0);
    SINGLE("bilevel-g3-2d", bilevel,
           { options.compression = QW_TIFF_COMPRESSION_CCITT_G3; options.g3_two_dimensional = 1u; },
           QW_TIFF_COMPRESSION_CCITT_G3, 0, 0, 0, 0, 0, 1, 1, 0);
    SINGLE("bilevel-g4-rows16", bilevel,
           { options.compression = QW_TIFF_COMPRESSION_CCITT_G4; options.rows_per_strip = 16u; },
           QW_TIFF_COMPRESSION_CCITT_G4, 0, 0, 0, 0, 0, 1, 1, 0);

    /* Historical Image writer defaults: auto Deflate on a compressible image,
     * uncompressed on incompressible noise. */
    SINGLE("pattern64-auto", pattern, (void)0, QW_TIFF_COMPRESSION_DEFLATE, 0, 0,
           0, 0, 0, 1, 0, 64u * 64u * 3u);
    SINGLE("pattern64-rows5-auto", pattern, options.rows_per_strip = 5u,
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0,
           64u * 64u * 3u);
    SINGLE("pattern64-deflate", pattern,
           options.compression = QW_TIFF_COMPRESSION_DEFLATE,
           QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0, 64u * 64u * 3u);
    SINGLE("noise64-auto", noise, (void)0, QW_TIFF_COMPRESSION_NONE, 0, 0, 0,
           0, 0, 1, 0, 0);
    SINGLE("big-lzw", big, options.compression = QW_TIFF_COMPRESSION_LZW,
           QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0, 0);
#undef SINGLE

    {
        /* 1x1 and odd-size frames, including a tile larger than the image. */
        QwTiffImage tiny;
        QwTiffImage odd;
        uint8_t tiny_pixel = 77u;
        uint8_t *odd_pixels = make_rgb24(3u, 2u);
        memset(&tiny, 0, sizeof(tiny));
        tiny.pixels = &tiny_pixel;
        tiny.width = 1u;
        tiny.height = 1u;
        tiny.channels = 1u;
        tiny.format = QW_TIFF_PIXEL_GRAY8;
        if (!odd_pixels) {
            failures++;
            goto cleanup;
        }
        memset(&odd, 0, sizeof(odd));
        odd.pixels = odd_pixels;
        odd.width = 3u;
        odd.height = 2u;
        odd.channels = 3u;
        odd.format = QW_TIFF_PIXEL_RGB24;
        memset(&options, 0, sizeof(options));
        qwtiff_encode_options_default(&options);
        options.compression = QW_TIFF_COMPRESSION_NONE;
        memset(&spec, 0, sizeof(spec));
        spec.pages = &tiny;
        spec.page_count = 1u;
        spec.options = &options;
        spec.expect_compression = QW_TIFF_COMPRESSION_NONE;
        spec.expect_orientation = 1u;
        failures += run_case("tiny-1x1-gray8", &spec);
        options.compression = QW_TIFF_COMPRESSION_DEFLATE;
        options.predictor = 2u;
        options.tile_width = 4u;
        options.tile_length = 4u;
        memset(&spec, 0, sizeof(spec));
        spec.pages = &odd;
        spec.page_count = 1u;
        spec.options = &options;
        spec.expect_compression = QW_TIFF_COMPRESSION_DEFLATE;
        spec.expect_tiled = 1;
        spec.expect_tile_w = 4u;
        spec.expect_tile_h = 4u;
        spec.expect_orientation = 1u;
        failures += run_case("odd-3x2-tile4", &spec);
        free(odd_pixels);
    }

cleanup:
    free(rgb.pixels);
    free(gray.pixels);
    free(gray16.pixels);
    free(rgb48.pixels);
    free(bilevel.pixels);
    free(pattern.pixels);
    free(noise.pixels);
    free(big.pixels);
    return failures == 0 ? 0 : 1;
}

static int test_multi_page(void)
{
    QwTiffImage pages[3];
    QwTiffImage gray_pages[2];
    QwTiffEncodeOptions options;
    CaseSpec spec;
    int failures = 0;

    memset(pages, 0, sizeof(pages));
    pages[0].pixels = make_rgb24(24u, 16u);
    pages[0].width = 24u;
    pages[0].height = 16u;
    pages[0].channels = 3u;
    pages[0].format = QW_TIFF_PIXEL_RGB24;
    pages[1].pixels = make_gray8(16u, 12u);
    pages[1].width = 16u;
    pages[1].height = 12u;
    pages[1].channels = 1u;
    pages[1].format = QW_TIFF_PIXEL_GRAY8;
    pages[2].pixels = make_rgb48(8u, 8u);
    pages[2].width = 8u;
    pages[2].height = 8u;
    pages[2].channels = 3u;
    pages[2].format = QW_TIFF_PIXEL_RGB48;
    memset(gray_pages, 0, sizeof(gray_pages));
    gray_pages[0].pixels = make_gray8(16u, 12u);
    gray_pages[0].width = 16u;
    gray_pages[0].height = 12u;
    gray_pages[0].channels = 1u;
    gray_pages[0].format = QW_TIFF_PIXEL_GRAY8;
    gray_pages[1].pixels = make_gray8(24u, 16u);
    gray_pages[1].width = 24u;
    gray_pages[1].height = 16u;
    gray_pages[1].channels = 1u;
    gray_pages[1].format = QW_TIFF_PIXEL_GRAY8;

    if (!pages[0].pixels || !pages[1].pixels || !pages[2].pixels ||
        !gray_pages[0].pixels || !gray_pages[1].pixels) {
        failures++;
        goto cleanup;
    }
    /* Distinct first pixels tagged into the three pages so order is visible. */
    pages[0].pixels[0] = 255u;
    pages[0].pixels[1] = 0u;
    pages[0].pixels[2] = 0u;
    pages[1].pixels[0] = 0u;
    pages[1].pixels[1] = 255u;
    {
        uint16_t *p48 = (uint16_t *)(void *)pages[2].pixels;
        p48[0] = 0u;
        p48[1] = 0u;
        p48[2] = 65535u;
    }

#define MULTI(tag, array, count, opts_expr, comp, bt, be, tiled, tw, th, orient, bival) \
    do {                                                                        \
        memset(&options, 0, sizeof(options));                                   \
        qwtiff_encode_options_default(&options);                                \
        { opts_expr; }                                                          \
        memset(&spec, 0, sizeof(spec));                                         \
        spec.pages = (array);                                                   \
        spec.page_count = (count);                                              \
        spec.options = &options;                                                \
        spec.expect_compression = (comp);                                       \
        spec.expect_big_tiff = (bt);                                            \
        spec.expect_big_endian = (be);                                          \
        spec.expect_tiled = (tiled);                                            \
        spec.expect_tile_w = (tw);                                              \
        spec.expect_tile_h = (th);                                              \
        spec.expect_orientation = (orient);                                     \
        spec.bilevel = (bival);                                                 \
        failures += run_case(tag, &spec);                                       \
    } while (0)

    MULTI("mp-none", pages, 3u, options.compression = QW_TIFF_COMPRESSION_NONE,
          QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0);
    MULTI("mp-deflate", pages, 3u,
          options.compression = QW_TIFF_COMPRESSION_DEFLATE,
          QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 0, 0, 0, 1, 0);
    MULTI("mp-lzw", pages, 3u, options.compression = QW_TIFF_COMPRESSION_LZW,
          QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0);
    MULTI("mp-packbits", pages, 3u,
          options.compression = QW_TIFF_COMPRESSION_PACKBITS,
          QW_TIFF_COMPRESSION_PACKBITS, 0, 0, 0, 0, 0, 1, 0);
    MULTI("mp-lzw-pred2", pages, 3u,
          { options.compression = QW_TIFF_COMPRESSION_LZW; options.predictor = 2u; },
          QW_TIFF_COMPRESSION_LZW, 0, 0, 0, 0, 0, 1, 0);
    MULTI("mp-tile8", pages, 3u,
          { options.compression = QW_TIFF_COMPRESSION_DEFLATE; options.tile_width = 8u; options.tile_length = 8u; },
          QW_TIFF_COMPRESSION_DEFLATE, 0, 0, 1, 8, 8, 1, 0);
    MULTI("mp-be-none", pages, 3u,
          { options.compression = QW_TIFF_COMPRESSION_NONE; options.big_endian = 1u; },
          QW_TIFF_COMPRESSION_NONE, 0, 1, 0, 0, 0, 1, 0);
    MULTI("mp-bigtiff-lzw", pages, 3u,
          { options.compression = QW_TIFF_COMPRESSION_LZW; options.big_tiff = 1u; },
          QW_TIFF_COMPRESSION_LZW, 1, 0, 0, 0, 0, 1, 0);
    MULTI("mp-g4", gray_pages, 2u,
          options.compression = QW_TIFF_COMPRESSION_CCITT_G4,
          QW_TIFF_COMPRESSION_CCITT_G4, 0, 0, 0, 0, 0, 1, 1);
    MULTI("mp-g3-2d", gray_pages, 2u,
          { options.compression = QW_TIFF_COMPRESSION_CCITT_G3; options.g3_two_dimensional = 1u; },
          QW_TIFF_COMPRESSION_CCITT_G3, 0, 0, 0, 0, 0, 1, 1);
    MULTI("mp-rows5-none", pages, 3u,
          { options.compression = QW_TIFF_COMPRESSION_NONE; options.rows_per_strip = 5u; },
          QW_TIFF_COMPRESSION_NONE, 0, 0, 0, 0, 0, 1, 0);
#undef MULTI

    /* Verify page order by decoding each page of the no-compression file. */
    {
        uint8_t *encoded = NULL;
        size_t encoded_size = 0u;
        size_t page;
        memset(&options, 0, sizeof(options));
        qwtiff_encode_options_default(&options);
        options.compression = QW_TIFF_COMPRESSION_NONE;
        CHECK(qwtiff_encode_pages(pages, 3u, &options, &encoded,
                                  &encoded_size) == QW_STATUS_OK);
        for (page = 0u; page < 3u; ++page) {
            QwTiffImage decoded;
            CHECK(qwtiff_decode_page(encoded, encoded_size, page, &decoded) ==
                  QW_STATUS_OK);
            CHECK(decoded.page_index == page);
            CHECK(decoded.page_count == 3u);
            if (page == 0u) CHECK(decoded.pixels[0] == 255u);
            if (page == 1u) CHECK(decoded.pixels[0] == 0u);
            if (page == 2u) CHECK(decoded.pixels[2] == 255u);
            qwtiff_image_free(&decoded);
        }
        qwtiff_buffer_free(encoded);
    }

cleanup:
    {
        size_t i;
        for (i = 0u; i < 3u; ++i) free(pages[i].pixels);
        for (i = 0u; i < 2u; ++i) free(gray_pages[i].pixels);
    }
    return failures == 0 ? 0 : 1;
}

static int test_errors(void)
{
    QwTiffImage image;
    QwTiffEncodeOptions options;
    uint8_t *out = (uint8_t *)0x1;
    size_t out_size = 99u;
    uint8_t pixel = 0u;
    uint8_t rgb[12] = {0};

    memset(&image, 0, sizeof(image));
    image.pixels = &pixel;
    image.width = 1u;
    image.height = 1u;
    image.channels = 1u;
    image.format = QW_TIFF_PIXEL_GRAY8;
    qwtiff_encode_options_default(&options);

    CHECK(qwtiff_encode_image(NULL, NULL, &out, &out_size) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(out == NULL && out_size == 0u);
    out = (uint8_t *)0x1;
    out_size = 99u;
    CHECK(qwtiff_encode_pages(NULL, 1u, NULL, &out, &out_size) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(out == NULL && out_size == 0u);
    out = (uint8_t *)0x1;
    out_size = 99u;
    CHECK(qwtiff_encode_pages(&image, 0u, NULL, &out, &out_size) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(out == NULL && out_size == 0u);
    CHECK(qwtiff_encode_image(&image, NULL, NULL, &out_size) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);

    /* Invalid option fields. */
#define BAD_OPT(field, value, want)                                          \
    do {                                                                     \
        qwtiff_encode_options_default(&options);                             \
        options.field = (value);                                             \
        out = (uint8_t *)0x1;                                                \
        out_size = 99u;                                                      \
        CHECK(qwtiff_encode_image(&image, &options, &out, &out_size) ==      \
              (want));                                                       \
        CHECK(out == NULL && out_size == 0u);                                \
    } while (0)
    BAD_OPT(reserved0, 1u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(reserved1, 1u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(big_endian, 2u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(big_tiff, 2u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(orientation, 9u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(predictor, 4u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(predictor, 3u, QW_STATUS_ERR_UNSUPPORTED);
    BAD_OPT(g3_two_dimensional, 2u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(compression, QW_TIFF_COMPRESSION_JPEG, QW_STATUS_ERR_UNSUPPORTED);
    BAD_OPT(compression, QW_TIFF_COMPRESSION_JPEG_OLD,
            QW_STATUS_ERR_UNSUPPORTED);
    BAD_OPT(compression, QW_TIFF_COMPRESSION_DEFLATE_OLD,
            QW_STATUS_ERR_UNSUPPORTED);
    BAD_OPT(compression, 99u, QW_STATUS_ERR_UNSUPPORTED);
    BAD_OPT(tile_width, 8u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(tile_length, 8u, QW_STATUS_ERR_INVALID_ARGUMENT);
    BAD_OPT(rows_per_strip, 40000u, QW_STATUS_ERR_RESOURCE_LIMIT);
    {
        qwtiff_encode_options_default(&options);
        options.tile_width = 40000u;
        options.tile_length = 40000u;
        out = (uint8_t *)0x1;
        out_size = 99u;
        CHECK(qwtiff_encode_image(&image, &options, &out, &out_size) ==
              QW_STATUS_ERR_RESOURCE_LIMIT);
        CHECK(out == NULL && out_size == 0u);
    }
    {
        qwtiff_encode_options_default(&options);
        options.compression = QW_TIFF_COMPRESSION_PACKBITS;
        options.predictor = 2u;
        out = (uint8_t *)0x1;
        out_size = 99u;
        CHECK(qwtiff_encode_image(&image, &options, &out, &out_size) ==
              QW_STATUS_ERR_UNSUPPORTED);
        CHECK(out == NULL && out_size == 0u);
    }
#undef BAD_OPT

    /* Invalid image descriptions. */
    {
        QwTiffImage bad = image;
        bad.pixels = NULL;
        out = (uint8_t *)0x1;
        out_size = 99u;
        CHECK(qwtiff_encode_image(&bad, NULL, &out, &out_size) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = image;
        bad.width = 0u;
        CHECK(qwtiff_encode_image(&bad, NULL, &out, &out_size) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = image;
        bad.width = 40000u;
        CHECK(qwtiff_encode_image(&bad, NULL, &out, &out_size) ==
              QW_STATUS_ERR_RESOURCE_LIMIT);
        bad = image;
        bad.channels = 3u;
        CHECK(qwtiff_encode_image(&bad, NULL, &out, &out_size) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        bad = image;
        bad.format = 42;
        CHECK(qwtiff_encode_image(&bad, NULL, &out, &out_size) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
        CHECK(out == NULL && out_size == 0u);
    }
    /* G3 requires GRAY8; tiled CCITT is not supported. */
    {
        QwTiffImage rgb_image;
        memset(&rgb_image, 0, sizeof(rgb_image));
        rgb_image.pixels = rgb;
        rgb_image.width = 2u;
        rgb_image.height = 2u;
        rgb_image.channels = 3u;
        rgb_image.format = QW_TIFF_PIXEL_RGB24;
        qwtiff_encode_options_default(&options);
        options.compression = QW_TIFF_COMPRESSION_CCITT_G4;
        out = (uint8_t *)0x1;
        out_size = 99u;
        CHECK(qwtiff_encode_image(&rgb_image, &options, &out, &out_size) ==
              QW_STATUS_ERR_UNSUPPORTED);
        CHECK(out == NULL && out_size == 0u);
        qwtiff_encode_options_default(&options);
        options.compression = QW_TIFF_COMPRESSION_CCITT_G4;
        options.tile_width = 8u;
        options.tile_length = 8u;
        out = (uint8_t *)0x1;
        out_size = 99u;
        CHECK(qwtiff_encode_image(&image, &options, &out, &out_size) ==
              QW_STATUS_ERR_UNSUPPORTED);
        CHECK(out == NULL && out_size == 0u);
    }
    /* Default options helper. */
    {
        QwTiffEncodeOptions defaults;
        memset(&defaults, 0xAA, sizeof(defaults));
        qwtiff_encode_options_default(&defaults);
        CHECK(defaults.compression == 0u);
        CHECK(defaults.predictor == 1u);
        CHECK(defaults.orientation == 1u);
        CHECK(defaults.big_endian == 0u && defaults.big_tiff == 0u);
        CHECK(defaults.rows_per_strip == 0u);
        CHECK(defaults.tile_width == 0u && defaults.tile_length == 0u);
        qwtiff_encode_options_default(NULL);
    }
    return 0;
}

int main(void)
{
    int failures = 0;
    failures += test_single_page();
    failures += test_multi_page();
    failures += test_errors();
    if (failures != 0) {
        fprintf(stderr, "quirewise_tiff_encode_test: %d failure(s)\n",
                failures);
        return 1;
    }
    puts("quirewise_tiff_encode_test: ok");
    return 0;
}
