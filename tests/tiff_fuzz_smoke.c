/* Fuzz smoke: every corpus fixture truncated at many offsets and mutated
 * deterministically never crashes, never leaves a partially populated output
 * on failure, and always releases successful decodes. */

#include "quirewise/tiff/tiff.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *data_dir(void)
{
    const char *from_env = getenv("QW_TIFF_DATA_DIR");
    return from_env && *from_env ? from_env : "tests/data";
}

static uint8_t *load_fixture(const char *subdir, const char *name,
                             size_t *out_size)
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
    *out_size = (size_t)length;
    return data;
}

static const char *const fixtures[] = {
    "ci/image/bigtiff_rgb_24x16.tif",
    "ci/image/tiff_cmyk_jpeg_16x12.tif",
    "ci/image/tiff_cmyk8_16x12.tif",
    "ci/image/tiff_float32_16x12.tif",
    "ci/image/tiff_g3_64x48.tif",
    "ci/image/tiff_g32d_64x48.tif",
    "ci/image/tiff_g4_64x48.tif",
    "ci/image/tiff_gray_float_16x12.tif",
    "ci/image/tiff_multipage_24x16.tif",
    "ci/image/tiff_orient3_24x16.tif",
    "ci/image/tiff_orient6_24x16.tif",
    "ci/image/tiff_pred3_be_32f.tif",
    "ci/image/tiff_pred3_lzw_64f.tif",
    "ci/image/tiff_tiled_16x12.tif",
    "ci/image/tiff_u32_24x16.tif",
    "ci/image/tiff_ycbcr_24x16.tif",
    "extra/jpeg_compressed_8x8.tif",
    "extra/tiff_pred3_zip_32f.tif",
    "extra/packbits_rgb_24x16.tif",
    "extra/palette4_16x12.tif",
    "extra/gray4_16x12.tif",
};

static uint32_t rng_state = 0xC0FFEEu;

static uint32_t next_random(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int probe_and_decode(const uint8_t *data, size_t size, size_t page,
                            int require_success)
{
    QwTiffImage image;
    QwTiffPageInfo info;
    size_t count = 0u;
    QwStatus status;
    (void)qwtiff_probe(data, size);
    (void)qwtiff_page_count(data, size, &count);
    (void)qwtiff_page_info(data, size, page, &info);
    memset(&image, 0x5A, sizeof(image));
    status = qwtiff_decode_page(data, size, page, &image);
    if (status == QW_STATUS_OK) {
        if (image.pixels == NULL || image.width == 0u || image.height == 0u ||
            image.size != (size_t)image.width * image.height *
                              image.channels) {
            qwtiff_image_free(&image);
            return 1;
        }
        qwtiff_image_free(&image);
        if (image.pixels != NULL || image.size != 0u) return 1;
    } else {
        if (image.pixels != NULL || image.size != 0u) return 1;
        if (require_success) return 1;
    }
    return 0;
}

static int run_fixture(const char *relative)
{
    size_t size = 0u;
    uint8_t *data;
    size_t cuts[] = {0u, 1u, 2u, 3u, 4u, 7u, 8u, 15u, 16u, 31u};
    size_t i;
    int failures = 0;

    {
        const char *slash = strchr(relative, '/');
        char subdir[64];
        size_t label = (size_t)(slash - relative);
        if (!slash || label >= sizeof(subdir)) return 1;
        memcpy(subdir, relative, label);
        subdir[label] = '\0';
        data = load_fixture(subdir, slash + 1, &size);
    }
    if (!data) {
        fprintf(stderr, "fuzz: cannot load %s\n", relative);
        return 1;
    }
    for (i = 0u; i < sizeof(cuts) / sizeof(cuts[0]); ++i) {
        size_t cut = cuts[i] < size ? cuts[i] : size;
        failures += probe_and_decode(data, cut, 0u, 0);
    }
    {
        size_t fractions[] = {2u, 3u, 4u, 5u, 7u, 8u};
        size_t divisors[] = {3u, 4u, 5u, 8u, 8u, 9u};
        for (i = 0u; i < sizeof(fractions) / sizeof(fractions[0]); ++i) {
            size_t cut = size * fractions[i] / divisors[i];
            if (cut > 0u && cut < size) {
                failures += probe_and_decode(data, cut, 0u, 0);
            }
        }
    }
    /* Deterministic mutations across header, directories and payload. */
    {
        uint8_t *mutated = (uint8_t *)malloc(size);
        int iteration;
        if (!mutated) {
            free(data);
            return 1;
        }
        for (iteration = 0; iteration < 80; ++iteration) {
            size_t flips = 1u + (next_random() % 4u);
            size_t f;
            memcpy(mutated, data, size);
            for (f = 0u; f < flips; ++f) {
                size_t position = next_random() % size;
                mutated[position] ^= (uint8_t)(1u << (next_random() % 8u));
            }
            failures += probe_and_decode(mutated, size, 0u, 0);
            if (failures) break;
        }
        free(mutated);
    }
    /* Pure garbage buffers. */
    {
        uint8_t garbage[256];
        size_t g;
        for (g = 0u; g < sizeof(garbage); ++g) garbage[g] = 0xA5u;
        failures += probe_and_decode(garbage, sizeof(garbage), 0u, 0);
        memset(garbage, 0, sizeof(garbage));
        garbage[0] = 'I';
        garbage[1] = 'I';
        garbage[2] = 42u;
        garbage[4] = 8u;
        failures += probe_and_decode(garbage, sizeof(garbage), 0u, 0);
    }
    free(data);
    {
        /* The untruncated fixture must decode. */
        size_t full_size = 0u;
        uint8_t *full;
        {
            const char *slash = strchr(relative, '/');
            char subdir[64];
            size_t label = (size_t)(slash - relative);
            if (!slash || label >= sizeof(subdir)) return 1;
            memcpy(subdir, relative, label);
            subdir[label] = '\0';
            full = load_fixture(subdir, slash + 1, &full_size);
        }
        if (!full) return 1;
        failures += probe_and_decode(full, full_size, 0u, 1);
        free(full);
    }
    if (failures) {
        fprintf(stderr, "fuzz: %d failure(s) on %s\n", failures, relative);
    }
    return failures;
}

int main(void)
{
    size_t i;
    size_t total = 0u;
    for (i = 0u; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        total += (size_t)run_fixture(fixtures[i]);
    }
    if (total != 0u) {
        fprintf(stderr, "quirewise_tiff_fuzz_smoke: %zu failure(s)\n", total);
        return 1;
    }
    puts("quirewise_tiff_fuzz_smoke: ok");
    return 0;
}
