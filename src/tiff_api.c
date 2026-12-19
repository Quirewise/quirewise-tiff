/* Version/ABI identity, default option values and ownership helpers. */

#include "quirewise/tiff/tiff.h"

#include <stdlib.h>
#include <string.h>

uint32_t qwtiff_abi_version(void)
{
    return QUIREWISE_TIFF_ABI_VERSION;
}

#define QW_TIFF_STRINGIFY_INNER(value) #value
#define QW_TIFF_STRINGIFY(value) QW_TIFF_STRINGIFY_INNER(value)

const char *qwtiff_version_string(void)
{
    return QW_TIFF_STRINGIFY(QUIREWISE_TIFF_VERSION_MAJOR) "."
           QW_TIFF_STRINGIFY(QUIREWISE_TIFF_VERSION_MINOR) "."
           QW_TIFF_STRINGIFY(QUIREWISE_TIFF_VERSION_PATCH);
}

void qwtiff_encode_options_default(QwTiffEncodeOptions *options)
{
    if (!options) return;
    memset(options, 0, sizeof(*options));
    options->compression = 0u; /* auto: Deflate when it shrinks */
    options->big_endian = 0u;
    options->big_tiff = 0u;
    options->orientation = 1u;
    options->predictor = 1u;
    options->g3_two_dimensional = 0u;
    options->rows_per_strip = 0u;
    options->tile_width = 0u;
    options->tile_length = 0u;
}

void qwtiff_image_free(QwTiffImage *image)
{
    if (!image) return;
    free(image->pixels);
    memset(image, 0, sizeof(*image));
}

void qwtiff_buffer_free(void *buffer)
{
    free(buffer);
}
