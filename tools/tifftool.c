/* tifftool: small first-party command line front end for quirewise-tiff.
 *
 *   tifftool version
 *   tifftool probe <file>
 *   tifftool info <file>
 *   tifftool decode <file> <page> <out.raw>
 *   tifftool encode <out.tif> [options] --page <in.raw> <w> <h> <format>...
 *
 * Exit codes: 0 ok, 2 usage, 3 invalid argument, 4 format, 5 unsupported,
 * 6 decode, 7 resource limit, 8 I/O or memory, 9 internal.
 */

#include "quirewise/tiff/tiff.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOOL_MAX_PAGES 512u

static int exit_code_for(QwStatus status)
{
    switch (status) {
    case QW_STATUS_OK: return 0;
    case QW_STATUS_ERR_INVALID_ARGUMENT: return 3;
    case QW_STATUS_ERR_FORMAT: return 4;
    case QW_STATUS_ERR_UNSUPPORTED: return 5;
    case QW_STATUS_ERR_DECODE: return 6;
    case QW_STATUS_ERR_RESOURCE_LIMIT: return 7;
    case QW_STATUS_ERR_OUT_OF_MEMORY: return 8;
    default: return 9;
    }
}

static const char *status_name(QwStatus status)
{
    switch (status) {
    case QW_STATUS_OK: return "ok";
    case QW_STATUS_ERR_INVALID_ARGUMENT: return "invalid_argument";
    case QW_STATUS_ERR_FORMAT: return "format";
    case QW_STATUS_ERR_UNSUPPORTED: return "unsupported";
    case QW_STATUS_ERR_DECODE: return "decode";
    case QW_STATUS_ERR_RESOURCE_LIMIT: return "resource_limit";
    case QW_STATUS_ERR_OUT_OF_MEMORY: return "out_of_memory";
    default: return "error";
    }
}

static uint8_t *read_file(const char *path, size_t *out_size)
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

static int write_file(const char *path, const uint8_t *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (!file) return 0;
    if (size && fwrite(data, 1u, size, file) != size) {
        fclose(file);
        return 0;
    }
    if (fclose(file) != 0) return 0;
    return 1;
}

static const char *compression_name(uint16_t compression)
{
    switch (compression) {
    case QW_TIFF_COMPRESSION_NONE: return "none";
    case QW_TIFF_COMPRESSION_CCITT_G3: return "ccitt-g3";
    case QW_TIFF_COMPRESSION_CCITT_G4: return "ccitt-g4";
    case QW_TIFF_COMPRESSION_LZW: return "lzw";
    case QW_TIFF_COMPRESSION_JPEG_OLD: return "jpeg-old";
    case QW_TIFF_COMPRESSION_JPEG: return "jpeg";
    case QW_TIFF_COMPRESSION_DEFLATE: return "deflate";
    case QW_TIFF_COMPRESSION_DEFLATE_OLD: return "deflate-old";
    case QW_TIFF_COMPRESSION_PACKBITS: return "packbits";
    default: return "unknown";
    }
}

static const char *format_name(int format)
{
    switch (format) {
    case QW_TIFF_PIXEL_GRAY8: return "gray8";
    case QW_TIFF_PIXEL_RGB24: return "rgb24";
    case QW_TIFF_PIXEL_GRAY16: return "gray16";
    case QW_TIFF_PIXEL_RGB48: return "rgb48";
    default: return "?";
    }
}

static int command_info(const char *path)
{
    size_t size = 0u;
    size_t count = 0u;
    uint8_t *data = read_file(path, &size);
    QwStatus status;
    size_t page;
    if (!data) {
        fprintf(stderr, "tifftool: cannot read %s\n", path);
        return 8;
    }
    status = qwtiff_page_count(data, size, &count);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "tifftool: page count failed: %s (%d)\n",
                status_name(status), (int)status);
        free(data);
        return exit_code_for(status);
    }
    printf("pages=%zu\n", count);
    for (page = 0u; page < count; ++page) {
        QwTiffPageInfo info;
        status = qwtiff_page_info(data, size, page, &info);
        if (status != QW_STATUS_OK) {
            printf("page %zu: info failed: %s\n", page, status_name(status));
            free(data);
            return exit_code_for(status);
        }
        printf("page %zu: %ux%u -> %ux%u ch=%u bits=%u samples=%u "
               "compression=%s photometric=%u orientation=%u predictor=%u "
               "tiled=%u tile=%ux%u rows_per_strip=%u ifd=%llu next=%llu "
               "bigtiff=%u bigendian=%u decode=%s(%d)\n",
               page, info.width, info.height, info.output_width,
               info.output_height, (unsigned)info.output_channels,
               (unsigned)info.bits_per_sample,
               (unsigned)info.samples_per_pixel,
               compression_name(info.compression),
               (unsigned)info.photometric, (unsigned)info.orientation,
               (unsigned)info.predictor, (unsigned)info.tiled,
               info.tile_width, info.tile_length, info.rows_per_strip,
               (unsigned long long)info.ifd_offset,
               (unsigned long long)info.next_ifd_offset,
               (unsigned)info.big_tiff, (unsigned)info.big_endian,
               status_name(info.decode_status), (int)info.decode_status);
    }
    free(data);
    return 0;
}

static int command_decode(const char *path, size_t page, const char *out_path)
{
    size_t size = 0u;
    uint8_t *data = read_file(path, &size);
    QwTiffImage image;
    QwStatus status;
    int rc;
    if (!data) {
        fprintf(stderr, "tifftool: cannot read %s\n", path);
        return 8;
    }
    status = qwtiff_decode_page(data, size, page, &image);
    free(data);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "tifftool: decode failed: %s (%d)\n",
                status_name(status), (int)status);
        return exit_code_for(status);
    }
    if (!write_file(out_path, image.pixels, image.size)) {
        fprintf(stderr, "tifftool: cannot write %s\n", out_path);
        qwtiff_image_free(&image);
        return 8;
    }
    printf("decoded page %zu: %ux%u %s bytes=%zu\n", image.page_index,
           image.width, image.height, format_name(image.format), image.size);
    rc = 0;
    qwtiff_image_free(&image);
    return rc;
}

static int parse_format(const char *name, int *out_format, uint32_t *out_channels)
{
    if (strcmp(name, "gray8") == 0) {
        *out_format = QW_TIFF_PIXEL_GRAY8;
        *out_channels = 1u;
    } else if (strcmp(name, "rgb24") == 0) {
        *out_format = QW_TIFF_PIXEL_RGB24;
        *out_channels = 3u;
    } else if (strcmp(name, "gray16") == 0) {
        *out_format = QW_TIFF_PIXEL_GRAY16;
        *out_channels = 1u;
    } else if (strcmp(name, "rgb48") == 0) {
        *out_format = QW_TIFF_PIXEL_RGB48;
        *out_channels = 3u;
    } else {
        return 0;
    }
    return 1;
}

static int parse_u32(const char *text, uint32_t *out)
{
    char *end = NULL;
    unsigned long value;
    if (!text || !*text) return 0;
    value = strtoul(text, &end, 10);
    if (!end || *end != '\0' || value > 0xFFFFFFFFul) return 0;
    *out = (uint32_t)value;
    return 1;
}

static int command_encode(int argc, char **argv)
{
    QwTiffEncodeOptions options;
    QwTiffImage pages[TOOL_MAX_PAGES];
    uint8_t *buffers[TOOL_MAX_PAGES];
    size_t page_count = 0u;
    const char *out_path = NULL;
    uint8_t *encoded = NULL;
    size_t encoded_size = 0u;
    QwStatus status;
    int i;
    int rc = 0;
    size_t p;

    memset(pages, 0, sizeof(pages));
    memset(buffers, 0, sizeof(buffers));
    qwtiff_encode_options_default(&options);
    for (i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--compression") == 0) {
            const char *value;
            if (++i >= argc) goto usage;
            value = argv[i];
            if (strcmp(value, "auto") == 0) {
                options.compression = 0u;
            } else if (strcmp(value, "none") == 0) {
                options.compression = QW_TIFF_COMPRESSION_NONE;
            } else if (strcmp(value, "deflate") == 0) {
                options.compression = QW_TIFF_COMPRESSION_DEFLATE;
            } else if (strcmp(value, "packbits") == 0) {
                options.compression = QW_TIFF_COMPRESSION_PACKBITS;
            } else if (strcmp(value, "lzw") == 0) {
                options.compression = QW_TIFF_COMPRESSION_LZW;
            } else if (strcmp(value, "g3") == 0) {
                options.compression = QW_TIFF_COMPRESSION_CCITT_G3;
            } else if (strcmp(value, "g4") == 0) {
                options.compression = QW_TIFF_COMPRESSION_CCITT_G4;
            } else {
                goto usage;
            }
        } else if (strcmp(arg, "--big-endian") == 0) {
            options.big_endian = 1u;
        } else if (strcmp(arg, "--bigtiff") == 0) {
            options.big_tiff = 1u;
        } else if (strcmp(arg, "--predictor") == 0) {
            uint32_t value;
            if (++i >= argc || !parse_u32(argv[i], &value) || value > 3u) {
                goto usage;
            }
            options.predictor = (uint8_t)value;
        } else if (strcmp(arg, "--rows") == 0) {
            if (++i >= argc || !parse_u32(argv[i], &options.rows_per_strip)) {
                goto usage;
            }
        } else if (strcmp(arg, "--tile") == 0) {
            if (++i >= argc || !parse_u32(argv[i], &options.tile_width) ||
                ++i >= argc || !parse_u32(argv[i], &options.tile_length)) {
                goto usage;
            }
        } else if (strcmp(arg, "--orientation") == 0) {
            uint32_t value;
            if (++i >= argc || !parse_u32(argv[i], &value) || value > 8u) {
                goto usage;
            }
            options.orientation = (uint8_t)value;
        } else if (strcmp(arg, "--g3-2d") == 0) {
            options.g3_two_dimensional = 1u;
        } else if (strcmp(arg, "--page") == 0) {
            const char *raw_path;
            uint32_t width;
            uint32_t height;
            int format;
            uint32_t channels;
            size_t size = 0u;
            uint8_t *data;
            size_t expected;
            if (page_count >= TOOL_MAX_PAGES) goto usage;
            if (i + 4 >= argc) goto usage;
            raw_path = argv[++i];
            if (!parse_u32(argv[++i], &width) ||
                !parse_u32(argv[++i], &height) ||
                !parse_format(argv[++i], &format, &channels)) {
                goto usage;
            }
            data = read_file(raw_path, &size);
            if (!data) {
                fprintf(stderr, "tifftool: cannot read %s\n", raw_path);
                rc = 8;
                goto cleanup;
            }
            {
                uint64_t total = (uint64_t)width * (uint64_t)height *
                                 (uint64_t)channels *
                                 ((format == QW_TIFF_PIXEL_GRAY16 ||
                                   format == QW_TIFF_PIXEL_RGB48)
                                      ? 2u
                                      : 1u);
                if (total > (uint64_t)SIZE_MAX) {
                    free(data);
                    rc = 3;
                    goto cleanup;
                }
                expected = (size_t)total;
            }
            if (width == 0u || height == 0u || size != expected) {
                fprintf(stderr,
                        "tifftool: %s is %zu bytes, expected %zu for %ux%u\n",
                        raw_path, size, expected, width, height);
                free(data);
                rc = 3;
                goto cleanup;
            }
            buffers[page_count] = data;
            pages[page_count].pixels = data;
            pages[page_count].size = size;
            pages[page_count].width = width;
            pages[page_count].height = height;
            pages[page_count].channels = channels;
            pages[page_count].format = format;
            page_count++;
        } else if (out_path == NULL && arg[0] != '-') {
            out_path = arg;
        } else {
            goto usage;
        }
    }
    if (!out_path || page_count == 0u) goto usage;
    status = qwtiff_encode_pages(pages, page_count, &options, &encoded,
                                 &encoded_size);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "tifftool: encode failed: %s (%d)\n",
                status_name(status), (int)status);
        rc = exit_code_for(status);
        goto cleanup;
    }
    if (!write_file(out_path, encoded, encoded_size)) {
        fprintf(stderr, "tifftool: cannot write %s\n", out_path);
        rc = 8;
        goto cleanup;
    }
    printf("encoded %zu page(s), %zu bytes -> %s\n", page_count, encoded_size,
           out_path);
    rc = 0;
    goto cleanup;

usage:
    fprintf(stderr,
            "usage: tifftool encode <out.tif> [--compression "
            "auto|none|deflate|packbits|lzw|g3|g4] [--big-endian] [--bigtiff] "
            "[--predictor 1|2] [--rows N] [--tile W L] [--orientation N] "
            "[--g3-2d] --page <in.raw> <w> <h> <gray8|rgb24|gray16|rgb48>...\n");
    rc = 2;

cleanup:
    qwtiff_buffer_free(encoded);
    for (p = 0u; p < page_count; ++p) free(buffers[p]);
    return rc;
}

static void print_usage(void)
{
    fprintf(stderr,
            "usage: tifftool version\n"
            "       tifftool probe <file>\n"
            "       tifftool info <file>\n"
            "       tifftool decode <file> <page> <out.raw>\n"
            "       tifftool encode <out.tif> [options] --page ...\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        print_usage();
        return 2;
    }
    if (strcmp(argv[1], "version") == 0) {
        printf("tifftool %s (abi %u)\n", qwtiff_version_string(),
               (unsigned)qwtiff_abi_version());
        return 0;
    }
    if (strcmp(argv[1], "probe") == 0) {
        size_t size = 0u;
        uint8_t *data;
        int matched;
        if (argc != 3) {
            print_usage();
            return 2;
        }
        data = read_file(argv[2], &size);
        if (!data) {
            fprintf(stderr, "tifftool: cannot read %s\n", argv[2]);
            return 8;
        }
        matched = qwtiff_probe(data, size);
        free(data);
        puts(matched ? "tiff" : "not-tiff");
        return matched ? 0 : 1;
    }
    if (strcmp(argv[1], "info") == 0) {
        if (argc != 3) {
            print_usage();
            return 2;
        }
        return command_info(argv[2]);
    }
    if (strcmp(argv[1], "decode") == 0) {
        uint32_t page;
        if (argc != 5 || !parse_u32(argv[3], &page)) {
            print_usage();
            return 2;
        }
        return command_decode(argv[2], (size_t)page, argv[4]);
    }
    if (strcmp(argv[1], "encode") == 0) {
        return command_encode(argc - 2, argv + 2);
    }
    print_usage();
    return 2;
}
