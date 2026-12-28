/* TIFF metadata reading: header/directory fields, tag lookup and the
 * per-page image info structure built from IFD entries.
 *
 * Migrated from the quirewise-image TIFF reader (Image baseline
 * 2a3c34121142dd0a7f355fdda22af525e07bc408). The container grammar and
 * accepted subsets are preserved; error reporting now follows the documented
 * QwStatus contract of quirewise-tiff. The old-file/function mapping is in
 * docs/migration-from-image.md. */

#include "tiff_internal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/types/status.h"

QW_TIFF_LOCAL int tiff_dimensions_within_limits(uint32_t width, uint32_t height)
{
    return width != 0u && height != 0u && width <= QW_TIFF_MAX_DIMENSION &&
           height <= QW_TIFF_MAX_DIMENSION &&
           (size_t)width <= QW_TIFF_MAX_DECODED_PIXELS / (size_t)height;
}

QW_TIFF_LOCAL int tiff_range_ok(const QwTiffFile *file, uint64_t offset,
                                uint64_t length)
{
    return offset <= file->size && length <= (uint64_t)file->size - offset;
}

QW_TIFF_LOCAL uint64_t tiff_read_uint(const QwTiffFile *file, size_t offset,
                                      unsigned length)
{
    uint64_t value = 0u;
    unsigned i;
    if (length > 8u || !tiff_range_ok(file, offset, length)) return 0u;
    if (file->big_endian) {
        for (i = 0u; i < length; ++i) {
            value = (value << 8) | file->data[offset + i];
        }
    } else {
        for (i = 0u; i < length; ++i) {
            value |= (uint64_t)file->data[offset + i] << (i * 8u);
        }
    }
    return value;
}

QW_TIFF_LOCAL int tiff_parse_header(QwTiffFile *file, const uint8_t *data,
                                    size_t size)
{
    uint16_t magic;
    if (!file || !data || size < 8u) return 0;
    memset(file, 0, sizeof(*file));
    file->data = data;
    file->size = size;
    if (data[0] == 'I' && data[1] == 'I') file->big_endian = 0;
    else if (data[0] == 'M' && data[1] == 'M') file->big_endian = 1;
    else return 0;
    magic = (uint16_t)tiff_read_uint(file, 2u, 2u);
    if (magic == 42u) {
        file->first_ifd = tiff_read_uint(file, 4u, 4u);
    } else if (magic == 43u) {
        if (size < 16u || tiff_read_uint(file, 4u, 2u) != 8u ||
            tiff_read_uint(file, 6u, 2u) != 0u) {
            return 0;
        }
        file->big_tiff = 1;
        file->first_ifd = tiff_read_uint(file, 8u, 8u);
    } else {
        return 0;
    }
    return file->first_ifd != 0u &&
           tiff_range_ok(file, file->first_ifd, file->big_tiff ? 8u : 2u);
}

QW_TIFF_LOCAL int tiff_parse_directory(const QwTiffFile *file, uint64_t offset,
                                       QwTiffDirectory *directory)
{
    uint64_t count;
    uint64_t entries_size;
    uint64_t total_size;
    unsigned count_size = file->big_tiff ? 8u : 2u;
    unsigned entry_size = file->big_tiff ? 20u : 12u;
    unsigned next_size = file->big_tiff ? 8u : 4u;
    if (!directory || !offset || !tiff_range_ok(file, offset, count_size)) {
        return 0;
    }
    count = tiff_read_uint(file, (size_t)offset, count_size);
    if (count > (UINT64_MAX - count_size - next_size) / entry_size) return 0;
    entries_size = count * entry_size;
    total_size = count_size + entries_size + next_size;
    if (!tiff_range_ok(file, offset, total_size) ||
        offset + count_size > SIZE_MAX) {
        return 0;
    }
    directory->entry_count = count;
    directory->entries_offset = (size_t)(offset + count_size);
    directory->next_ifd = tiff_read_uint(
        file, (size_t)(offset + count_size + entries_size), next_size);
    if (directory->next_ifd &&
        !tiff_range_ok(file, directory->next_ifd, count_size)) {
        return 0;
    }
    return 1;
}

static unsigned tiff_type_size(uint16_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1u;
    case 3: case 8: return 2u;
    case 4: case 9: case 11: case 13: return 4u;
    case 5: case 10: case 12: case 16: case 17: case 18: return 8u;
    default: return 0u;
    }
}

QW_TIFF_LOCAL int tiff_find_field(const QwTiffFile *file,
                                  const QwTiffDirectory *directory,
                                  uint16_t wanted_tag, QwTiffField *field)
{
    uint64_t index;
    unsigned entry_size = file->big_tiff ? 20u : 12u;
    unsigned count_size = file->big_tiff ? 8u : 4u;
    unsigned value_size = file->big_tiff ? 8u : 4u;
    unsigned inline_size = file->big_tiff ? 8u : 4u;
    for (index = 0u; index < directory->entry_count; ++index) {
        size_t position =
            directory->entries_offset + (size_t)index * entry_size;
        uint16_t tag = (uint16_t)tiff_read_uint(file, position, 2u);
        if (tag == wanted_tag) {
            uint16_t type = (uint16_t)tiff_read_uint(file, position + 2u, 2u);
            uint64_t count = tiff_read_uint(file, position + 4u, count_size);
            unsigned item_size = tiff_type_size(type);
            uint64_t total_bytes;
            size_t value_slot = position + 4u + count_size;
            uint64_t value;
            if (!item_size || count > UINT64_MAX / item_size) return 0;
            total_bytes = count * item_size;
            value = tiff_read_uint(file, value_slot, value_size);
            field->tag = tag;
            field->type = type;
            field->count = count;
            field->inline_value = total_bytes <= inline_size;
            if (field->inline_value) {
                field->value_offset = value_slot;
            } else {
                if (value > SIZE_MAX ||
                    !tiff_range_ok(file, value, total_bytes)) {
                    return 0;
                }
                field->value_offset = (size_t)value;
            }
            return 1;
        }
    }
    return 0;
}

QW_TIFF_LOCAL int tiff_field_item(const QwTiffFile *file,
                                  const QwTiffField *field, uint64_t index,
                                  uint64_t *value)
{
    unsigned item_size = tiff_type_size(field->type);
    uint64_t offset;
    if (index >= field->count || !item_size ||
        index > UINT64_MAX / item_size) {
        return 0;
    }
    offset = (uint64_t)field->value_offset + index * item_size;
    if (offset > SIZE_MAX || !tiff_range_ok(file, offset, item_size)) return 0;
    switch (field->type) {
    case 1: case 6: case 7:
        *value = tiff_read_uint(file, (size_t)offset, 1u);
        return 1;
    case 3: case 8:
        *value = tiff_read_uint(file, (size_t)offset, 2u);
        return 1;
    case 4: case 9: case 13:
        *value = tiff_read_uint(file, (size_t)offset, 4u);
        return 1;
    case 16: case 17: case 18:
        *value = tiff_read_uint(file, (size_t)offset, 8u);
        return 1;
    default:
        return 0;
    }
}

QW_TIFF_LOCAL int tiff_tag_scalar(const QwTiffFile *file,
                                  const QwTiffDirectory *directory,
                                  uint16_t tag, uint64_t fallback,
                                  uint64_t *value, QwTiffField *field_out)
{
    QwTiffField field;
    if (!tiff_find_field(file, directory, tag, &field)) {
        *value = fallback;
        return 1;
    }
    if (!field.count || !tiff_field_item(file, &field, 0u, value)) return 0;
    if (field_out) *field_out = field;
    return 1;
}

/*
 * Walks the IFD chain to page_index. The whole chain is validated first so a
 * cyclic or corrupt chain is always reported as FORMAT, even when the
 * requested index falls inside the cycle; an out-of-range index is
 * INVALID_ARGUMENT.
 */
QW_TIFF_LOCAL int tiff_get_page_directory(const QwTiffFile *file,
                                          size_t page_index,
                                          QwTiffDirectory *out_directory,
                                          QwStatus *out_status)
{
    size_t total = 0u;
    uint64_t offset;
    size_t page;
    if (out_status) *out_status = QW_STATUS_ERR_FORMAT;
    if (!file || page_index > QW_TIFF_MAX_PAGES) {
        if (out_status) *out_status = QW_STATUS_ERR_INVALID_ARGUMENT;
        return 0;
    }
    {
        QwStatus status = qwtiff_page_count(file->data, file->size, &total);
        if (status != QW_STATUS_OK) {
            if (out_status) *out_status = status;
            return 0;
        }
    }
    if (page_index >= total) {
        if (out_status) *out_status = QW_STATUS_ERR_INVALID_ARGUMENT;
        return 0;
    }
    offset = file->first_ifd;
    for (page = 0u; page < page_index; ++page) {
        QwTiffDirectory directory;
        if (!tiff_parse_directory(file, offset, &directory) ||
            !directory.next_ifd) {
            if (out_status) *out_status = QW_STATUS_ERR_FORMAT;
            return 0;
        }
        offset = directory.next_ifd;
    }
    if (!tiff_parse_directory(file, offset, out_directory)) {
        if (out_status) *out_status = QW_STATUS_ERR_FORMAT;
        return 0;
    }
    if (out_status) *out_status = QW_STATUS_OK;
    return 1;
}

int qwtiff_probe(const void *data, size_t size)
{
    QwTiffFile file;
    return tiff_parse_header(&file, (const uint8_t *)data, size);
}

QwStatus qwtiff_page_count(const uint8_t *data, size_t size,
                           size_t *out_count)
{
    QwTiffFile file;
    uint64_t offset;
    uint64_t slow;
    uint64_t fast;
    size_t count = 0u;
    if (out_count) *out_count = 0u;
    if (!data || !size || !out_count) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if (!tiff_parse_header(&file, data, size)) return QW_STATUS_ERR_FORMAT;
    offset = file.first_ifd;
    slow = file.first_ifd;
    fast = file.first_ifd;
    while (offset) {
        QwTiffDirectory directory;
        if (!tiff_parse_directory(&file, offset, &directory)) {
            return QW_STATUS_ERR_FORMAT;
        }
        if (++count > QW_TIFF_MAX_PAGES) return QW_STATUS_ERR_FORMAT;
        offset = directory.next_ifd;
        if (!offset) break;
        {
            QwTiffDirectory step;
            if (!tiff_parse_directory(&file, slow, &step)) {
                return QW_STATUS_ERR_FORMAT;
            }
            slow = step.next_ifd;
            if (fast) {
                if (!tiff_parse_directory(&file, fast, &step)) {
                    return QW_STATUS_ERR_FORMAT;
                }
                fast = step.next_ifd;
                if (fast) {
                    if (!tiff_parse_directory(&file, fast, &step)) {
                        return QW_STATUS_ERR_FORMAT;
                    }
                    fast = step.next_ifd;
                }
            }
            if (fast && slow == fast) return QW_STATUS_ERR_FORMAT;
        }
    }
    *out_count = count;
    return count ? QW_STATUS_OK : QW_STATUS_ERR_FORMAT;
}


/* ------------------------------------------------------- tag sources ----- */

QW_TIFF_LOCAL int tiff_source_tag_scalar(const QwTiffTagSource *source,
                                         uint16_t tag, uint64_t fallback,
                                         uint64_t *value,
                                         QwTiffField *field_out)
{
    QwTiffField field;
    if (!source->find(source->context, tag, &field)) {
        *value = fallback;
        return 1;
    }
    if (!field.count || !source->item(source->context, &field, 0u, value)) {
        return 0;
    }
    if (field_out) *field_out = field;
    return 1;
}

typedef struct QwTiffBufferSource {
    const QwTiffFile *file;
    const QwTiffDirectory *directory;
} QwTiffBufferSource;

static int tiff_buffer_source_find(void *context, uint16_t tag,
                                   QwTiffField *field)
{
    const QwTiffBufferSource *source = (const QwTiffBufferSource *)context;
    return tiff_find_field(source->file, source->directory, tag, field);
}

static int tiff_buffer_source_item(void *context, const QwTiffField *field,
                                   uint64_t index, uint64_t *value)
{
    const QwTiffBufferSource *source = (const QwTiffBufferSource *)context;
    return tiff_field_item(source->file, field, index, value);
}

static void tiff_buffer_source_init(const QwTiffFile *file,
                                    const QwTiffDirectory *directory,
                                    QwTiffBufferSource *context,
                                    QwTiffTagSource *source)
{
    context->file = file;
    context->directory = directory;
    source->context = context;
    source->find = tiff_buffer_source_find;
    source->item = tiff_buffer_source_item;
}

static int tiff_read_repeated_sample(const QwTiffTagSource *source,
                                     uint16_t tag, uint16_t samples,
                                     uint64_t fallback, uint64_t *first_value)
{
    QwTiffField field;
    uint64_t value;
    uint64_t i;
    if (!source->find(source->context, tag, &field)) {
        *first_value = fallback;
        return 1;
    }
    if (!field.count || (field.count != 1u && field.count != samples) ||
        !source->item(source->context, &field, 0u, &value)) {
        return 0;
    }
    for (i = 1u; i < field.count; ++i) {
        uint64_t next;
        if (!source->item(source->context, &field, i, &next) ||
            next != value) {
            return 0;
        }
    }
    *first_value = value;
    return 1;
}

QW_TIFF_LOCAL QwStatus tiff_parse_image_info_from(const QwTiffTagSource *source,
                                                  int allow_large,
                                                  QwTiffImageInfo *info)
{
    uint64_t value;
    uint64_t width;
    uint64_t height;
    uint64_t rows_per_strip;
    uint64_t bits;
    uint64_t samples;
    uint64_t compression;
    uint64_t photometric;
    uint64_t orientation;
    uint64_t fill_order;
    uint64_t planar;
    uint64_t predictor;
    uint64_t t6_options;
    uint64_t sample_format;
    uint64_t pixels;
    size_t row_bits;
    memset(info, 0, sizeof(*info));
    if (!tiff_source_tag_scalar(source, TIFF_TAG_IMAGE_WIDTH, 0u, &width,
                                NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_IMAGE_LENGTH, 0u, &height,
                                NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_SAMPLES_PER_PIXEL, 1u,
                                &samples, NULL) ||
        !width || !height || width > UINT32_MAX || height > UINT32_MAX ||
        !samples || samples > 5u ||
        !tiff_source_tag_scalar(source, TIFF_TAG_COMPRESSION, 1u,
                                &compression, NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_PHOTOMETRIC, 0u,
                                &photometric, NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_ORIENTATION, 1u,
                                &orientation, NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_FILL_ORDER, 1u,
                                &fill_order, NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_PLANAR_CONFIGURATION, 1u,
                                &planar, NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_PREDICTOR, 1u, &predictor,
                                NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_T6_OPTIONS, 0u,
                                &t6_options, NULL) ||
        !tiff_read_repeated_sample(source, TIFF_TAG_BITS_PER_SAMPLE,
                                   (uint16_t)samples, 1u, &bits) ||
        !tiff_read_repeated_sample(source, TIFF_TAG_SAMPLE_FORMAT,
                                   (uint16_t)samples, 1u, &sample_format)) {
        return QW_STATUS_ERR_FORMAT;
    }
    if (!tiff_source_tag_scalar(source, TIFF_TAG_ROWS_PER_STRIP, height,
                                &rows_per_strip, NULL) ||
        !rows_per_strip || rows_per_strip > UINT32_MAX || orientation < 1u ||
        orientation > 8u || fill_order < 1u || fill_order > 2u || planar != 1u ||
        compression > UINT16_MAX ||
        (sample_format != 1u && sample_format != 3u) ||
        (sample_format == 1u
             ? (bits != 1u && bits != 2u && bits != 4u && bits != 8u &&
                bits != 16u && bits != 32u)
             : (sample_format == 3u
                    ? (bits != 16u && bits != 32u && bits != 64u)
                    : 1)) ||
        (predictor != 1u && predictor != 2u && predictor != 3u)) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (sample_format == 3u) {
        info->is_float = 1;
        if ((predictor != 1u && predictor != 3u) ||
            (samples != 1u && samples != 3u) ||
            (photometric != QW_TIFF_PHOTOMETRIC_WHITE_IS_ZERO &&
             photometric != QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO &&
             photometric != QW_TIFF_PHOTOMETRIC_RGB)) {
            info->is_float = 0;
            return QW_STATUS_ERR_UNSUPPORTED;
        }
    }
    if (predictor == 2u && bits != 8u && bits != 16u) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (predictor == 3u &&
        (!info->is_float ||
         (bits != 16u && bits != 24u && bits != 32u && bits != 64u))) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (compression == QW_TIFF_COMPRESSION_CCITT_G3 ||
        compression == QW_TIFF_COMPRESSION_CCITT_G4) {
        uint64_t t4_options = 0u;
        if (bits != 1u || samples != 1u) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        if (compression == QW_TIFF_COMPRESSION_CCITT_G3 &&
            tiff_source_tag_scalar(source, TIFF_TAG_T4_OPTIONS, 0u,
                                   &t4_options, NULL) &&
            (t4_options & 1u)) {
            info->t4_2d = 1;
        }
    }
    if (photometric == QW_TIFF_PHOTOMETRIC_WHITE_IS_ZERO ||
        photometric == QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO) {
        if (samples == 1u || samples == 2u) info->base_samples = 1u;
        else return QW_STATUS_ERR_UNSUPPORTED;
        info->output_channels = 1;
    } else if (photometric == QW_TIFF_PHOTOMETRIC_RGB ||
               photometric == QW_TIFF_PHOTOMETRIC_YCBCR) {
        if (samples != 3u && samples != 4u) return QW_STATUS_ERR_UNSUPPORTED;
        if (!info->is_float && bits != 8u && bits != 16u && bits != 32u) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        info->base_samples = 3u;
        info->output_channels = 3;
    } else if (photometric == QW_TIFF_PHOTOMETRIC_PALETTE) {
        if (samples != 1u && samples != 2u) return QW_STATUS_ERR_UNSUPPORTED;
        if (bits > 8u) return QW_STATUS_ERR_UNSUPPORTED;
        info->base_samples = 1u;
        info->output_channels = 3;
    } else if (photometric == QW_TIFF_PHOTOMETRIC_SEPARATED) {
        if (samples != 4u && samples != 5u) return QW_STATUS_ERR_UNSUPPORTED;
        if (bits != 8u && bits != 16u) return QW_STATUS_ERR_UNSUPPORTED;
        info->base_samples = 4u;
        info->output_channels = 3;
    } else {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (samples != info->base_samples && samples != info->base_samples + 1u) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (samples == info->base_samples + 1u) {
        QwTiffField extra;
        if (!source->find(source->context, TIFF_TAG_EXTRA_SAMPLES, &extra) ||
            extra.count != 1u ||
            !source->item(source->context, &extra, 0u, &value) ||
            (value != 1u && value != 2u)) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        info->extra_sample_type = (uint16_t)value;
        /* M7: both alpha kinds are returned straight as RGBA32. Unassociated
         * (2) is copied verbatim (M6 semantics). Associated (1) stores
         * colour premultiplied by alpha and is de-premultiplied by the pixel
         * converter (see the header for the exact formula). */
        info->output_channels = 4;
    }
    if (width > SIZE_MAX / samples || width * samples > SIZE_MAX / bits) {
        return QW_STATUS_ERR_FORMAT;
    }
    row_bits = (size_t)width * samples * (size_t)bits;
    if (row_bits > SIZE_MAX - 7u) return QW_STATUS_ERR_FORMAT;
    info->source_row_bytes = (row_bits + 7u) / 8u;
    if (height > SIZE_MAX / width) return QW_STATUS_ERR_FORMAT;
    if (!allow_large &&
        !tiff_dimensions_within_limits((uint32_t)width, (uint32_t)height)) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    pixels = width * height;
    if (pixels > SIZE_MAX / (size_t)info->output_channels) {
        return QW_STATUS_ERR_FORMAT;
    }
    info->output_pixel_count = (size_t)pixels;
    info->output_size = info->output_pixel_count * (size_t)info->output_channels;
    info->width = (uint32_t)width;
    info->height = (uint32_t)height;
    info->rows_per_strip = (uint32_t)rows_per_strip;
    info->bits_per_sample = (uint16_t)bits;
    info->samples_per_pixel = (uint16_t)samples;
    info->compression = (uint16_t)compression;
    info->photometric = (uint16_t)photometric;
    info->orientation = (uint16_t)orientation;
    info->fill_order = (uint16_t)fill_order;
    info->planar_configuration = (uint16_t)planar;
    info->predictor = (uint16_t)predictor;
    info->sample_format = (uint16_t)sample_format;
    info->output_photometric = (int)photometric;
    if (photometric == QW_TIFF_PHOTOMETRIC_YCBCR) {
        if (compression != QW_TIFF_COMPRESSION_JPEG &&
            compression != QW_TIFF_COMPRESSION_JPEG_OLD) {
            /* Uncompressed YCbCr with 1x1 chroma is converted below. */
            if (bits != 8u || samples != 3u) {
                return QW_STATUS_ERR_UNSUPPORTED;
            }
        }
        info->output_photometric = QW_TIFF_PHOTOMETRIC_RGB;
    }
    if (source->find(source->context, TIFF_TAG_TILE_OFFSETS,
                     &info->tile_offsets_field) &&
        source->find(source->context, TIFF_TAG_TILE_BYTE_COUNTS,
                     &info->tile_byte_counts_field)) {
        uint64_t tile_width = 0u;
        uint64_t tile_length = 0u;
        if (!tiff_source_tag_scalar(source, TIFF_TAG_TILE_WIDTH, 0u,
                                    &tile_width, NULL) ||
            !tiff_source_tag_scalar(source, TIFF_TAG_TILE_LENGTH, 0u,
                                    &tile_length, NULL) ||
            !tile_width || !tile_length || tile_width > UINT32_MAX ||
            tile_length > UINT32_MAX || (bits != 8u && bits != 16u)) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        info->tiled = 1;
        info->tile_width = (uint32_t)tile_width;
        info->tile_length = (uint32_t)tile_length;
        info->tile_offsets = &info->tile_offsets_field;
        info->tile_byte_counts = &info->tile_byte_counts_field;
    } else {
        if (!source->find(source->context, TIFF_TAG_STRIP_OFFSETS,
                          &info->strip_offsets_field) ||
            !source->find(source->context, TIFF_TAG_STRIP_BYTE_COUNTS,
                          &info->strip_byte_counts_field)) {
            return QW_STATUS_ERR_UNSUPPORTED;
        }
        info->strip_offsets = &info->strip_offsets_field;
        info->strip_byte_counts = &info->strip_byte_counts_field;
    }
    if (source->find(source->context, TIFF_TAG_COLOR_MAP,
                     &info->color_map_field)) {
        info->color_map = &info->color_map_field;
    }
    if (source->find(source->context, TIFF_TAG_JPEG_TABLES,
                     &info->jpeg_tables_field)) {
        info->jpeg_tables = &info->jpeg_tables_field;
    }
    if (info->photometric == QW_TIFF_PHOTOMETRIC_PALETTE) {
        uint64_t entries = UINT64_C(1) << bits;
        if (!info->color_map || info->color_map->type != 3u ||
            info->color_map->count != entries * 3u) {
            return QW_STATUS_ERR_FORMAT;
        }
    }
    if ((compression == QW_TIFF_COMPRESSION_CCITT_G3 ||
         compression == QW_TIFF_COMPRESSION_CCITT_G4) &&
        (bits != 1u || samples != 1u ||
         (photometric != QW_TIFF_PHOTOMETRIC_WHITE_IS_ZERO &&
          photometric != QW_TIFF_PHOTOMETRIC_BLACK_IS_ZERO))) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (compression == QW_TIFF_COMPRESSION_CCITT_G4 && t6_options != 0u) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    if (compression != QW_TIFF_COMPRESSION_NONE &&
        compression != QW_TIFF_COMPRESSION_CCITT_G3 &&
        compression != QW_TIFF_COMPRESSION_CCITT_G4 &&
        compression != QW_TIFF_COMPRESSION_LZW &&
        compression != QW_TIFF_COMPRESSION_JPEG &&
        compression != QW_TIFF_COMPRESSION_JPEG_OLD &&
        compression != QW_TIFF_COMPRESSION_DEFLATE &&
        compression != QW_TIFF_COMPRESSION_DEFLATE_OLD &&
        compression != QW_TIFF_COMPRESSION_PACKBITS) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    return QW_STATUS_OK;
}

QW_TIFF_LOCAL QwStatus tiff_parse_image_info(const QwTiffFile *file,
                                             const QwTiffDirectory *directory,
                                             QwTiffImageInfo *info)
{
    QwTiffBufferSource context;
    QwTiffTagSource source;
    tiff_buffer_source_init(file, directory, &context, &source);
    return tiff_parse_image_info_from(&source, 0, info);
}

/* Fills the directory-level view from raw tags. Returns 1 on success. */
QW_TIFF_LOCAL int tiff_read_raw_page_info_from(
    const QwTiffTagSource *source, const QwTiffDirectoryMeta *meta,
    QwTiffPageInfo *info)
{
    uint64_t value;
    uint64_t width;
    uint64_t height;
    uint64_t samples;
    uint64_t bits;
    QwTiffField field;
    memset(info, 0, sizeof(*info));
    if (!tiff_source_tag_scalar(source, TIFF_TAG_IMAGE_WIDTH, 0u, &width,
                                NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_IMAGE_LENGTH, 0u, &height,
                                NULL) ||
        !tiff_source_tag_scalar(source, TIFF_TAG_SAMPLES_PER_PIXEL, 1u,
                                &samples, NULL) ||
        !width || !height || width > UINT32_MAX || height > UINT32_MAX ||
        !samples || samples > UINT16_MAX) {
        return 0;
    }
    info->width = (uint32_t)width;
    info->height = (uint32_t)height;
    info->samples_per_pixel = (uint16_t)samples;
    info->ifd_offset = meta->ifd_offset;
    info->entry_count = meta->entry_count;
    info->next_ifd_offset = meta->next_ifd;
    info->big_tiff = (uint8_t)meta->big_tiff;
    info->big_endian = (uint8_t)meta->big_endian;

    if (tiff_source_tag_scalar(source, TIFF_TAG_BITS_PER_SAMPLE, 1u, &bits,
                               NULL)) {
        info->bits_per_sample = (uint16_t)(bits > UINT16_MAX ? 0u : bits);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_COMPRESSION, 1u, &value,
                               NULL)) {
        info->compression = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_PHOTOMETRIC, 0u, &value,
                               NULL)) {
        info->photometric = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_ORIENTATION, 1u, &value,
                               NULL)) {
        info->orientation = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_FILL_ORDER, 1u, &value,
                               NULL)) {
        info->fill_order = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_PLANAR_CONFIGURATION, 1u,
                               &value, NULL)) {
        info->planar_configuration = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_PREDICTOR, 1u, &value,
                               NULL)) {
        info->predictor = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_SAMPLE_FORMAT, 1u, &value,
                               NULL)) {
        info->sample_format = (uint16_t)(value > UINT16_MAX ? 0u : value);
    }
    if (tiff_source_tag_scalar(source, TIFF_TAG_ROWS_PER_STRIP, height,
                               &value, NULL)) {
        info->rows_per_strip = (uint32_t)(value > UINT32_MAX ? 0u : value);
    }
    if (source->find(source->context, TIFF_TAG_TILE_OFFSETS, &field)) {
        info->tiled = 1;
        if (tiff_source_tag_scalar(source, TIFF_TAG_TILE_WIDTH, 0u,
                                   &value, NULL) &&
            value <= UINT32_MAX) {
            info->tile_width = (uint32_t)value;
        }
        if (tiff_source_tag_scalar(source, TIFF_TAG_TILE_LENGTH, 0u,
                                   &value, NULL) &&
            value <= UINT32_MAX) {
            info->tile_length = (uint32_t)value;
        }
    }
    if (source->find(source->context, TIFF_TAG_EXTRA_SAMPLES, &field) &&
        field.count && source->item(source->context, &field, 0u, &value) &&
        value <= 2u) {
        info->extra_sample_type = (uint16_t)value;
        info->has_alpha = (uint8_t)(value != 0u);
    }

    /* Determine whether the legacy pixel decoder accepts this page, and fill
     * the upright geometry from the validated metadata when it does. */
    {
        QwTiffImageInfo parsed;
        QwStatus status = tiff_parse_image_info_from(source, 0, &parsed);
        info->decode_supported = status == QW_STATUS_OK;
        info->decode_status = status;
        if (status == QW_STATUS_OK) {
            info->output_width =
                parsed.orientation >= 5u ? parsed.height : parsed.width;
            info->output_height =
                parsed.orientation >= 5u ? parsed.width : parsed.height;
            info->output_channels = (uint16_t)parsed.output_channels;
            info->bits_per_sample = parsed.bits_per_sample;
            info->samples_per_pixel = parsed.samples_per_pixel;
            info->compression = parsed.compression;
            info->photometric = parsed.photometric;
            info->orientation = parsed.orientation;
            info->fill_order = parsed.fill_order;
            info->planar_configuration = parsed.planar_configuration;
            info->predictor = parsed.predictor;
            info->sample_format = parsed.sample_format;
            info->extra_sample_type = parsed.extra_sample_type;
            info->has_alpha = (uint8_t)(parsed.extra_sample_type != 0u);
            info->rows_per_strip = parsed.rows_per_strip;
            info->tiled = (uint8_t)parsed.tiled;
            info->tile_width = parsed.tile_width;
            info->tile_length = parsed.tile_length;
        } else {
            info->output_width =
                info->orientation >= 5u ? info->height : info->width;
            info->output_height =
                info->orientation >= 5u ? info->width : info->height;
            info->output_channels = 0u;
        }
    }
    return 1;
}

QwStatus qwtiff_page_info(const uint8_t *data, size_t size, size_t page_index,
                          QwTiffPageInfo *out_info)
{
    QwTiffFile file;
    QwTiffDirectory directory;
    QwTiffBufferSource context;
    QwTiffTagSource source;
    QwTiffDirectoryMeta meta;
    QwStatus status = QW_STATUS_OK;
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!data || !size || !out_info) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if (!tiff_parse_header(&file, data, size)) return QW_STATUS_ERR_FORMAT;
    if (!tiff_get_page_directory(&file, page_index, &directory, &status)) {
        return status == QW_STATUS_OK ? QW_STATUS_ERR_FORMAT : status;
    }
    tiff_buffer_source_init(&file, &directory, &context, &source);
    meta.ifd_offset = (uint64_t)directory.entries_offset -
                      (file.big_tiff ? 8u : 2u);
    meta.entry_count = directory.entry_count;
    meta.next_ifd = directory.next_ifd;
    meta.big_tiff = file.big_tiff;
    meta.big_endian = file.big_endian;
    if (!tiff_read_raw_page_info_from(&source, &meta, out_info)) {
        return QW_STATUS_ERR_FORMAT;
    }
    return QW_STATUS_OK;
}
