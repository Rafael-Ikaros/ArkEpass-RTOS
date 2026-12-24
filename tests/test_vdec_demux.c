#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "vdec/bitreader.h"
#include "vdec/f1base.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/mp4_demux.h"
#include "vdec/nalu.h"

int main(int argc, char **argv)
{
    const char *mp4_path = (argc >= 2) ? argv[1]
        : "third_party/drm_app_neo/assets/fallback/loop_1.mp4";

    struct mp4_demux m;
    int rc = mp4_open(&m, mp4_path);
    assert(rc == 0);
    assert(m.codec == MP4_CODEC_H264);
    printf("demux opened: %ux%u samples=%u dur=%u us nal_len=%u\n",
           m.width, m.height, m.samples_count, m.frame_duration_us, m.nal_length_size);
    assert(m.width > 0 && m.height > 0);
    assert(m.samples_count > 0);
    assert(m.nal_length_size >= 1 && m.nal_length_size <= 4);

    struct h264_parser parser;
    h264_parser_init(&parser);
    rc = h264_parser_parse_avcc(&parser, m.extradata, m.extradata_size);
    assert(rc == 0);

    const struct h264_sps *sps = h264_parser_get_sps(&parser, 0);
    assert(sps != NULL);

    int max_ref = sps->max_num_ref_frames ? sps->max_num_ref_frames : 1;
    int reorder = sps->vui_reorder_valid ? sps->vui_max_num_reorder_frames : max_ref;
    int cap_count = max_ref + reorder + 3;
    if (cap_count < 6) cap_count = 6;
    if (cap_count > 16) cap_count = 16;

    struct h264_dpb dpb;
    h264_dpb_init(&dpb, cap_count, max_ref,
                  1 << (sps->log2_max_frame_num_minus4 + 4), reorder);

    unsigned int vcl_frames = 0;
    unsigned int out_frames = 0;
    unsigned int window_hits = 0;

    for (unsigned int i = 0; i < m.samples_count; i++) {
        const uint8_t *au = NULL;
        uint32_t au_sz = 0;
        bool was_in_win = (f1_window_hit(&m.window, m.samples[i].offset, m.samples[i].size) != UINT32_MAX);
        rc = mp4_read_sample(&m, i, &au, &au_sz);
        assert(rc == MP4_OK && au != NULL);
        if (was_in_win) {
            window_hits++;
        }

        unsigned int cursor = 0;
        struct nalu n, vcl = {0};
        struct h264_slice_hdr hdr;
        struct h264_poc poc;
        bool have_hdr = false;

        while (nalu_next_length_prefixed(au, au_sz, m.nal_length_size, &cursor, &n)) {
            unsigned int t = nalu_h264_type(&n);
            if (t == H264_NAL_SPS || t == H264_NAL_PPS) {
                h264_parser_parse_param_nal(&parser, &n);
            } else if (t == H264_NAL_SLICE || t == H264_NAL_IDR) {
                if (!have_hdr) {
                    assert(h264_parser_parse_slice(&parser, &n, &hdr) == 0);
                    h264_parser_compute_poc(&parser, &hdr, &poc);
                    vcl = n;
                    have_hdr = true;
                }
            }
        }

        if (have_hdr) {
            struct vdec_h264_ctrls ctrls;
            uint64_t ts = 0;
            assert(h264_parser_fill_controls(&parser, &hdr, &poc, &ctrls) == 0);
            int slot = h264_dpb_begin_frame(&dpb, &hdr, &poc, &ts, &ctrls);
            assert(slot >= 0 && slot < cap_count);
            assert(vcl.size > 0);
            h264_dpb_end_frame(&dpb, &hdr);
            vcl_frames++;

            int out;
            while ((out = h264_dpb_next_output(&dpb, false)) >= 0) {
                h264_dpb_mark_displayed(&dpb, out);
                h264_dpb_set_on_screen(&dpb, out, false);
                out_frames++;
            }
        }
    }

    int out;
    while ((out = h264_dpb_next_output(&dpb, true)) >= 0) {
        h264_dpb_mark_displayed(&dpb, out);
        h264_dpb_set_on_screen(&dpb, out, false);
        out_frames++;
    }

    assert(vcl_frames == m.samples_count);
    assert(out_frames == vcl_frames);
    if (m.samples_count >= 8U) {
        assert(window_hits > 0U);
    }

    /* F1Base pacer exact fractional cadence & stall rebase test (29.97fps = 1001/30000) */
    {
        f1_pacer p;
        f1_init(&p, 33366U, 20000U, 30000U); /* 33366 + 2/3 us */
        uint64_t t = 1000000ULL;
        uint32_t w0 = f1_wait(&p, t);
        assert(w0 == 0U);
        assert(p.next == t + 33366ULL);
        uint32_t w1 = f1_wait(&p, t + 33366ULL);
        assert(w1 == 0U);
        assert(p.next == t + 66733ULL); /* carry triggered +1us */
        uint32_t w2 = f1_wait(&p, t + 66733ULL);
        assert(w2 == 0U);
        assert(p.next == t + 100100ULL); /* exact 100100us for 3 frames */
        /* Stall >= 1 period must rebase to now instead of bursting */
        uint32_t w3 = f1_wait(&p, p.next + 50000ULL);
        assert(w3 == 0U);
        assert(f1_slot_delay(0) == 1000U && f1_slot_delay(1) == 2000U &&
               f1_slot_delay(2) == 4000U && f1_slot_delay(3) == 5000U);
    }

    /* Bitreader 32-bit CLZ & tail-EPB br_more_rbsp_data regression */
    {
        static const uint8_t rbsp_epb_tail[] = { 0x00, 0x00, 0x03 };
        struct bitreader br;
        br_init(&br, rbsp_epb_tail, sizeof(rbsp_epb_tail));
        assert(br_u(&br, 16) == 0U);
        /* Only remaining raw byte is EPB 0x03 after 00 00 -> must NOT report more RBSP data */
        assert(!br_more_rbsp_data(&br));

        static const uint8_t ue_buf[] = { 0x9A, 0x24 }; /* 1|00110|10 00100100 -> ue: 0, 5, 0, ... */
        br_init(&br, ue_buf, sizeof(ue_buf));
        uint32_t v = 99U;
        assert(br_ue(&br, &v) && v == 0U);
        assert(br_ue(&br, &v) && v == 5U);
        assert(br_ue(&br, &v) && v == 0U);
    }

    /* Regression test: Annex-B 4-byte & 3-byte start codes must preserve NAL header byte */
    {
        static const uint8_t annexb[] = {
            0x00, 0x00, 0x00, 0x01, 0x09, 0x10,             /* AUD (type 9) */
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F, /* SPS (type 7) */
            0x00, 0x00, 0x01,       0x68, 0xCE, 0x38, 0x80, /* PPS (type 8, 3-byte sc) */
            0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21  /* IDR (type 5) */
        };
        unsigned int cur = 0;
        struct nalu nn;
        assert(nalu_next_annexb(annexb, sizeof(annexb), &cur, &nn));
        assert(nalu_h264_type(&nn) == 9 && nn.size == 2 && nn.data[0] == 0x09);
        assert(nalu_next_annexb(annexb, sizeof(annexb), &cur, &nn));
        assert(nalu_h264_type(&nn) == 7 && nn.size == 4 && nn.data[0] == 0x67);
        assert(nalu_next_annexb(annexb, sizeof(annexb), &cur, &nn));
        assert(nalu_h264_type(&nn) == 8 && nn.size == 4 && nn.data[0] == 0x68);
        assert(nalu_next_annexb(annexb, sizeof(annexb), &cur, &nn));
        assert(nalu_h264_type(&nn) == 5 && nn.size == 4 && nn.data[0] == 0x65);
        assert(!nalu_next_annexb(annexb, sizeof(annexb), &cur, &nn));
    }

    printf("test_vdec_demux OK (%s: %ux%u %u frames dur=%u us cap=%d)\n",
           mp4_path, m.width, m.height, vcl_frames, m.frame_duration_us, cap_count);
    mp4_close(&m);
    return 0;
}
