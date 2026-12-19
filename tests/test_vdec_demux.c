#include <assert.h>
#include <stdio.h>
#include <string.h>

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

    for (unsigned int i = 0; i < m.samples_count; i++) {
        const uint8_t *au = NULL;
        uint32_t au_sz = 0;
        rc = mp4_read_sample(&m, i, &au, &au_sz);
        assert(rc == MP4_OK && au != NULL);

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
    printf("test_vdec_demux OK (%s: %ux%u %u frames dur=%u us cap=%d)\n",
           mp4_path, m.width, m.height, vcl_frames, m.frame_duration_us, cap_count);
    mp4_close(&m);
    return 0;
}
