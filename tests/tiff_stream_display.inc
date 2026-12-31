/* Opt-in display-space rational ties for oriented TIFF pages.
 *
 * The small stored page is 16x12 RGB8 with scale 1/2 and a 10x8 stored tile
 * whose scaled origin is (-1,-1).  That makes every scaled coordinate an exact
 * half tie and leaves a one-pixel transparent margin on all sides.  The stored
 * tile request is the same for every orientation (as Image's AUTO mapping
 * supplies); the caller applies the orientation permutation to the returned
 * stored tile.  The independent reference below samples the display-space
 * nearest rule directly from the stored RGB pixels. */
static void display_fill_rgb(uint8_t *pixels, uint32_t width, uint32_t height)
{
    uint32_t x, y;
    for (y = 0u; y < height; ++y) {
        for (x = 0u; x < width; ++x) {
            uint8_t *p = pixels + ((size_t)y * width + x) * 3u;
            p[0] = (uint8_t)(x * 17u + y * 3u);
            p[1] = (uint8_t)(y * 29u + x * 5u);
            p[2] = (uint8_t)(x * 7u + y * 11u + 37u);
        }
    }
}

static void display_to_stored(unsigned orientation, uint32_t width,
                              uint32_t height, uint32_t x, uint32_t y,
                              uint32_t *sx, uint32_t *sy)
{
    switch (orientation) {
    case 1u: *sx = x; *sy = y; break;
    case 2u: *sx = width - 1u - x; *sy = y; break;
    case 3u: *sx = width - 1u - x; *sy = height - 1u - y; break;
    case 4u: *sx = x; *sy = height - 1u - y; break;
    case 5u: *sx = y; *sy = x; break;
    case 6u: *sx = y; *sy = height - 1u - x; break;
    case 7u: *sx = width - 1u - y; *sy = height - 1u - x; break;
    default: *sx = width - 1u - y; *sy = x; break;
    }
}

static void display_reference_upright(
    const uint8_t *pixels, uint32_t width, uint32_t height,
    unsigned orientation, uint32_t num, uint32_t den, uint32_t view_w,
    uint32_t view_h, int64_t display_origin_x, int64_t display_origin_y,
    uint8_t *out)
{
    uint32_t display_w = orientation >= 5u ? height : width;
    uint32_t display_h = orientation >= 5u ? width : height;
    uint64_t scaled_w = ((uint64_t)display_w * num + den / 2u) / den;
    uint64_t scaled_h = ((uint64_t)display_h * num + den / 2u) / den;
    uint32_t ox, oy;
    if (!scaled_w) scaled_w = 1u;
    if (!scaled_h) scaled_h = 1u;
    memset(out, 0, (size_t)view_w * view_h * 4u);
    for (oy = 0u; oy < view_h; ++oy) {
        int64_t scaled_y = display_origin_y + (int64_t)oy;
        uint64_t dy;
        if (scaled_y < 0 || (uint64_t)scaled_y >= scaled_h) continue;
        dy = ((uint64_t)2u * (uint64_t)scaled_y + 1u) *
             (uint64_t)display_h / ((uint64_t)2u * scaled_h);
        if (dy >= display_h) dy = (uint64_t)display_h - 1u;
        for (ox = 0u; ox < view_w; ++ox) {
            int64_t scaled_x = display_origin_x + (int64_t)ox;
            uint64_t dx;
            uint32_t sx, sy;
            const uint8_t *src;
            uint8_t *dst;
            if (scaled_x < 0 || (uint64_t)scaled_x >= scaled_w) continue;
            dx = ((uint64_t)2u * (uint64_t)scaled_x + 1u) *
                 (uint64_t)display_w / ((uint64_t)2u * scaled_w);
            if (dx >= display_w) dx = (uint64_t)display_w - 1u;
            display_to_stored(orientation, width, height, (uint32_t)dx,
                              (uint32_t)dy, &sx, &sy);
            src = pixels + ((size_t)sy * width + sx) * 3u;
            dst = out + ((size_t)oy * view_w + ox) * 4u;
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = 255u;
        }
    }
}

static void display_old_expected_stored(const uint8_t *pixels,
                                        uint32_t width, uint32_t height,
                                        uint32_t tile_w, uint32_t tile_h,
                                        uint32_t num, uint32_t den,
                                        int64_t origin_x, int64_t origin_y,
                                        uint8_t *out)
{
    uint64_t scaled_width = ((uint64_t)width * num + den / 2u) / den;
    uint64_t scaled_height = ((uint64_t)height * num + den / 2u) / den;
    uint32_t ox, oy;
    if (!scaled_width) scaled_width = 1u;
    if (!scaled_height) scaled_height = 1u;
    memset(out, 0, (size_t)tile_w * tile_h * 4u);
    for (oy = 0u; oy < tile_h; ++oy) {
        int64_t sy_scaled = origin_y + (int64_t)oy;
        uint64_t sy;
        if (sy_scaled < 0 || (uint64_t)sy_scaled >= scaled_height) continue;
        sy = ((uint64_t)2u * (uint64_t)sy_scaled + 1u) *
             (uint64_t)height / ((uint64_t)2u * scaled_height);
        if (sy >= height) sy = (uint64_t)height - 1u;
        for (ox = 0u; ox < tile_w; ++ox) {
            int64_t sx_scaled = origin_x + (int64_t)ox;
            uint64_t sx;
            const uint8_t *src;
            uint8_t *dst;
            if (sx_scaled < 0 || (uint64_t)sx_scaled >= scaled_width)
                continue;
            sx = ((uint64_t)2u * (uint64_t)sx_scaled + 1u) *
                 (uint64_t)width / ((uint64_t)2u * scaled_width);
            if (sx >= width) sx = (uint64_t)width - 1u;
            src = pixels + ((size_t)sy * width + sx) * 3u;
            dst = out + ((size_t)oy * tile_w + ox) * 4u;
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = 255u;
        }
    }
}

static void display_orient_tile(const uint8_t *src, uint32_t tile_w,
                                uint32_t tile_h, unsigned orientation,
                                uint8_t *dst)
{
    uint32_t out_w = orientation >= 5u ? tile_h : tile_w;
    uint32_t out_h = orientation >= 5u ? tile_w : tile_h;
    uint32_t x, y;
    for (y = 0u; y < out_h; ++y) {
        for (x = 0u; x < out_w; ++x) {
            uint32_t sx, sy;
            switch (orientation) {
            case 1u: sx = x; sy = y; break;
            case 2u: sx = tile_w - 1u - x; sy = y; break;
            case 3u: sx = tile_w - 1u - x; sy = tile_h - 1u - y; break;
            case 4u: sx = x; sy = tile_h - 1u - y; break;
            case 5u: sx = y; sy = x; break;
            case 6u: sx = y; sy = tile_h - 1u - x; break;
            case 7u: sx = tile_w - 1u - y; sy = tile_h - 1u - x; break;
            default: sx = tile_w - 1u - y; sy = x; break;
            }
            memcpy(dst + ((size_t)y * out_w + x) * 4u,
                   src + ((size_t)sy * tile_w + sx) * 4u, 4u);
        }
    }
}

static int test_display_rational_ties(void)
{
    enum { W = 16u, H = 12u, TW = 10u, TH = 8u };
    enum { TILE_BYTES = TW * TH * 4u };
    uint8_t pixels[W * H * 3u];
    uint8_t old_tile[TILE_BYTES], new_tile[TILE_BYTES];
    uint8_t old_expected_tile[TILE_BYTES];
    uint8_t oriented_old[TILE_BYTES], oriented_new[TILE_BYTES];
    uint8_t oriented_expected[TILE_BYTES], display_ref[TILE_BYTES];
    uint8_t session_tile[TILE_BYTES];
    uint8_t full_old[W * H * 4u], full_new[W * H * 4u];
    QwTiffEncodeOptions eo;
    QwTiffImage image;
    QwTiffStreamOptions base_old, base_new, probe_opts, used_new;
    QwTiffStreamProbe probe;
    QwTiffStreamStats st_old, st_new, st_session, st_only;
    ReadCtx ctx;
    uint8_t *encoded = NULL;
    size_t encoded_size = 0u;
    unsigned orientation;
    unsigned layout;
    int ok = 1;

    display_fill_rgb(pixels, W, H);
    memset(&image, 0, sizeof(image));
    image.pixels = pixels;
    image.width = W;
    image.height = H;
    image.channels = 3u;
    image.size = sizeof(pixels);
    image.format = QW_TIFF_PIXEL_RGB24;

    for (layout = 0u; layout < 4u && ok; ++layout) {
        for (orientation = 1u; orientation <= 8u && ok; ++orientation) {
            QwStatus status;
            uint32_t upright_w = orientation >= 5u ? TH : TW;
            uint32_t upright_h = orientation >= 5u ? TW : TH;
            uint32_t view_w = orientation >= 5u ? 8u : 10u;
            uint32_t view_h = orientation >= 5u ? 10u : 8u;

            qwtiff_encode_options_default(&eo);
            eo.orientation = (uint8_t)orientation;
            if (layout == 0u || layout == 1u) {
                eo.rows_per_strip = 4u;
                eo.big_tiff = (uint8_t)(layout == 1u ? 1u : 0u);
            } else {
                eo.tile_width = 8u;
                eo.tile_length = 8u;
                eo.big_tiff = (uint8_t)(layout == 3u ? 1u : 0u);
            }
            if (qwtiff_encode_image(&image, &eo, &encoded, &encoded_size) !=
                    QW_STATUS_OK || encoded == NULL) {
                fprintf(stderr, "display ties: encode layout=%u o=%u failed\n",
                        layout, orientation);
                return 0;
            }
            init_ctx(&ctx, encoded, encoded_size);
            memset(&base_old, 0, sizeof(base_old));
            base_old.struct_size = sizeof(base_old);
            base_old.flags = QW_TIFF_STREAM_FLAG_STORED_ORIENTATION;
            base_new = base_old;
            base_new.flags |= QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL;

            /* The new flag is accepted by probe, but does not itself allow
             * oriented pages. */
            probe_opts = base_new;
            probe_opts.read_at = plain_read_at;
            probe_opts.user = &ctx;
            probe_opts.total_size = (uint64_t)encoded_size;
            memset(&probe, 0, sizeof(probe));
            CHECK(qwtiff_stream_probe(&probe_opts, &probe) == QW_STATUS_OK);
            CHECK(probe.stream_supported == 1u);
            CHECK(probe.orientation == orientation);
            probe_opts.flags = QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL;
            memset(&probe, 0, sizeof(probe));
            CHECK(qwtiff_stream_probe(&probe_opts, &probe) == QW_STATUS_OK);
            if (orientation == 1u) {
                CHECK(probe.stream_supported == 1u);
                CHECK(probe.fallback == QW_TIFF_STREAM_FALLBACK_NONE);
            } else {
                CHECK(probe.stream_supported == 0u);
                CHECK(probe.fallback ==
                      QW_TIFF_STREAM_FALLBACK_ORIENTATION);
            }

            /* Stored-tile request identical to Image's AUTO mapping for this
             * geometry: 16x12 stored, 1/2 scale, 10x8 out, origin (-1,-1). */
            memset(&st_old, 0, sizeof(st_old));
            CHECK(stream_call(&ctx, &base_old, 0u, 0u, 0u, W, H, TW, TH,
                              2u, 1u, 2u, -1, -1, old_tile,
                              sizeof(old_tile), &st_old, NULL) == QW_STATUS_OK);
            memset(&st_new, 0, sizeof(st_new));
            CHECK(stream_call(&ctx, &base_new, 0u, 0u, 0u, W, H, TW, TH,
                              2u, 1u, 2u, -1, -1, new_tile,
                              sizeof(new_tile), &st_new, &used_new) ==
                  QW_STATUS_OK);
            CHECK(st_old.working_bytes == st_new.working_bytes);
            CHECK(st_old.output_bytes == st_new.output_bytes);

            display_old_expected_stored(pixels, W, H, TW, TH, 1u, 2u, -1, -1,
                                        old_expected_tile);
            CHECK(memcmp(old_tile, old_expected_tile, sizeof(old_tile)) == 0);

            display_orient_tile(old_tile, TW, TH, orientation, oriented_old);
            display_orient_tile(new_tile, TW, TH, orientation, oriented_new);
            display_orient_tile(old_expected_tile, TW, TH, orientation,
                                oriented_expected);
            CHECK(memcmp(oriented_old, oriented_expected,
                         sizeof(oriented_old)) == 0);
            CHECK(upright_w * upright_h * 4u == sizeof(oriented_new));
            CHECK(view_w == upright_w && view_h == upright_h);
            display_reference_upright(pixels, W, H, orientation, 1u, 2u,
                                      view_w, view_h, -1, -1, display_ref);
            CHECK(memcmp(oriented_new, display_ref, sizeof(display_ref)) == 0);
            if (orientation == 1u || orientation == 5u) {
                /* Identity / transpose-only: no reversed stored axis. */
                CHECK(memcmp(old_tile, new_tile, sizeof(old_tile)) == 0);
            } else {
                CHECK(memcmp(old_tile, new_tile, sizeof(old_tile)) != 0);
            }

            /* The new flag without STORED_ORIENTATION must not bypass the
             * orientation refusal. */
            {
                QwTiffStreamOptions only_display = base_old;
                only_display.flags = QW_TIFF_STREAM_FLAG_DISPLAY_RATIONAL;
                memset(&st_only, 0, sizeof(st_only));
                status = stream_call(&ctx, &only_display, 0u, 0u, 0u, W, H,
                                     TW, TH, 2u, 1u, 2u, -1, -1, new_tile,
                                     sizeof(new_tile), &st_only, NULL);
                if (orientation == 1u) {
                    CHECK(status == QW_STATUS_OK);
                } else {
                    CHECK(status == QW_STATUS_ERR_UNSUPPORTED);
                    CHECK(st_only.fallback ==
                          QW_TIFF_STREAM_FALLBACK_ORIENTATION);
                }
            }

            /* Session path uses the same core and must match stateless. */
            init_ctx(&ctx, encoded, encoded_size);
            memset(&st_session, 0, sizeof(st_session));
            {
                QwTiffStreamOptions so = used_new;
                QwTiffStreamSession *session = NULL;
                so.read_at = plain_read_at;
                so.user = &ctx;
                so.total_size = (uint64_t)encoded_size;
                CHECK(qwtiff_stream_session_create(&so, &session) ==
                      QW_STATUS_OK);
                CHECK(qwtiff_stream_session_decode(session, &so,
                                                   session_tile,
                                                   sizeof(session_tile),
                                                   &st_session) ==
                      QW_STATUS_OK);
                CHECK(memcmp(session_tile, new_tile,
                             sizeof(session_tile)) == 0);
                qwtiff_stream_session_close(session);
            }

            if (orientation == 6u && layout == 0u) {
                QwStatus budget_status;
                QwTiffStreamStats budget_stats;
                QwTiffStreamOptions budget;
                QwTiffStreamOptions bad = used_new;
                QwTiffStreamSession *session = NULL;

                /* Sampling 0/1 is a no-op under the new flag. */
                CHECK(stream_call(&ctx, &base_old, 0u, 0u, 0u, W, H, W, H,
                                  1u, 0u, 0u, 0, 0, full_old,
                                  sizeof(full_old), NULL, NULL) ==
                      QW_STATUS_OK);
                CHECK(stream_call(&ctx, &base_new, 0u, 0u, 0u, W, H, W, H,
                                  1u, 0u, 0u, 0, 0, full_new,
                                  sizeof(full_new), NULL, NULL) ==
                      QW_STATUS_OK);
                CHECK(memcmp(full_old, full_new, sizeof(full_old)) == 0);

                /* Unknown flag bits remain rejected by probe and decode. */
                bad.flags |= 0x80000000u;
                memset(&probe, 0, sizeof(probe));
                CHECK(qwtiff_stream_probe(&bad, &probe) ==
                      QW_STATUS_ERR_INVALID_ARGUMENT);
                CHECK(stream_call(&ctx, &bad, 0u, 0u, 0u, W, H, TW, TH, 2u,
                                  1u, 2u, -1, -1, new_tile, sizeof(new_tile),
                                  &budget_stats, NULL) ==
                      QW_STATUS_ERR_INVALID_ARGUMENT);

                /* Negative working/output budgets stop before allocation. */
                budget = used_new;
                budget.max_working_bytes = st_new.working_bytes - 1u;
                memset(&budget_stats, 0, sizeof(budget_stats));
                budget_status = qwtiff_decode_region_stream(
                    0u, &budget, new_tile, sizeof(new_tile), &budget_stats);
                CHECK(budget_status == QW_STATUS_ERR_RESOURCE_LIMIT);
                CHECK(budget_stats.fallback ==
                      QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING);

                budget = used_new;
                budget.max_output_bytes = (uint64_t)TW * TH * 4u - 1u;
                memset(&budget_stats, 0, sizeof(budget_stats));
                budget_status = qwtiff_decode_region_stream(
                    0u, &budget, new_tile, sizeof(new_tile), &budget_stats);
                CHECK(budget_status == QW_STATUS_ERR_RESOURCE_LIMIT);
                CHECK(budget_stats.fallback ==
                      QW_TIFF_STREAM_FALLBACK_BUDGET_OUTPUT);

                /* Session budget refusal too. */
                budget = used_new;
                CHECK(qwtiff_stream_session_create(&budget, &session) ==
                      QW_STATUS_OK);
                budget.max_working_bytes = st_new.working_bytes - 1u;
                memset(&budget_stats, 0, sizeof(budget_stats));
                budget_status = qwtiff_stream_session_decode(
                    session, &budget, new_tile, sizeof(new_tile),
                    &budget_stats);
                CHECK(budget_status == QW_STATUS_ERR_RESOURCE_LIMIT);
                CHECK(budget_stats.fallback ==
                      QW_TIFF_STREAM_FALLBACK_BUDGET_WORKING);
                qwtiff_stream_session_close(session);
            }
            qwtiff_buffer_free(encoded);
            encoded = NULL;
        }
    }
    return ok ? 0 : 1;
}
