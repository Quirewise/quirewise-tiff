/* quirewise-tiff read tests: probe, directory chain, page info, decode of
 * the 19 corpus fixtures plus extras, references, crafted subsets and
 * malformed inputs. */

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

static const char *data_dir(void)
{
    const char *from_env = getenv("QW_TIFF_DATA_DIR");
    return from_env && *from_env ? from_env : "tests/data";
}

static char *join_path(const char *a, const char *b, const char *c)
{
    size_t length = strlen(a) + strlen(b) + strlen(c) + 4u;
    char *path = (char *)malloc(length);
    if (!path) return NULL;
    if (c) {
        snprintf(path, length, "%s/%s/%s", a, b, c);
    } else {
        snprintf(path, length, "%s/%s", a, b);
    }
    return path;
}

static uint8_t *load_file(const char *path, size_t *out_size)
{
    FILE *file = fopen(path, "rb");
    long length;
    uint8_t *data;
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
    *out_size = (size_t)length;
    return data;
}

static uint8_t *load_data(const char *subdir, const char *name, size_t *size)
{
    char *path = join_path(data_dir(), subdir, name);
    uint8_t *data;
    if (!path) return NULL;
    data = load_file(path, size);
    free(path);
    return data;
}

/* ------------------------------------------------------------- fixtures --- */

typedef struct ReadCase {
    const char *subdir;
    const char *name;
    const char *ref; /* file under refs/, NULL for the JPEG-table uniform case */
    uint32_t width;
    uint32_t height;
    int gray;
    unsigned tolerance;
    int pages;
} ReadCase;

static const ReadCase read_cases[] = {
    {"ci/image", "bigtiff_rgb_24x16.tif", "bigtiff_rgb_24x16.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_cmyk_jpeg_16x12.tif", "tiff_cmyk_jpeg_16x12.tif.rgb24",
     16, 12, 0, 1, 1},
    {"ci/image", "tiff_cmyk16_16x12.tif", "tiff_cmyk16_16x12.tif.rgb24", 16,
     12, 0, 1, 1},
    {"ci/image", "tiff_cmyk8_16x12.tif", "tiff_cmyk8_16x12.tif.rgb24", 16, 12,
     0, 1, 1},
    {"ci/image", "tiff_float32_16x12.tif", "tiff_float32_16x12.tif.rgb24", 16,
     12, 0, 0, 1},
    {"ci/image", "tiff_g3_64x48.tif", "tiff_g3_64x48.tif.rgb24", 64, 48, 1, 0,
     1},
    {"ci/image", "tiff_g32d_64x48.tif", "tiff_g32d_64x48.tif.rgb24", 64, 48, 1,
     0, 1},
    {"ci/image", "tiff_g4_64x48.tif", "tiff_g4_64x48.tif.rgb24", 64, 48, 1, 0,
     1},
    {"ci/image", "tiff_gray_float_16x12.tif",
     "tiff_gray_float_16x12.tif.rgb24", 16, 12, 1, 0, 1},
    {"ci/image", "tiff_multipage_24x16.tif", NULL, 24, 16, 0, 0, 2},
    {"ci/image", "tiff_orient3_24x16.tif", "tiff_orient3_24x16.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_orient6_24x16.tif", "tiff_orient6_24x16.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_pred3_be_32f.tif", "tiff_pred3_be_32f.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_pred3_lzw_16f.tif", "tiff_pred3_lzw_16f.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_pred3_lzw_32f.tif", "tiff_pred3_lzw_32f.tif.rgb24", 16,
     12, 0, 0, 1},
    {"ci/image", "tiff_pred3_lzw_64f.tif", "tiff_pred3_lzw_64f.tif.rgb24", 24,
     16, 0, 0, 1},
    {"ci/image", "tiff_tiled_16x12.tif", "tiff_tiled_16x12.tif.rgb24", 16, 12,
     0, 0, 1},
    {"ci/image", "tiff_u32_24x16.tif", "tiff_u32_24x16.tif.rgb24", 24, 16, 0,
     0, 1},
    {"ci/image", "tiff_ycbcr_24x16.tif", "tiff_ycbcr_24x16.tif.rgb24", 24, 16,
     0, 0, 1},
    {"extra", "tiff_pred3_gray_32f.tif", "tiff_pred3_gray_32f.tif.rgb24", 24,
     16, 1, 0, 1},
    {"extra", "tiff_pred3_zip_32f.tif", "tiff_pred3_zip_32f.tif.rgb24", 24,
     16, 0, 0, 1},
    {"extra", "jpeg_compressed_8x8.tif", NULL, 8, 8, 0, 8, 1},
    {"extra", "packbits_rgb_24x16.tif", "packbits_rgb_24x16.tif.rgb24", 24,
     16, 0, 0, 1},
    {"extra", "palette4_16x12.tif", "palette4_16x12.tif.rgb24", 16, 12, 0, 0,
     1},
    {"extra", "gray4_16x12.tif", "gray4_16x12.tif.rgb24", 16, 12, 1, 0, 1},
};

static int test_identity(void)
{
    CHECK(qwtiff_abi_version() == QUIREWISE_TIFF_ABI_VERSION);
    CHECK(qwtiff_abi_version() == 1u);
    CHECK(qwtiff_version_string() != NULL);
    CHECK(strcmp(qwtiff_version_string(), "0.10.1") == 0);
    CHECK(qwtiff_probe("", 0) == 0);
    CHECK(qwtiff_probe(NULL, 10) == 0);
    return 0;
}

static int compare_pixels(const QwTiffImage *image, const uint8_t *reference,
                          int expect_gray, unsigned tolerance)
{
    size_t pixels = (size_t)image->width * image->height;
    size_t index;
    if (expect_gray && image->format != QW_TIFF_PIXEL_GRAY8) return 0;
    if (!expect_gray && image->format != QW_TIFF_PIXEL_RGB24) return 0;
    if (image->size != pixels * (size_t)image->channels) return 0;
    for (index = 0; index < pixels; ++index) {
        unsigned r;
        unsigned g;
        unsigned b;
        if (image->format == QW_TIFF_PIXEL_GRAY8) {
            r = g = b = image->pixels[index];
        } else {
            r = image->pixels[index * 3u];
            g = image->pixels[index * 3u + 1u];
            b = image->pixels[index * 3u + 2u];
        }
        if (abs((int)r - (int)reference[index * 3u]) > (int)tolerance ||
            abs((int)g - (int)reference[index * 3u + 1u]) > (int)tolerance ||
            abs((int)b - (int)reference[index * 3u + 2u]) > (int)tolerance) {
            return 0;
        }
    }
    return 1;
}

static int test_fixtures(void)
{
    size_t i;
    for (i = 0u; i < sizeof(read_cases) / sizeof(read_cases[0]); ++i) {
        const ReadCase *test = &read_cases[i];
        size_t size = 0u;
        uint8_t *data = load_data(test->subdir, test->name, &size);
        size_t count = 0u;
        size_t page;
        CHECK(data != NULL);
        CHECK(qwtiff_probe(data, size) == 1);
        CHECK(qwtiff_page_count(data, size, &count) == QW_STATUS_OK);
        CHECK(count == (size_t)test->pages);
        for (page = 0u; page < count; ++page) {
            QwTiffPageInfo info;
            QwTiffImage image;
            uint32_t expected_w;
            uint32_t expected_h;
            memset(&info, 0, sizeof(info));
            CHECK(qwtiff_page_info(data, size, page, &info) == QW_STATUS_OK);
            CHECK(info.decode_supported == 1);
            CHECK(info.decode_status == QW_STATUS_OK);
            CHECK(info.width == test->width);
            CHECK(info.height == test->height);
            expected_w = info.orientation >= 5u ? test->height : test->width;
            expected_h = info.orientation >= 5u ? test->width : test->height;
            CHECK(info.output_width == expected_w);
            CHECK(info.output_height == expected_h);
            if (strcmp(test->name, "bigtiff_rgb_24x16.tif") == 0) {
                CHECK(info.big_tiff == 1);
                CHECK(info.big_endian == 0);
            }
            if (strcmp(test->name, "tiff_pred3_be_32f.tif") == 0) {
                CHECK(info.big_endian == 1);
                CHECK(info.predictor == 3);
            }
            if (strcmp(test->name, "tiff_orient3_24x16.tif") == 0) {
                CHECK(info.orientation == 3);
            }
            if (strcmp(test->name, "tiff_orient6_24x16.tif") == 0) {
                CHECK(info.orientation == 6);
            }
            if (strcmp(test->name, "tiff_tiled_16x12.tif") == 0) {
                CHECK(info.tiled == 1);
                CHECK(info.tile_width == 16 && info.tile_length == 16);
            }
            if (strcmp(test->name, "tiff_multipage_24x16.tif") == 0) {
                CHECK(info.bits_per_sample == 16);
                CHECK(info.next_ifd_offset != 0 || page == 1u);
            }

            memset(&image, 0, sizeof(image));
            CHECK(qwtiff_decode_page(data, size, page, &image) ==
                  QW_STATUS_OK);
            CHECK(image.width == expected_w);
            CHECK(image.height == expected_h);
            CHECK(image.page_index == page);
            CHECK(image.page_count == count);
            CHECK(image.orientation == info.orientation);
            if (test->ref != NULL) {
                char ref_name[128];
                size_t ref_size = 0u;
                uint8_t *reference;
                snprintf(ref_name, sizeof(ref_name), "%s", test->ref);
                reference = load_data("refs", ref_name, &ref_size);
                CHECK(reference != NULL);
                CHECK(ref_size ==
                      (size_t)expected_w * expected_h * 3u);
                if (!compare_pixels(&image, reference, test->gray,
                                    test->tolerance)) {
                    fprintf(stderr, "pixel mismatch: %s page %zu\n",
                            test->name, page);
                    free(reference);
                    qwtiff_image_free(&image);
                    free(data);
                    return 1;
                }
                free(reference);
            } else if (strcmp(test->name, "jpeg_compressed_8x8.tif") == 0) {
                size_t pixel;
                CHECK(image.format == QW_TIFF_PIXEL_RGB24);
                for (pixel = 0u; pixel < 64u; ++pixel) {
                    CHECK(abs((int)image.pixels[pixel * 3u] - 128) <= 8);
                    CHECK(abs((int)image.pixels[pixel * 3u + 1u] - 64) <= 8);
                    CHECK(abs((int)image.pixels[pixel * 3u + 2u] - 32) <= 8);
                }
            } else if (strcmp(test->name, "tiff_multipage_24x16.tif") == 0) {
                char ref_name[128];
                size_t ref_size = 0u;
                uint8_t *reference;
                snprintf(ref_name, sizeof(ref_name),
                         "tiff_multipage_24x16.tif.p%zu.rgb24", page);
                reference = load_data("refs", ref_name, &ref_size);
                CHECK(reference != NULL);
                CHECK(ref_size == 24u * 16u * 3u);
                CHECK(compare_pixels(&image, reference, 0, 0));
                if (page == 0u) {
                    CHECK(image.pixels[0] == 255u &&
                          image.pixels[1] == 0u && image.pixels[2] == 0u);
                } else {
                    CHECK(image.pixels[0] == 0u &&
                          image.pixels[1] == 128u &&
                          image.pixels[2] == 0u);
                }
                free(reference);
            }
            qwtiff_image_free(&image);
            CHECK(image.pixels == NULL);
            CHECK(image.size == 0u);
        }
        free(data);
    }
    return 0;
}

/* --------------------------------------------------- crafted TIFF builder --- */

typedef struct RawEntry {
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    uint32_t value; /* 0xFFFFFFFF: strip offset; 0xFFFFFFFE: extra blob */
} RawEntry;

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

/*
 * Builds a small single-IFD TIFF. Payload (the strip) follows the IFD; the
 * 0xFFFFFFFF strip-offset entry and the 0xFFFFFFFE extra-blob entry are
 * resolved by the builder. next_ifd is written as the next-directory pointer.
 */
static size_t build_tiff(uint8_t *out, size_t capacity, int big_endian,
                         RawEntry *entries, size_t entry_count,
                         const uint8_t *payload, size_t payload_size,
                         const uint8_t *extra, size_t extra_size,
                         uint32_t next_ifd)
{
    size_t ifd_offset = 8u;
    size_t ifd_size = 2u + entry_count * 12u + 4u;
    size_t payload_offset = ifd_offset + ifd_size;
    size_t extra_offset = payload_offset + payload_size;
    size_t total;
    size_t i;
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
            /* SHORT scalars are left-justified in the value slot. */
            put16(entry + 8u, (uint16_t)entries[i].value, big_endian);
            put16(entry + 10u, 0u, big_endian);
        } else {
            put32(entry + 8u, entries[i].value, big_endian);
        }
    }
    put32(out + ifd_offset + 2u + entry_count * 12u, next_ifd, big_endian);
    if (payload_size) memcpy(out + payload_offset, payload, payload_size);
    if (extra_size) memcpy(out + extra_offset, extra, extra_size);
    return total;
}

static RawEntry base_entries[16];

static size_t make_simple_tiff(uint8_t *out, size_t capacity, int big_endian,
                               uint32_t width, uint32_t height, uint16_t bits,
                               uint16_t samples, uint16_t photometric,
                               uint16_t compression, uint16_t orientation,
                               uint16_t planar, uint16_t fill_order,
                               const uint8_t *payload, size_t payload_size,
                               uint32_t strip_offset_override,
                               uint32_t strip_count_override,
                               uint32_t extra_sample_type,
                               uint32_t next_ifd)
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
    e[n++] = (RawEntry){273u, 4u, 1u,
                        strip_offset_override ? strip_offset_override
                                              : 0xFFFFFFFFu};
    e[n++] = (RawEntry){274u, 3u, 1u, orientation};
    e[n++] = (RawEntry){277u, 3u, 1u, samples};
    e[n++] = (RawEntry){278u, 4u, 1u, height};
    e[n++] = (RawEntry){279u, 4u, 1u,
                        strip_count_override ? strip_count_override
                                             : (uint32_t)payload_size};
    e[n++] = (RawEntry){284u, 3u, 1u, planar};
    if (extra_sample_type) {
        e[n++] = (RawEntry){338u, 3u, 1u, extra_sample_type};
    }
    return build_tiff(out, capacity, big_endian, e, n, payload, payload_size,
                      NULL, 0u, next_ifd);
}

static int test_crafted_reads(void)
{
    uint8_t tiff[4096];
    uint8_t payload[256];
    size_t size;
    QwTiffImage image;
    QwTiffPageInfo info;

    /* IEEE binary64 must not pass through the packed integer reader. */
    for (int big = 0; big <= 1; ++big) {
        RawEntry entries[] = {
            {256u, 4u, 1u, 3u}, {257u, 4u, 1u, 1u},
            {258u, 3u, 1u, 64u}, {259u, 3u, 1u, QW_TIFF_COMPRESSION_NONE},
            {262u, 3u, 1u, QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO},
            {273u, 4u, 1u, 0xFFFFFFFFu}, {277u, 3u, 1u, 1u},
            {278u, 4u, 1u, 1u}, {279u, 4u, 1u, 24u},
            {339u, 3u, 1u, 3u}
        };
        memset(payload, 0, 24u);
        put32(payload + 8u + (big ? 0u : 4u), 0x3FE00000u, big); /* 0.5 */
        put32(payload + 16u + (big ? 0u : 4u), 0x3FF00000u, big); /* 1.0 */
        size = build_tiff(tiff, sizeof(tiff), big, entries,
                          sizeof(entries) / sizeof(entries[0]), payload, 24u,
                          NULL, 0u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.format == QW_TIFF_PIXEL_GRAY8 && image.size == 3u);
        CHECK(image.pixels[0] == 0u && image.pixels[1] == 128u &&
              image.pixels[2] == 255u);
        qwtiff_image_free(&image);
    }

    /* 2-bit grayscale: 4x2, values 0,1,2,3 / 3,2,1,0 -> 0,85,170,255. */
    payload[0] = 0x1Bu;
    payload[1] = 0xE4u;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 2u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 2u,
                            0u, 0u, 0u, 0u);
    CHECK(size > 0u);
    memset(&image, 0, sizeof(image));
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.format == QW_TIFF_PIXEL_GRAY8);
    CHECK(image.width == 4u && image.height == 2u);
    {
        static const uint8_t expected[8] = {0u, 85u, 170u, 255u,
                                            255u, 170u, 85u, 0u};
        CHECK(memcmp(image.pixels, expected, 8u) == 0);
    }
    qwtiff_image_free(&image);

    /* 4-bit palette: 2x1, indices 0,1; palette 0=black, 1=red. */
    {
        uint8_t extra[96];
        RawEntry palette_entries[16];
        size_t n = 0u;
        size_t i;
        memset(extra, 0, sizeof(extra));
        for (i = 0u; i < 16u; ++i) {
            uint16_t red = i == 1u ? 0xFFFFu : 0u;
            uint16_t green = i == 2u ? 0xFFFFu : 0u;
            uint16_t blue = i == 3u ? 0xFFFFu : 0u;
            put16(extra + i * 2u, red, 0);
            put16(extra + 32u + i * 2u, green, 0);
            put16(extra + 64u + i * 2u, blue, 0);
        }
        payload[0] = 0x01u; /* high nibble 0, low nibble 1 */
        palette_entries[n++] = (RawEntry){256u, 4u, 1u, 2u};
        palette_entries[n++] = (RawEntry){257u, 4u, 1u, 1u};
        palette_entries[n++] = (RawEntry){258u, 3u, 1u, 4u};
        palette_entries[n++] = (RawEntry){259u, 3u, 1u, 1u};
        palette_entries[n++] = (RawEntry){262u, 3u, 1u, 3u};
        palette_entries[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
        palette_entries[n++] = (RawEntry){277u, 3u, 1u, 1u};
        palette_entries[n++] = (RawEntry){278u, 4u, 1u, 1u};
        palette_entries[n++] = (RawEntry){279u, 4u, 1u, 1u};
        palette_entries[n++] = (RawEntry){284u, 3u, 1u, 1u};
        palette_entries[n++] = (RawEntry){320u, 3u, 48u, 0xFFFFFFFEu};
        size = build_tiff(tiff, sizeof(tiff), 0, palette_entries, n, payload,
                          1u, extra, sizeof(extra), 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.format == QW_TIFF_PIXEL_RGB24);
        if (memcmp(image.pixels,
                   (const uint8_t[]){0u, 0u, 0u, 255u, 0u, 0u}, 6u) != 0) {
            fprintf(stderr, "palette pixels: %u,%u,%u %u,%u,%u\n",
                    image.pixels[0], image.pixels[1], image.pixels[2],
                    image.pixels[3], image.pixels[4], image.pixels[5]);
            qwtiff_image_free(&image);
            return 1;
        }
        qwtiff_image_free(&image);
    }

    /* 8-bit gray with unassociated (straight) alpha: gray 100, alpha 128 ->
     * RGBA32 straight [100,100,100,128] (no composite over white). */
    payload[0] = 100u;
    payload[1] = 128u;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 1u, 1u, 8u, 2u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 2u,
                            0u, 0u, 2u, 0u);
    CHECK(size > 0u);
    memset(&image, 0, sizeof(image));
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.format == QW_TIFF_PIXEL_RGBA32);
    CHECK(image.pixels[0] == 100u && image.pixels[1] == 100u &&
          image.pixels[2] == 100u && image.pixels[3] == 128u);
    qwtiff_image_free(&image);

    /* 1-bit fill order 2 (LSB first): 0x01 is reversed to 0x80. */
    payload[0] = 0x01u;
    payload[1] = 0x00u;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 8u, 2u, 1u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 2u, payload, 2u,
                            0u, 0u, 0u, 0u);
    CHECK(size > 0u);
    memset(&image, 0, sizeof(image));
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.format == QW_TIFF_PIXEL_GRAY8);
    CHECK(image.pixels[0] == 255u);
    CHECK(image.pixels[1] == 0u);
    CHECK(image.pixels[8] == 0u);
    CHECK(image.pixels[15] == 0u);
    qwtiff_image_free(&image);

    /* Big-endian 16-bit RGB, uncompressed: 0x1000, 0x8000, 0xFFFF. */
    put16(payload + 0u, 0x1000u, 1);
    put16(payload + 2u, 0x8000u, 1);
    put16(payload + 4u, 0xFFFFu, 1);
    size = make_simple_tiff(tiff, sizeof(tiff), 1, 1u, 1u, 16u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 6u,
                            0u, 0u, 0u, 0u);
    CHECK(size > 0u);
    memset(&image, 0, sizeof(image));
    {
        QwStatus be_status = qwtiff_decode_page(tiff, size, 0u, &image);
        if (be_status != QW_STATUS_OK) {
            fprintf(stderr, "be16 decode status=%d size=%zu\n", (int)be_status,
                    size);
            return 1;
        }
    }
    CHECK(image.format == QW_TIFF_PIXEL_RGB24);
    CHECK(image.pixels[0] == 16u);
    CHECK(image.pixels[1] == 128u);
    CHECK(image.pixels[2] == 255u);
    qwtiff_image_free(&image);

    /* The 2-bit gray page reports its metadata without decoding. */
    payload[0] = 0x1Bu;
    payload[1] = 0xE4u;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 2u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 2u,
                            0u, 0u, 0u, 0u);
    CHECK(qwtiff_page_info(tiff, size, 0u, &info) == QW_STATUS_OK);
    CHECK(info.decode_supported == 1);
    CHECK(info.bits_per_sample == 2u);
    CHECK(info.output_channels == 1u);
    CHECK(info.ifd_offset == 8u);

    /* Old-style Deflate (tag 32946) with a raw RFC 1951 strip stream: the
     * decoder accepts both zlib-wrapped and raw Deflate data. */
    {
        static const uint8_t raw_deflate[] = {
            0x63u, 0x10u, 0xd1u, 0xd0u, 0xb0u, 0x09u, 0x08u, 0x48u,
            0xa9u, 0xa8u, 0xe8u, 0x59u, 0xc0u, 0x25u, 0x67u, 0x64u,
            0xe4u, 0x16u, 0x15u, 0x95u, 0xd7u, 0xd4u, 0x34u, 0x6du,
            0x15u, 0x00u
        };
        uint32_t x;
        uint32_t y;
        uint32_t c;
        size_t index = 0u;
        memcpy(payload, raw_deflate, sizeof(raw_deflate));
        size = make_simple_tiff(tiff, sizeof(tiff), 0, 4u, 2u, 8u, 3u,
                                QW_TIFF_PHOTOMETRIC_RGB, 32946u, 1u, 1u, 1u,
                                payload, sizeof(raw_deflate), 0u, 0u, 0u, 0u);
        CHECK(size > 0u);
        memset(&image, 0, sizeof(image));
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
        CHECK(image.width == 4u && image.height == 2u);
        for (y = 0u; y < 2u; ++y) {
            for (x = 0u; x < 4u; ++x) {
                for (c = 0u; c < 3u; ++c) {
                    uint8_t expected =
                        (uint8_t)((x * 40u + y * 10u + c * 20u) % 256u);
                    CHECK(image.pixels[index++] == expected);
                }
            }
        }
        qwtiff_image_free(&image);
    }
    return 0;
}

static int test_negative_cases(void)
{
    uint8_t tiff[4096];
    uint8_t payload[16];
    size_t size;
    size_t count = 123u;
    QwTiffPageInfo info;
    QwTiffImage image;

    /* Argument validation. */
    CHECK(qwtiff_page_count(NULL, 10u, &count) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_page_count((const uint8_t *)"II*\0", 4u, NULL) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_page_info(NULL, 10u, 0u, &info) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_decode_page(NULL, 10u, 0u, &image) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_probe(NULL, 0u) == 0);

    /* Garbage and short inputs. */
    {
        static const uint8_t garbage[] = {'h', 'e', 'l', 'l', 'o', '!', 0, 0};
        memset(&image, 0xAA, sizeof(image));
        CHECK(qwtiff_page_count(garbage, sizeof(garbage), &count) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(count == 0u);
        CHECK(qwtiff_page_info(garbage, sizeof(garbage), 0u, &info) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_decode_page(garbage, sizeof(garbage), 0u, &image) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(image.pixels == NULL && image.size == 0u);
        CHECK(qwtiff_page_count(garbage, 4u, &count) == QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_decode_page(garbage, 0u, 0u, &image) ==
              QW_STATUS_ERR_INVALID_ARGUMENT);
    }
    /* Bad magic. */
    {
        static const uint8_t bad_magic[8] = {'I', 'I', 44, 0, 8, 0, 0, 0};
        CHECK(qwtiff_probe(bad_magic, sizeof(bad_magic)) == 0);
        CHECK(qwtiff_page_count(bad_magic, sizeof(bad_magic), &count) ==
              QW_STATUS_ERR_FORMAT);
    }
    /* First IFD points outside the buffer. */
    {
        static const uint8_t bad_ifd[8] = {'I', 'I', 42, 0, 200, 0, 0, 0};
        CHECK(qwtiff_probe(bad_ifd, sizeof(bad_ifd)) == 0);
        CHECK(qwtiff_page_count(bad_ifd, sizeof(bad_ifd), &count) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_decode_page(bad_ifd, sizeof(bad_ifd), 0u, &image) ==
              QW_STATUS_ERR_FORMAT);
    }

    /* Valid 2x1 RGB page for corruption variants. */
    payload[0] = 10u; payload[1] = 20u; payload[2] = 30u;
    payload[3] = 40u; payload[4] = 50u; payload[5] = 60u;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 6u,
                            0u, 0u, 0u, 0u);
    CHECK(size > 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) == QW_STATUS_OK);
    CHECK(image.pixels[0] == 10u && image.pixels[5] == 60u);
    qwtiff_image_free(&image);

    /* Out-of-range page index on a valid single-page file. */
    CHECK(qwtiff_decode_page(tiff, size, 1u, &image) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_decode_page(tiff, size, (size_t)1000000u, &image) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);
    CHECK(qwtiff_page_info(tiff, size, 1u, &info) ==
          QW_STATUS_ERR_INVALID_ARGUMENT);

    /* Truncated directory / truncated strip. */
    CHECK(qwtiff_page_count(tiff, 10u, &count) == QW_STATUS_ERR_FORMAT);
    CHECK(qwtiff_decode_page(tiff, size - 1u, 0u, &image) != QW_STATUS_OK);
    CHECK(image.pixels == NULL);

    /* Strip offset points outside the file -> FORMAT. */
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 6u,
                            4000u, 0u, 0u, 0u);
    CHECK(size > 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_FORMAT);
    CHECK(image.pixels == NULL);

    /* Byte count says only 3 bytes are present for a 6-byte raw strip:
     * the directory is in range, the pixel data is short -> DECODE. */
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 6u,
                            0u, 3u, 0u, 0u);
    CHECK(size > 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_DECODE);
    CHECK(image.pixels == NULL);

    /* Corrupt compressed strip -> DECODE. */
    payload[0] = 0xFFu; payload[1] = 0xFFu; payload[2] = 0xFFu;
    payload[3] = 0xFFu; payload[4] = 0xFFu; payload[5] = 0xFFu;
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_DEFLATE, 1u, 1u, 1u, payload,
                            6u, 0u, 0u, 0u, 0u);
    CHECK(size > 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_DECODE);

    /* Unsupported: PlanarConfiguration 2, unknown compression, bad bit depth,
     * bad orientation, unsupported predictor for the sample type. */
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 1u, 2u, 1u, payload, 6u,
                            0u, 0u, 0u, 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_UNSUPPORTED);
    CHECK(qwtiff_page_info(tiff, size, 0u, &info) == QW_STATUS_OK);
    CHECK(info.decode_supported == 0);
    CHECK(info.decode_status == QW_STATUS_ERR_UNSUPPORTED);
    CHECK(info.planar_configuration == 2u);
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB, 99u, 1u, 1u, 1u, payload,
                            6u, 0u, 0u, 0u, 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_UNSUPPORTED);
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 3u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 1u,
                            0u, 0u, 0u, 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_UNSUPPORTED);
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 2u, 1u, 8u, 3u,
                            QW_TIFF_PHOTOMETRIC_RGB,
                            QW_TIFF_COMPRESSION_NONE, 9u, 1u, 1u, payload, 6u,
                            0u, 0u, 0u, 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_UNSUPPORTED);

    /* Resource limit: 40000 x 1 exceeds the dimension cap. */
    size = make_simple_tiff(tiff, sizeof(tiff), 0, 40000u, 1u, 8u, 1u,
                            QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO,
                            QW_TIFF_COMPRESSION_NONE, 1u, 1u, 1u, payload, 1u,
                            0u, 0u, 0u, 0u);
    CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
          QW_STATUS_ERR_RESOURCE_LIMIT);
    CHECK(qwtiff_page_info(tiff, size, 0u, &info) == QW_STATUS_OK);
    CHECK(info.decode_status == QW_STATUS_ERR_RESOURCE_LIMIT);

    /* Cyclic IFD chain (single directory pointing to itself). */
    {
        size_t n = 0u;
        RawEntry e[12];
        memset(e, 0, sizeof(e));
        payload[0] = 1u;
        e[n++] = (RawEntry){256u, 3u, 1u, 1u};
        e[n++] = (RawEntry){257u, 3u, 1u, 1u};
        e[n++] = (RawEntry){258u, 3u, 1u, 8u};
        e[n++] = (RawEntry){259u, 3u, 1u, 1u};
        e[n++] = (RawEntry){262u, 3u, 1u, 1u};
        e[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
        e[n++] = (RawEntry){277u, 3u, 1u, 1u};
        e[n++] = (RawEntry){278u, 4u, 1u, 1u};
        e[n++] = (RawEntry){279u, 4u, 1u, 1u};
        size = build_tiff(tiff, sizeof(tiff), 0, e, n, payload, 1u, NULL, 0u,
                          8u);
        CHECK(size > 0u);
        CHECK(qwtiff_probe(tiff, size) == 1);
        CHECK(qwtiff_page_count(tiff, size, &count) == QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_page_info(tiff, size, 0u, &info) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_page_info(tiff, size, 1u, &info) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_decode_page(tiff, size, 0u, &image) ==
              QW_STATUS_ERR_FORMAT);
        CHECK(image.pixels == NULL);
    }
    /* Two-page chain where the second directory points back to the first. */
    {
        size_t n = 0u;
        RawEntry e[12];
        memset(e, 0, sizeof(e));
        payload[0] = 1u;
        e[n++] = (RawEntry){256u, 3u, 1u, 1u};
        e[n++] = (RawEntry){257u, 3u, 1u, 1u};
        e[n++] = (RawEntry){258u, 3u, 1u, 8u};
        e[n++] = (RawEntry){259u, 3u, 1u, 1u};
        e[n++] = (RawEntry){262u, 3u, 1u, 1u};
        e[n++] = (RawEntry){273u, 4u, 1u, 0xFFFFFFFFu};
        e[n++] = (RawEntry){277u, 3u, 1u, 1u};
        e[n++] = (RawEntry){278u, 4u, 1u, 1u};
        e[n++] = (RawEntry){279u, 4u, 1u, 1u};
        size = build_tiff(tiff, sizeof(tiff), 0, e, n, payload, 1u, NULL, 0u,
                          8u);
        CHECK(size > 0u);
        /* Set the next-IFD pointer at the end of the directory to 8. */
        {
            size_t next_pos = 8u + 2u + n * 12u;
            put32(tiff + next_pos, 8u, 0);
        }
        CHECK(qwtiff_page_count(tiff, size, &count) == QW_STATUS_ERR_FORMAT);
        CHECK(qwtiff_page_info(tiff, size, 2u, &info) ==
              QW_STATUS_ERR_FORMAT);
    }
    return 0;
}

int main(void)
{
    int failures = 0;
    failures += test_identity();
    failures += test_fixtures();
    failures += test_crafted_reads();
    failures += test_negative_cases();
    if (failures != 0) {
        fprintf(stderr, "quirewise_tiff_test: %d group(s) failed\n", failures);
        return 1;
    }
    puts("quirewise_tiff_test: ok");
    return 0;
}
