static QwStatus ts_decode_core(TsCtx *ctx, const QwTiffStreamOptions *options,
                               const TsPage *page, TsBlockCache *cache,
                               uint8_t *out_rgba, size_t out_size, TsRun *run,
                               uint64_t meta_in_working,
                               uint64_t meta_in_index, int *out_cached_used)
{
    const QwTiffImageInfo *info = &page->info;
    const TsGeom *geom = &page->geom;
    uint32_t out_w, out_h;
    uint64_t out_bytes;
    uint32_t scale_num = options->scale_num;
    uint32_t scale_den = options->scale_den;
    int rational = options->sampling == 2u;
    TsAxis axis_x, axis_y;
    uint64_t sx0, sx1, sy0, sy1;
    uint64_t bx0, bx1, by0, by1;
    uint64_t max_comp = 0u;
    uint64_t max_scratch = 0u;
    uint64_t temp_peak;
    uint64_t working;
    uint8_t *block_buf = NULL;
    uint8_t *comp_buf = NULL;
    uint32_t bx, by;
    QwTiffPixelEnv env;
    int scratch_unknown = 0;
    int cache_used = 0;
    QwStatus status = QW_STATUS_OK;

    run->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    if (info->compression == QW_TIFF_COMPRESSION_JPEG ||
        info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) {
        scratch_unknown = 1;
    }
    /* --- window / output geometry --- */
    if (options->x >= info->width || options->y >= info->height ||
        options->width > info->width - options->x ||
        options->height > info->height - options->y) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    out_w = options->out_width ? options->out_width : options->width;
    out_h = options->out_height ? options->out_height : options->height;
    if (!out_w || !out_h) return QW_STATUS_ERR_INVALID_ARGUMENT;
    if ((uint64_t)out_h > UINT64_MAX / ((uint64_t)out_w * 4u)) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT;
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    out_bytes = (uint64_t)out_w * (uint64_t)out_h * 4u;
    if (out_bytes > SIZE_MAX || out_bytes != (uint64_t)out_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    run->out_w = out_w;
    run->out_h = out_h;
    run->output_pixels = (uint64_t)out_w * out_h;
    run->output_bytes = out_bytes;
    if (options->max_output_bytes &&
        out_bytes > options->max_output_bytes) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT;
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    if (rational) {
        uint64_t scaled_x;
        uint64_t scaled_y;
        if (options->scale_origin_x > INT64_MAX - (int64_t)out_w ||
            options->scale_origin_y > INT64_MAX - (int64_t)out_h ||
            options->scale_origin_x < INT64_MIN + (int64_t)out_w ||
            options->scale_origin_y < INT64_MIN + (int64_t)out_h) {
            run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        scaled_x = ts_rational_scaled(info->width, scale_num, scale_den);
        scaled_y = ts_rational_scaled(info->height, scale_num, scale_den);
        if (scaled_x > UINT32_MAX || scaled_y > UINT32_MAX) {
            run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        }
        ts_axis_init_rational(&axis_x, out_w, info->width, scale_num,
                              scale_den, (uint32_t)scaled_x,
                              options->scale_origin_x,
                              (options->flags &
                               QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL) != 0u &&
                                  ts_orientation_reverses_x(
                                      info->orientation));
        ts_axis_init_rational(&axis_y, out_h, info->height, scale_num,
                              scale_den, (uint32_t)scaled_y,
                              options->scale_origin_y,
                              (options->flags &
                               QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL) != 0u &&
                                  ts_orientation_reverses_y(
                                      info->orientation));
        if (axis_x.lo >= axis_x.hi || axis_y.lo >= axis_y.hi) {
            /* Everything transparent: no block is needed or read. */
            if (options->max_working_bytes &&
                meta_in_working > options->max_working_bytes) {
                run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
                return QW_STATUS_ERR_RESOURCE_LIMIT;
            }
            memset(out_rgba, 0, (size_t)out_bytes);
            run->working_peak = meta_in_working;
            run->temp_peak = 0u;
            run->block_peak = 0u;
            run->index_bytes = meta_in_index;
            run->bytes_requested = ctx->bytes_requested;
            run->bytes_read = ctx->bytes_read;
            if (scratch_unknown) {
                run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
            }
            return QW_STATUS_OK;
        }
    } else {
        ts_axis_init_nearest(&axis_x, options->x, options->width, out_w);
        ts_axis_init_nearest(&axis_y, options->y, options->height, out_h);
    }

    /* --- source rectangle touched by the request --- */
    if (!rational) {
        sx0 = options->x;
        sx1 = (uint64_t)options->x + options->width;
        sy0 = options->y;
        sy1 = (uint64_t)options->y + options->height;
    } else {
        sx0 = ts_axis_value(&axis_x, axis_x.lo);
        sx1 = (uint64_t)ts_axis_value(&axis_x, axis_x.hi - 1u) + 1u;
        sy0 = ts_axis_value(&axis_y, axis_y.lo);
        sy1 = (uint64_t)ts_axis_value(&axis_y, axis_y.hi - 1u) + 1u;
    }
    if (geom->tiled) {
        bx0 = sx0 / geom->block_width;
        bx1 = (sx1 - 1u) / geom->block_width + 1u;
        by0 = sy0 / geom->block_height;
        by1 = (sy1 - 1u) / geom->block_height + 1u;
    } else {
        bx0 = 0u;
        bx1 = 1u;
        by0 = sy0 / geom->strip_rows;
        by1 = (sy1 - 1u) / geom->strip_rows + 1u;
    }

    /* --- pass 1: per-block geometry, descriptors and the working bound --- */
    for (by = (uint32_t)by0; by < (uint32_t)by1; ++by) {
        for (bx = (uint32_t)bx0; bx < (uint32_t)bx1; ++bx) {
            uint64_t block = (uint64_t)by * geom->across + bx;
            uint64_t x0, x1, y0, y1;
            uint32_t rows, width_used;
            size_t row_bytes, decoded_bytes;
            uint32_t ox0, ox1, oy0, oy1;
            uint64_t off, len, scratch;
            if (ctx->cancel && ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            ts_block_shape(page, block, &x0, &x1, &y0, &y1, &rows, &row_bytes,
                           &decoded_bytes, &width_used);
            (void)width_used;
            ox0 = ts_axis_first_at_least(&axis_x, (uint32_t)x0);
            ox1 = ts_axis_first_at_least(&axis_x, (uint32_t)x1);
            oy0 = ts_axis_first_at_least(&axis_y, (uint32_t)y0);
            oy1 = ts_axis_first_at_least(&axis_y, (uint32_t)y1);
            if (ox0 >= ox1 || oy0 >= oy1) continue;
            status = ts_block_descriptor(ctx, page, cache, block, &off, &len);
            if (status != QW_STATUS_OK) goto fail;
            (void)off;
            scratch = ts_scratch_bound(page, (uint64_t)decoded_bytes, len);
            if (len > max_comp) max_comp = len;
            if (scratch > max_scratch) max_scratch = scratch;
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
        }
    }
    if (max_comp > UINT64_MAX - max_scratch) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    temp_peak = max_comp + max_scratch;
    if (meta_in_working > UINT64_MAX - geom->block_max_bytes ||
        meta_in_working + geom->block_max_bytes > UINT64_MAX - temp_peak) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    working = meta_in_working + geom->block_max_bytes + temp_peak;
    run->working_peak = working;
    run->temp_peak = temp_peak;
    run->block_peak = geom->block_max_bytes;
    if (options->max_working_bytes && working > options->max_working_bytes) {
        run->fallback = QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING;
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        goto fail;
    }
    run->index_bytes = meta_in_index;

    /* --- allocations (all budget checks are already done) --- */
    memset(out_rgba, 0, (size_t)out_bytes);
    /* Reject object sizes outside the addressable pointer-difference range. */
    if (geom->block_max_bytes > PTRDIFF_MAX || max_comp > PTRDIFF_MAX) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    block_buf = (uint8_t *)malloc(geom->block_max_bytes
                                      ? (size_t)geom->block_max_bytes
                                      : 1u);
    if (!block_buf) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto fail;
    }
    if (max_comp) {
        comp_buf = (uint8_t *)malloc((size_t)max_comp);
        if (!comp_buf) {
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto fail;
        }
    }
    env.info = info;
    env.big_endian = page->big_endian;
    env.palette = page->palette;
    env.palette_entries = page->palette_entries;

    /* --- pass 2: decode each needed block once and scatter its pixels --- */
    for (by = (uint32_t)by0; by < (uint32_t)by1; ++by) {
        for (bx = (uint32_t)bx0; bx < (uint32_t)bx1; ++bx) {
            uint64_t block = (uint64_t)by * geom->across + bx;
            uint64_t x0, x1, y0, y1;
            uint32_t rows, width_used;
            size_t row_bytes, decoded_bytes;
            uint32_t ox0, ox1, oy0, oy1;
            uint64_t off, len;
            QwTiffScratchStats scratch;
            uint32_t oy;
            int cached_desc = 0;
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            ts_block_shape(page, block, &x0, &x1, &y0, &y1, &rows, &row_bytes,
                           &decoded_bytes, &width_used);
            ox0 = ts_axis_first_at_least(&axis_x, (uint32_t)x0);
            ox1 = ts_axis_first_at_least(&axis_x, (uint32_t)x1);
            oy0 = ts_axis_first_at_least(&axis_y, (uint32_t)y0);
            oy1 = ts_axis_first_at_least(&axis_y, (uint32_t)y1);
            if (ox0 >= ox1 || oy0 >= oy1) continue;
            if (cache && cache->desc && cache->valid &&
                block < cache->blocks_total && cache->valid[block]) {
                cached_desc = 1;
            }
            status = ts_block_descriptor(ctx, page, cache, block, &off, &len);
            if (status != QW_STATUS_OK) goto fail;
            if (cached_desc) cache_used = 1;
            if (len > max_comp) { /* cannot happen: pass 1 saw every block */
                status = QW_STATUS_ERR_FORMAT;
                goto fail;
            }
            if (len) {
                status = ts_read(ctx, off, comp_buf, (size_t)len);
                if (status != QW_STATUS_OK) goto fail;
            }
            if (ts_poll(ctx)) {
                status = QW_STATUS_ERR_CANCELLED;
                goto fail;
            }
            memset(&scratch, 0, sizeof(scratch));
            status = tiff_decode_block_buffer(
                comp_buf, (size_t)len, page->tables, page->tables_size, info,
                page->big_endian, width_used, rows, row_bytes, block_buf,
                decoded_bytes, &scratch);
            if (status != QW_STATUS_OK) goto fail;
            if (scratch.codec_internal_unknown) scratch_unknown = 1;
            run->blocks_decoded++;
            if (geom->tiled) {
                run->tiles_decoded++;
            } else {
                run->strips_decoded++;
            }
            run->source_rows += rows;
            run->source_pixels += (uint64_t)width_used * (uint64_t)rows;
            run->decoded_bytes += decoded_bytes;
            for (oy = oy0; oy < oy1; ++oy) {
                uint32_t sy = ts_axis_value(&axis_y, oy);
                const uint8_t *row =
                    block_buf + (size_t)(sy - (uint32_t)y0) * row_bytes;
                uint8_t *out_row = out_rgba + (size_t)oy * out_w * 4u;
                uint32_t ox;
                if (ctx->cancel && ts_poll(ctx)) {
                    status = QW_STATUS_ERR_CANCELLED;
                    goto fail;
                }
                for (ox = ox0; ox < ox1; ++ox) {
                    uint32_t sx = ts_axis_value(&axis_x, ox);
                    uint8_t rgba[4];
                    uint32_t lx = sx - (uint32_t)x0;
                    if (!tiff_pixel_rgba(&env, row, lx, rgba)) {
                        status = QW_STATUS_ERR_FORMAT;
                        goto fail;
                    }
                    memcpy(out_row + (size_t)ox * 4u, rgba, 4u);
                }
            }
        }
    }
    if (ctx->cancel && ts_poll(ctx)) {
        status = QW_STATUS_ERR_CANCELLED;
        goto fail;
    }
    free(block_buf);
    free(comp_buf);
    if (scratch_unknown) run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
    if (out_cached_used) *out_cached_used = cache_used;
    run->bytes_requested = ctx->bytes_requested;
    run->bytes_read = ctx->bytes_read;
    return QW_STATUS_OK;

fail:
    free(block_buf);
    free(comp_buf);
    run->bytes_requested = ctx->bytes_requested;
    run->bytes_read = ctx->bytes_read;
    if (run->fallback == QW_TIFF_STREAM_FALLBACK_NONE) {
        run->fallback = ts_fallback_for_status(status, 0, 1, 0);
    }
    if (scratch_unknown) {
        run->flags |= QW_TIFF_STREAM_STATS_SCRATCH_UNKNOWN;
    }
    return status;
}

/* ------------------------------------------------------------- probe ------ */

static int ts_estimate_working(const QwTiffImageInfo *info,
                               const TsGeom *geom, uint64_t palette_bytes,
                               uint64_t tables_bytes, uint64_t *out)
{
    uint64_t comp_est;
    uint64_t scratch_est;
    uint64_t row_bytes =
        geom->tiled ? geom->tile_row_bytes : geom->source_row_bytes;
    uint64_t total;
    if (geom->block_max_bytes > (UINT64_MAX - 4096u) / 2u) return 0;
    comp_est = 2u * geom->block_max_bytes + 4096u;
    scratch_est = geom->block_max_bytes;
    if (row_bytes > scratch_est) scratch_est = row_bytes;
    if (info->compression == QW_TIFF_COMPRESSION_JPEG ||
        info->compression == QW_TIFF_COMPRESSION_JPEG_OLD) {
        if (tables_bytes > UINT64_MAX - comp_est - 8u) return 0;
        if (tables_bytes + comp_est + 8u > scratch_est) {
            scratch_est = tables_bytes + comp_est + 8u;
        }
    }
    if (palette_bytes > UINT64_MAX - tables_bytes) return 0;
    if (geom->block_max_bytes > UINT64_MAX - comp_est ||
        geom->block_max_bytes + comp_est > UINT64_MAX - scratch_est) {
        return 0;
    }
    total = palette_bytes + tables_bytes + geom->block_max_bytes + comp_est +
            scratch_est;
    *out = total;
    return 1;
}

QwStatus qwtiff_stream_probe(const QwTiffStreamOptions *options,
                             QwTiffStreamProbe *out_probe)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    uint32_t page_count = 0u;
    QwStatus status;
    TsTagCtx tag_ctx;
    QwTiffTagSource source;
    QwTiffImageInfo info;
    TsGeom geom;
    uint64_t value;
    uint64_t table_bytes = 0u;
    uint64_t palette_bytes = 0u;
    int info_ok = 0;

    if (!out_probe) return QW_STATUS_ERR_INVALID_ARGUMENT;
    memset(out_probe, 0, sizeof(*out_probe));
    out_probe->struct_size = sizeof(*out_probe);
    out_probe->index_limit_bytes = QW_TIFF_STREAM_INDEX_LIMIT_BYTES;
    out_probe->session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
    if (!options || options->struct_size != sizeof(*options) ||
        (options->flags & ~(QW_TIFF_STREAM_FLAG_STORED_ORIENTATION |
                            QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL)) != 0u ||
        options->reserved != 0u ||
        !options->read_at) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_init(&ctx, options->read_at, options->user, options->total_size,
                options->cancel, options->cancel_user);
    memset(&header, 0, sizeof(header));
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) return status;
    status = ts_walk_count(&ctx, &header, &page_count);
    if (status != QW_STATUS_OK) return status;
    if (options->page_index >= page_count) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    status = ts_scan_page(&ctx, &header, options->page_index, &dir);
    if (status != QW_STATUS_OK) return status;
    out_probe->page_index = options->page_index;
    out_probe->page_count = page_count;
    out_probe->next_ifd_offset = dir.next_ifd;

    tag_ctx.ctx = &ctx;
    tag_ctx.dir = &dir;
    tag_ctx.big_endian = header.big_endian;
    source.context = &tag_ctx;
    source.find = ts_source_find;
    source.item = ts_source_item;

    /* Raw geometry (available even when the page is not streamable). */
    if (tiff_source_tag_scalar(&source, TIFF_TAG_IMAGE_WIDTH, 0u, &value,
                               NULL)) {
        out_probe->width = value <= UINT32_MAX ? (uint32_t)value : 0u;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_IMAGE_LENGTH, 0u, &value,
                               NULL)) {
        out_probe->height = value <= UINT32_MAX ? (uint32_t)value : 0u;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_BITS_PER_SAMPLE, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->bits_per_sample = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_SAMPLES_PER_PIXEL, 1u,
                               &value, NULL) && value <= UINT16_MAX) {
        out_probe->samples_per_pixel = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_COMPRESSION, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->compression = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_PHOTOMETRIC, 0u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->photometric = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_ORIENTATION, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->orientation = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_PREDICTOR, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->predictor = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_SAMPLE_FORMAT, 1u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->sample_format = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_EXTRA_SAMPLES, 0u, &value,
                               NULL) && value <= UINT16_MAX) {
        out_probe->extra_sample_type = (uint16_t)value;
    }
    if (tiff_source_tag_scalar(&source, TIFF_TAG_ROWS_PER_STRIP, 0u, &value,
                               NULL) && value <= UINT32_MAX) {
        out_probe->rows_per_strip = (uint32_t)value;
    }
    if (ts_field(&dir, TIFF_TAG_TILE_OFFSETS)) {
        out_probe->tiled = 1u;
        if (tiff_source_tag_scalar(&source, TIFF_TAG_TILE_WIDTH, 0u, &value,
                                   NULL) && value <= UINT32_MAX) {
            out_probe->tile_width = (uint32_t)value;
        }
        if (tiff_source_tag_scalar(&source, TIFF_TAG_TILE_LENGTH, 0u, &value,
                                   NULL) && value <= UINT32_MAX) {
            out_probe->tile_length = (uint32_t)value;
        }
    }
    out_probe->big_tiff = (uint16_t)header.big_tiff;
    out_probe->big_endian = (uint16_t)header.big_endian;
    out_probe->output_width = out_probe->orientation >= 5u
                                  ? out_probe->height
                                  : out_probe->width;
    out_probe->output_height = out_probe->orientation >= 5u
                                   ? out_probe->width
                                   : out_probe->height;
    if (out_probe->rows_per_strip == 0u && !out_probe->tiled) {
        out_probe->rows_per_strip = out_probe->height;
    }

    memset(&info, 0, sizeof(info));
    status = tiff_parse_image_info_from(&source, 1, &info);
    if (status == QW_STATUS_ERR_FORMAT) return status;
    if (status == QW_STATUS_OK) {
        info_ok = 1;
    }
    if (!info_ok) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->output_channels = (uint16_t)info.output_channels;
    out_probe->output_width =
        info.orientation >= 5u ? info.height : info.width;
    out_probe->output_height =
        info.orientation >= 5u ? info.width : info.height;
    memset(&geom, 0, sizeof(geom));
    status = ts_geometry(&info, &geom);
    if (status != QW_STATUS_OK) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->blocks_total = geom.blocks_total;
    out_probe->block_bytes = geom.block_max_bytes;
    if (info.photometric == QW_TIFF_PHOTOMETRIC_PALETTE) {
        palette_bytes = (UINT64_C(1) << info.bits_per_sample) * 3u;
    }
    {
        TsField *tables = ts_field(&dir, TIFF_TAG_JPEG_TABLES);
        if (tables && (info.compression == QW_TIFF_COMPRESSION_JPEG ||
                       info.compression == QW_TIFF_COMPRESSION_JPEG_OLD)) {
            table_bytes = tables->count * (uint64_t)ts_type_size(tables->type);
        }
    }
    if (!ts_estimate_working(&info, &geom, palette_bytes, table_bytes,
                             &out_probe->working_bytes)) {
        out_probe->working_bytes = 0u;
    }
    if (info.orientation != 1u &&
        (options->flags & QW_TIFF_STREAM_FLAG_STORED_ORIENTATION) == 0u) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_ORIENTATION;
        return QW_STATUS_OK;
    }
    if (ts_is_cmyk_jpeg(&info) || out_probe->working_bytes == 0u) {
        out_probe->stream_supported = 0u;
        out_probe->fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        return QW_STATUS_OK;
    }
    out_probe->stream_supported = 1u;
    out_probe->fallback = QW_TIFF_STREAM_FALLBACK_NONE;
    return QW_STATUS_OK;
}

uint64_t qwtiff_stream_working_bytes(const QwTiffStreamProbe *probe)
{
    return probe ? probe->working_bytes : 0u;
}

/* ---------------------------------------------------- stateless decode ---- */

QwStatus qwtiff_decode_region_stream(uint32_t page_index,
                                     const QwTiffStreamOptions *options,
                                     uint8_t *out_rgba, size_t out_size,
                                     QwTiffStreamStats *out_stats)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    TsPage page;
    TsRun run;
    uint32_t page_count = 0u;
    QwStatus status;
    int orientation_bad = 0;

    memset(&page, 0, sizeof(page));
    memset(&run, 0, sizeof(run));
    if (out_stats) {
        memset(out_stats, 0, sizeof(*out_stats));
        out_stats->struct_size = sizeof(*out_stats);
        out_stats->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    }
    status = ts_validate_options(options, NULL);
    if (status != QW_STATUS_OK) return status;
    if (!out_rgba) return QW_STATUS_ERR_INVALID_ARGUMENT;
    ts_ctx_init(&ctx, options->read_at, options->user, options->total_size,
                options->cancel, options->cancel_user);
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) goto done;
    status = ts_walk_count(&ctx, &header, &page_count);
    if (status != QW_STATUS_OK) goto done;
    if (page_index >= page_count) {
        status = QW_STATUS_ERR_INVALID_ARGUMENT;
        goto done;
    }
    status = ts_scan_page(&ctx, &header, page_index, &dir);
    if (status != QW_STATUS_OK) goto done;
    status = ts_page_build(&ctx, &header, &dir, options->max_working_bytes,
                           &page);
    if (status != QW_STATUS_OK) goto done;
    ts_run_from_page(&run, &page);
    if (page.info.orientation != 1u &&
        (options->flags & QW_TIFF_STREAM_FLAG_STORED_ORIENTATION) == 0u) {
        orientation_bad = 1;
        status = QW_STATUS_ERR_UNSUPPORTED;
        goto done;
    }
    if (ts_is_cmyk_jpeg(&page.info)) {
        status = QW_STATUS_ERR_UNSUPPORTED;
        goto done;
    }
    if (page.tables_invalid) {
        status = QW_STATUS_ERR_DECODE;
        goto done;
    }
    status = ts_decode_core(&ctx, options, &page, NULL, out_rgba, out_size,
                            &run, page.meta_bytes, 0u, NULL);
done:
    run.bytes_requested = ctx.bytes_requested;
    run.bytes_read = ctx.bytes_read;
    if (run.page) {
        if (status == QW_STATUS_OK) {
            run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
            run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
        } else if (run.fallback == QW_TIFF_STREAM_FALLBACK_NONE ||
                   run.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING) {
            run.fallback = ts_fallback_for_status(status, orientation_bad, 1, 0);
        }
    } else {
        run.fallback = ts_fallback_for_status(status, 0, 1, 0);
        if (status == QW_STATUS_ERR_UNSUPPORTED) {
            run.fallback = orientation_bad
                               ? QW_TIFF_STREAM_FALLBACK_ORIENTATION
                               : QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        }
    }
    if (status == QW_STATUS_OK) {
        run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
        run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
    }
    if (run.page) {
        run.flags = (uint32_t)(run.flags | QW_TIFF_STREAM_STATS_INPUT_EXACT);
    }
    ts_stats_fill(out_stats, &run);
    if (out_stats) {
        out_stats->page_index = page_index;
        out_stats->sampling = options ? options->sampling : 0u;
        out_stats->flags = (uint32_t)(run.flags |
                                      QW_TIFF_STREAM_STATS_INPUT_EXACT);
        if (run.fallback) out_stats->path = 0u;
    }
    ts_page_release(&page);
    return status;
}

/* ------------------------------------------------------------ sessions --- */

typedef struct TsCachedPage {
    int used;
    uint32_t page_index;
    uint64_t last_used;
    TsPage page;
    TsBlockDesc *desc;
    uint8_t *valid;
    uint64_t index_bytes; /* heap bytes charged to the session index */
} TsCachedPage;

struct QwTiffStreamSession {
    QwTiffStreamReadAt read_at;
    void *user;
    uint64_t total_size;
    TsCachedPage pages[QW_TIFF_STREAM_SESSION_PAGES];
    uint64_t clock;
    uint64_t index_bytes;
};

uint64_t qwtiff_stream_session_fixed_bytes(void)
{
    return (uint64_t)sizeof(struct QwTiffStreamSession);
}

uint64_t qwtiff_stream_index_limit_bytes(void)
{
    return QW_TIFF_STREAM_INDEX_LIMIT_BYTES;
}

static void ts_cached_page_release(TsCachedPage *cached)
{
    if (!cached) return;
    ts_page_release(&cached->page);
    free(cached->desc);
    free(cached->valid);
    memset(cached, 0, sizeof(*cached));
}

QwStatus qwtiff_stream_session_create(const QwTiffStreamOptions *options,
                                      QwTiffStreamSession **out_session)
{
    QwTiffStreamSession *session;
    if (!out_session) return QW_STATUS_ERR_INVALID_ARGUMENT;
    *out_session = NULL;
    if (!options || !options->read_at || !options->total_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    session = (QwTiffStreamSession *)calloc(1u, sizeof(*session));
    if (!session) return QW_STATUS_ERR_OUT_OF_MEMORY;
    session->read_at = options->read_at;
    session->user = options->user;
    session->total_size = options->total_size;
    *out_session = session;
    return QW_STATUS_OK;
}

void qwtiff_stream_session_close(QwTiffStreamSession *session)
{
    unsigned i;
    if (!session) return;
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        ts_cached_page_release(&session->pages[i]);
    }
    free(session);
}

uint64_t qwtiff_stream_session_index_bytes(const QwTiffStreamSession *session)
{
    return session ? session->index_bytes : 0u;
}

static QwStatus ts_session_get_page(QwTiffStreamSession *session,
                                    uint32_t page_index,
                                    TsCachedPage **out_cached,
                                    TsPage *temp_page, int *temp_used,
                                    TsCtx *ctx)
{
    unsigned i;
    TsCachedPage *target = NULL;
    TsHeader header;
    TsDir dir;
    uint32_t page_count = 0u;
    QwStatus status;

    *out_cached = NULL;
    *temp_used = 0;
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        if (session->pages[i].used &&
            session->pages[i].page_index == page_index) {
            session->clock++;
            session->pages[i].last_used = session->clock;
            *out_cached = &session->pages[i];
            return QW_STATUS_OK;
        }
    }
    status = ts_parse_header(ctx, &header);
    if (status != QW_STATUS_OK) return status;
    status = ts_walk_count(ctx, &header, &page_count);
    if (status != QW_STATUS_OK) return status;
    if (page_index >= page_count) return QW_STATUS_ERR_INVALID_ARGUMENT;
    status = ts_scan_page(ctx, &header, page_index, &dir);
    if (status != QW_STATUS_OK) return status;

    /* Choose an LRU slot; prefer a free slot. */
    for (i = 0u; i < QW_TIFF_STREAM_SESSION_PAGES; ++i) {
        if (!session->pages[i].used) {
            target = &session->pages[i];
            break;
        }
        if (!target || session->pages[i].last_used < target->last_used) {
            target = &session->pages[i];
        }
    }
    {
        TsPage built;
        uint64_t reserved_after;
        uint64_t index_with;
        status = ts_page_build(ctx, &header, &dir, 0u, &built);
        if (status != QW_STATUS_OK) return status;
        reserved_after = session->index_bytes;
        if (target->used) {
            reserved_after -= target->index_bytes;
        }
        if (built.geom.blocks_total >
            SIZE_MAX / (uint64_t)(sizeof(TsBlockDesc) + 1u)) {
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        index_with = built.geom.blocks_total *
                     (uint64_t)(sizeof(TsBlockDesc) + 1u);
        if (built.meta_bytes > QW_TIFF_STREAM_INDEX_LIMIT_BYTES ||
            index_with > QW_TIFF_STREAM_INDEX_LIMIT_BYTES - built.meta_bytes) {
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        index_with += built.meta_bytes;
        if (reserved_after > QW_TIFF_STREAM_INDEX_LIMIT_BYTES ||
            index_with > QW_TIFF_STREAM_INDEX_LIMIT_BYTES - reserved_after) {
            /* Index budget exhausted for this page: use it per call. */
            *temp_page = built;
            *temp_used = 1;
            return QW_STATUS_OK;
        }
        ts_cached_page_release(target);
        target->used = 1;
        target->page_index = page_index;
        session->clock++;
        target->last_used = session->clock;
        target->page = built;
        target->desc = (TsBlockDesc *)calloc(
            built.geom.blocks_total ? (size_t)built.geom.blocks_total : 1u,
            sizeof(TsBlockDesc));
        target->valid = (uint8_t *)calloc(
            built.geom.blocks_total ? (size_t)built.geom.blocks_total : 1u,
            1u);
        if (!target->desc || !target->valid) {
            ts_cached_page_release(target);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        target->index_bytes = index_with;
        session->index_bytes = reserved_after + target->index_bytes;
        *out_cached = target;
        return QW_STATUS_OK;
    }
}

QwStatus qwtiff_stream_session_decode(QwTiffStreamSession *session,
                                      const QwTiffStreamOptions *options,
                                      uint8_t *out_rgba, size_t out_size,
                                      QwTiffStreamStats *out_stats)
{
    TsCtx ctx;
    TsRun run;
    TsCachedPage *cached = NULL;
    TsPage temp_page;
    int temp_used = 0;
    QwStatus status;
    int orientation_bad = 0;
    int cache_used = 0;
    uint64_t meta_index;
    uint64_t meta_working;
    TsBlockCache cache;
    TsBlockCache *cache_ptr = NULL;

    memset(&temp_page, 0, sizeof(temp_page));
    memset(&run, 0, sizeof(run));
    if (out_stats) {
        memset(out_stats, 0, sizeof(*out_stats));
        out_stats->struct_size = sizeof(*out_stats);
        out_stats->flags = QW_TIFF_STREAM_STATS_INPUT_EXACT;
    }
    if (!session) return QW_STATUS_ERR_INVALID_ARGUMENT;
    status = ts_validate_options(options, NULL);
    if (status != QW_STATUS_OK) return status;
    if (!out_rgba || options->read_at != session->read_at ||
        options->user != session->user ||
        options->total_size != session->total_size) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_init(&ctx, session->read_at, session->user, session->total_size,
                options->cancel, options->cancel_user);
    status = ts_session_get_page(session, options->page_index, &cached,
                                 &temp_page, &temp_used, &ctx);
    if (status != QW_STATUS_OK) goto done;
    {
        TsPage *page = cached ? &cached->page : &temp_page;
        ts_run_from_page(&run, page);
        if (page->info.orientation != 1u &&
            (options->flags & QW_TIFF_STREAM_FLAG_STORED_ORIENTATION) == 0u) {
            orientation_bad = 1;
            status = QW_STATUS_ERR_UNSUPPORTED;
            goto done;
        }
        if (ts_is_cmyk_jpeg(&page->info)) {
            status = QW_STATUS_ERR_UNSUPPORTED;
            goto done;
        }
        if (page->tables_invalid) {
            status = QW_STATUS_ERR_DECODE;
            goto done;
        }
        if (cached) {
            meta_index = cached->index_bytes;
            meta_working = 0u;
            cache.blocks_total = cached->page.geom.blocks_total;
            cache.desc = cached->desc;
            cache.valid = cached->valid;
            cache_ptr = &cache;
            cache_used = 1;
        } else {
            meta_index = 0u;
            meta_working = page->meta_bytes;
        }
        run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
        status = ts_decode_core(&ctx, options, page, cache_ptr, out_rgba,
                                out_size, &run, meta_working, meta_index,
                                &cache_used);
        if (status == QW_STATUS_OK) {
            run.flags |= QW_TIFF_STREAM_STATS_INPUT_EXACT;
            if (cache_used) run.flags |= QW_TIFF_STREAM_STATS_SESSION_INDEX;
            run.index_bytes = session->index_bytes;
            run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
        }
    }
done:
    run.bytes_requested = ctx.bytes_requested;
    run.bytes_read = ctx.bytes_read;
    if (run.page) {
        if (status == QW_STATUS_OK) {
            run.path = QW_TIFF_STREAM_PATH_NATIVE_REGION;
            run.fallback = QW_TIFF_STREAM_FALLBACK_NONE;
        } else if (run.fallback == QW_TIFF_STREAM_FALLBACK_NONE ||
                   run.fallback == QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING) {
            run.fallback = ts_fallback_for_status(status, orientation_bad, 1, 0);
        }
    } else {
        run.fallback = ts_fallback_for_status(status, 0, 1, 0);
        if (status == QW_STATUS_ERR_UNSUPPORTED) {
            run.fallback = QW_TIFF_STREAM_FALLBACK_UNSUPPORTED_LAYOUT;
        }
    }
    if (run.page) {
        run.flags = (uint32_t)(run.flags | QW_TIFF_STREAM_STATS_INPUT_EXACT);
    }
    if (temp_used) {
        run.index_bytes = session->index_bytes;
        run.session_fixed_bytes = qwtiff_stream_session_fixed_bytes();
    }
    ts_stats_fill(out_stats, &run);
    if (out_stats) {
        out_stats->page_index = options ? options->page_index : 0u;
        out_stats->sampling = options ? options->sampling : 0u;
        out_stats->flags = (uint32_t)(run.flags |
                                      QW_TIFF_STREAM_STATS_INPUT_EXACT);
        if (run.fallback) out_stats->path = 0u;
    }
    if (temp_used) ts_page_release(&temp_page);
    return status;
}

/* ------------------------------------------ positional page access -------- */

static void ts_ctx_from_reader(TsCtx *ctx, QwTiffReader *reader)
{
    ts_ctx_init(ctx, reader->read_at, reader->context, reader->size, NULL,
                NULL);
}

static int ts_reader_valid(QwTiffReader *reader)
{
    return reader && reader->read_at &&
           (reader->struct_size == 0u ||
            reader->struct_size == sizeof(QwTiffReader));
}

QwStatus qwtiff_page_count_from(QwTiffReader *reader, size_t *out_count)
{
    TsCtx ctx;
    TsHeader header;
    uint32_t count = 0u;
    QwStatus status;
    if (out_count) *out_count = 0u;
    if (!out_count || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_from_reader(&ctx, reader);
    status = ts_parse_header(&ctx, &header);
    if (status == QW_STATUS_OK) {
        status = ts_walk_count(&ctx, &header, &count);
    }
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    if (status == QW_STATUS_OK) *out_count = (size_t)count;
    return status;
}

QwStatus qwtiff_page_info_from(QwTiffReader *reader, size_t page_index,
                               QwTiffPageInfo *out_info)
{
    TsCtx ctx;
    TsHeader header;
    TsDir dir;
    TsTagCtx tag_ctx;
    QwTiffTagSource source;
    QwTiffDirectoryMeta meta;
    uint32_t count = 0u;
    QwStatus status;
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!out_info || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    ts_ctx_from_reader(&ctx, reader);
    status = ts_parse_header(&ctx, &header);
    if (status != QW_STATUS_OK) goto done;
    status = ts_walk_count(&ctx, &header, &count);
    if (status != QW_STATUS_OK) goto done;
    if (page_index >= (size_t)count) {
        status = QW_STATUS_ERR_INVALID_ARGUMENT;
        goto done;
    }
    status = ts_scan_page(&ctx, &header, (uint32_t)page_index, &dir);
    if (status != QW_STATUS_OK) goto done;
    tag_ctx.ctx = &ctx;
    tag_ctx.dir = &dir;
    tag_ctx.big_endian = header.big_endian;
    source.context = &tag_ctx;
    source.find = ts_source_find;
    source.item = ts_source_item;
    meta.ifd_offset = dir.offset;
    meta.entry_count = dir.entry_count;
    meta.next_ifd = dir.next_ifd;
    meta.big_tiff = header.big_tiff;
    meta.big_endian = header.big_endian;
    if (!tiff_read_raw_page_info_from(&source, &meta, out_info)) {
        status = QW_STATUS_ERR_FORMAT;
    }
done:
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    return status;
}

QwStatus qwtiff_decode_page_from(QwTiffReader *reader, size_t page_index,
                                 QwTiffImage *out_image)
{
    TsCtx ctx;
    uint8_t *buffer;
    uint64_t total;
    QwStatus status;
    if (out_image) memset(out_image, 0, sizeof(*out_image));
    if (!out_image || !ts_reader_valid(reader)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (!reader->size || reader->size > SIZE_MAX) {
        return QW_STATUS_ERR_FORMAT;
    }
    total = reader->size;
    buffer = (uint8_t *)malloc((size_t)total);
    if (!buffer) return QW_STATUS_ERR_OUT_OF_MEMORY;
    ts_ctx_from_reader(&ctx, reader);
    status = ts_read(&ctx, 0u, buffer, (size_t)total);
    reader->bytes_requested = ctx.bytes_requested;
    reader->bytes_read = ctx.bytes_read;
    if (status != QW_STATUS_OK) {
        free(buffer);
        return status;
    }
    status = qwtiff_decode_page(buffer, (size_t)total, page_index, out_image);
    free(buffer);
    return status;
}
