/*
 * Minimal direct-call consumer for the installed quirewise-tiff package.
 *
 * Builds with only the public header and the installed CMake package:
 *
 *   find_package(QuirewiseTiff 0.9 CONFIG REQUIRED)
 *   target_link_libraries(qwtiff_consumer PRIVATE Quirewise::Tiff)
 *
 * Usage: qwtiff_consumer <input.tif> <output.tif>
 *
 * Reads every directory, reports its metadata, decodes every page to 8-bit
 * pixels, re-encodes them as a multi-page TIFF and verifies the round trip.
 */

#include "quirewise/tiff/tiff.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONSUMER_MAX_PAGES 64u

static unsigned char *load_file(const char *path, size_t *out_size)
{
    FILE *file = fopen(path, "rb");
    long length;
    unsigned char *data;
    if (!file) return NULL;
    if (fseek(file, 0L, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0L, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    data = (unsigned char *)malloc((size_t)length);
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

int main(int argc, char **argv)
{
    unsigned char *input;
    size_t input_size = 0u;
    QwTiffImage pages[CONSUMER_MAX_PAGES];
    size_t page_count = 0u;
    size_t page;
    uint8_t *encoded = NULL;
    size_t encoded_size = 0u;
    QwStatus status;
    int rc = 1;

    if (argc != 3) {
        fprintf(stderr, "usage: qwtiff_consumer <input.tif> <output.tif>\n");
        return 2;
    }
    printf("quirewise-tiff %s (abi %u)\n", qwtiff_version_string(),
           (unsigned)qwtiff_abi_version());
    input = load_file(argv[1], &input_size);
    if (!input) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    if (!qwtiff_probe(input, input_size)) {
        fprintf(stderr, "%s is not a TIFF stream\n", argv[1]);
        free(input);
        return 1;
    }
    status = qwtiff_page_count(input, input_size, &page_count);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "page count failed: %d\n", (int)status);
        free(input);
        return 1;
    }
    if (page_count == 0u || page_count > CONSUMER_MAX_PAGES) {
        fprintf(stderr, "unsupported page count %zu\n", page_count);
        free(input);
        return 1;
    }
    for (page = 0u; page < page_count; ++page) {
        QwTiffPageInfo info;
        status = qwtiff_page_info(input, input_size, page, &info);
        if (status != QW_STATUS_OK) {
            fprintf(stderr, "page %zu info failed: %d\n", page, (int)status);
            goto cleanup;
        }
        printf("page %zu: %ux%u -> %ux%u bits=%u compression=%u "
               "orientation=%u tiled=%u\n",
               page, info.width, info.height, info.output_width,
               info.output_height, (unsigned)info.bits_per_sample,
               (unsigned)info.compression, (unsigned)info.orientation,
               (unsigned)info.tiled);
        memset(&pages[page], 0, sizeof(pages[page]));
        status = qwtiff_decode_page(input, input_size, page, &pages[page]);
        if (status != QW_STATUS_OK) {
            fprintf(stderr, "page %zu decode failed: %d\n", page, (int)status);
            goto cleanup;
        }
        printf("  decoded %ux%u channels=%u\n", pages[page].width,
               pages[page].height, pages[page].channels);
    }
    status = qwtiff_encode_pages(pages, page_count, NULL, &encoded,
                                 &encoded_size);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "encode failed: %d\n", (int)status);
        goto cleanup;
    }
    {
        FILE *file = fopen(argv[2], "wb");
        if (!file || fwrite(encoded, 1u, encoded_size, file) != encoded_size ||
            fclose(file) != 0) {
            fprintf(stderr, "cannot write %s\n", argv[2]);
            goto cleanup;
        }
    }
    printf("wrote %zu page(s), %zu bytes to %s\n", page_count, encoded_size,
           argv[2]);
    /* Verify the produced stream decodes back to identical pixels. */
    {
        size_t check_count = 0u;
        status = qwtiff_page_count(encoded, encoded_size, &check_count);
        if (status != QW_STATUS_OK || check_count != page_count) {
            fprintf(stderr, "round-trip page count mismatch\n");
            goto cleanup;
        }
        for (page = 0u; page < page_count; ++page) {
            QwTiffImage decoded;
            status = qwtiff_decode_page(encoded, encoded_size, page, &decoded);
            if (status != QW_STATUS_OK) {
                fprintf(stderr, "round-trip decode page %zu failed: %d\n",
                        page, (int)status);
                goto cleanup;
            }
            if (decoded.width != pages[page].width ||
                decoded.height != pages[page].height ||
                decoded.format != pages[page].format ||
                decoded.size != pages[page].size ||
                memcmp(decoded.pixels, pages[page].pixels, decoded.size) != 0) {
                fprintf(stderr, "round-trip pixel mismatch on page %zu\n",
                        page);
                qwtiff_image_free(&decoded);
                goto cleanup;
            }
            qwtiff_image_free(&decoded);
        }
    }
    printf("round-trip verified: %zu page(s)\n", page_count);
    rc = 0;

cleanup:
    for (page = 0u; page < page_count; ++page) qwtiff_image_free(&pages[page]);
    qwtiff_buffer_free(encoded);
    free(input);
    return rc;
}
