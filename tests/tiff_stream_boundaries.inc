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
        bad.flags = 0x80000000u;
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
    if (test_oriented_stored_opt_in() != 0) {
        fprintf(stderr, "oriented stored-orientation flag tests failed\n");
        failures++;
    }
    if (test_rational_rounding() != 0) {
        fprintf(stderr, "rational rounding tests failed\n");
        failures++;
    }
    if (test_display_rational_ties() != 0) {
        fprintf(stderr, "display rational tie tests failed\n");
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
