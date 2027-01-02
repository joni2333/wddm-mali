/* DXVA H.264 picture (short slice format) into a job for t20video.sys. No Windows headers: host testable. */
#include <stdint.h>
#include <string.h>
#include "vdec_t20.h"

void t20_dxva_init(T20DXVA *t)
{
    int i;
    h264_init(&t->h);
    for (i = 0; i < (int)VMAXSLOTS; i++) t->surface[i] = -1;
}
static unsigned ue_at(const uint8_t *p, unsigned n, unsigned *bit)
{
    unsigned z = 0, v = 1;
    while (z < 31 && *bit < n * 8 && !((p[*bit >> 3] >> (7 - (*bit & 7))) & 1)) z++, (*bit)++;
    (*bit)++;
    for (unsigned k = 0; k < z; k++, (*bit)++) v = v << 1 | (*bit < n * 8 ? (p[*bit >> 3] >> (7 - (*bit & 7))) & 1 : 0);
    return v - 1;
}
static unsigned next_start(const uint8_t *p, unsigned at, unsigned len)
{
    for (; at + 3 <= len; at++) if (!p[at] && !p[at + 1] && p[at + 2] == 1) return at;
    return len;
}
const char *t20_dxva_job(T20DXVA *t, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                         const uint8_t *bits, unsigned len, VJOB *job, unsigned char *out)
{
    H264 *h = &t->h;
    SPS *s = &h->sps[0];
    const uint8_t *nal = 0;
    unsigned nal_len = 0, at, i, k, slices = 0, ppsid, bit;
    int cur = V383_PIC_INDEX(pp->CurrPic), slot, used[VMAXSLOTS];
    uint8_t head[24];

    if (V383_PP_GET(pp, V383_PP_FIELD_PIC_FLAG, 1) || V383_PP_GET(pp, V383_PP_MBAFF_FRAME_FLAG, 1))
        return "Zeilensprung (interlaced) wird noch nicht unterstuetzt";
    if (pp->num_slice_groups_minus1 || pp->redundant_pic_cnt_present_flag) return "Slice-Gruppen/redundante Bilder werden nicht unterstuetzt";
    if (qm) {                                          /* only the flat matrices */
        const unsigned char *m = &qm->bScalingLists4x4[0][0];
        for (i = 0; i < 96; i++) if (m[i] != 16) return "Eigene Quantisierungsmatrizen werden noch nicht unterstuetzt";
        if (V383_PP_GET(pp, V383_PP_TRANSFORM_8X8, 1))
            for (m = &qm->bScalingLists8x8[0][0], i = 0; i < 128; i++) if (m[i] != 16) return "Eigene Quantisierungsmatrizen werden noch nicht unterstuetzt";
    }

    for (at = next_start(bits, 0, len); at < len; at = next_start(bits, at + 3, len)) {
        unsigned begin = at + 3, end = next_start(bits, begin, len), type;
        while (end > begin && !bits[end - 1]) end--;   /* zero padding */
        if (end <= begin) continue;
        type = bits[begin] & 31;
        if (type == 1 || type == 5) { if (!slices++) { nal = bits + begin; nal_len = end - begin; } }
    }
    if (!slices) return "Keine Bilddaten";
    if (slices > 1) return "Bilder aus mehreren Teilen (Slices) werden noch nicht unterstuetzt";

    /* pic_parameter_set_id: the third value of the slice header */
    for (i = 1, k = 0, at = 0; i < nal_len && k < sizeof head; i++) {
        if (at >= 2 && nal[i] == 3) { at = 0; continue; }
        head[k++] = nal[i]; at = nal[i] ? 0 : at + 1;
    }
    bit = 0;
    (void)ue_at(head, k, &bit); (void)ue_at(head, k, &bit); ppsid = ue_at(head, k, &bit);
    if (ppsid > 255) return "Slice-Kopf beschaedigt";

    memset(s, 0, sizeof *s);
    s->valid = 1; s->cf = V383_PP_GET(pp, V383_PP_CHROMA_FORMAT_IDC, 2);
    s->bitdepth = pp->bit_depth_luma_minus8 | pp->bit_depth_chroma_minus8;
    s->lfn = pp->log2_max_frame_num_minus4; s->poct = pp->pic_order_cnt_type; s->lpoc = pp->log2_max_pic_order_cnt_lsb_minus4;
    s->maxref = pp->num_ref_frames; s->mbw = pp->wFrameWidthInMbsMinus1 + 1; s->mbh = pp->wFrameHeightInMbsMinus1 + 1;
    s->mbs_only = V383_PP_GET(pp, V383_PP_FRAME_MBS_ONLY, 1); s->d8 = pp->direct_8x8_inference_flag;
    s->gaps = -1;                                       /* gaps and POC type 1 are the application's business here */
    {
        PPS *p = &h->pps[ppsid];
        memset(p, 0, sizeof *p);
        p->valid = 1; p->sps = 0;
        p->cabac = pp->entropy_coding_mode_flag; p->popp = pp->pic_order_present_flag;
        p->d0 = pp->num_ref_idx_l0_active_minus1; p->d1 = pp->num_ref_idx_l1_active_minus1;
        p->wp = V383_PP_GET(pp, V383_PP_WEIGHTED_PRED, 1); p->wb = V383_PP_GET(pp, V383_PP_WEIGHTED_BIPRED_IDC, 2);
        p->iqp = pp->pic_init_qp_minus26; p->cqo = pp->chroma_qp_index_offset; p->cqo2 = pp->second_chroma_qp_index_offset;
        p->dbc = pp->deblocking_filter_control_present_flag;
        p->cip = V383_PP_GET(pp, V383_PP_CONSTRAINED_INTRA_PRED, 1); p->t8 = V383_PP_GET(pp, V383_PP_TRANSFORM_8X8, 1);
        if (p->d0 > 31 || p->d1 > 31) return "Bildangaben beschaedigt";
    }

    /* surfaces that are still referenced keep their slot, all others become free */
    for (k = 0; k < VMAXSLOTS; k++) used[k] = 0;
    h->ndpb = 0;
    for (i = 0; i < 16; i++) {
        int surf, poc;
        if (V383_PIC_UNUSED(pp->RefFrameList[i])) continue;
        if (!((pp->UsedForReferenceFlags >> (2 * i)) & 3)) continue;
        if (V383_PIC_FLAG(pp->RefFrameList[i])) return "Langzeit-Referenzen werden noch nicht unterstuetzt";
        if ((pp->NonExistingFrameFlags >> i) & 1) continue;
        surf = V383_PIC_INDEX(pp->RefFrameList[i]);
        for (k = 0; k < VMAXSLOTS && t->surface[k] != surf; k++) {}
        if (k == VMAXSLOTS) return "Referenzbild fehlt (Video beginnt nicht mit einem Schluesselbild?)";
        used[k] = 1;
        poc = pp->FieldOrderCntList[i][0] < pp->FieldOrderCntList[i][1] ? pp->FieldOrderCntList[i][0] : pp->FieldOrderCntList[i][1];
        h->dpb[h->ndpb].fn = h->dpb[h->ndpb].pn = pp->FrameNumList[i];
        h->dpb[h->ndpb].poc = poc; h->dpb[h->ndpb].slot = k;
        h->ndpb++;
    }
    for (k = 0; k < VMAXSLOTS; k++) if (!used[k]) t->surface[k] = -1;
    for (slot = 0; slot < (int)VMAXSLOTS && used[slot]; slot++) {}
    if (slot == (int)VMAXSLOTS) return "Bildspeicher voll";

    h->external = 1; h->ext_slot = slot; h->ext_dpzero = pp->delta_pic_order_always_zero_flag;
    h->ext_poc = pp->CurrFieldOrderCnt[0] < pp->CurrFieldOrderCnt[1] ? pp->CurrFieldOrderCnt[0] : pp->CurrFieldOrderCnt[1];
    {
        const char *e = h264_slice(h, nal, nal_len, job, out);
        if (e) return e;
    }
    t->surface[slot] = cur;
    return 0;
}
