#include <stddef.h>
#include "common.h"
typedef struct { unsigned long long offset; unsigned size; long long pts; } SAMPLE;
typedef struct {
    const unsigned char *data; unsigned long long size;
    SAMPLE *s; unsigned n, nal_len, timescale;
    const unsigned char *sps[32], *pps[64]; unsigned sps_n, pps_n;        /* from avcC */
    unsigned sps_len[32], pps_len[64];
} MP4;
const char *mp4_open(MP4 *m, const unsigned char *data, unsigned long long size);   /* 0 = fine */
void mp4_close(MP4 *m);

typedef struct {
    int valid, profile, lfn, poct, lpoc, maxref, mbw, mbh, d8, crop[4], matrix, full, matrixco, gaps, mbs_only, cf, bitdepth;
} SPS;
typedef struct { int valid, sps, cabac, popp, d0, d1, wp, wb, iqp, cqo, cqo2, dbc, cip, redundant, t8, groups, matrix; } PPS;
typedef struct { int fn, pn, poc, slot; } DPBE;
typedef struct {
    SPS sps[32]; PPS pps[256];
    DPBE dpb[17]; int ndpb;
    int prevmsb, prevlsb, prevfn, fnoffset;
    SPS cur; int have;                                   /* the sequence in force */
    /* external mode (DXVA): the caller keeps dpb[] and names the current picture */
    int external, ext_poc, ext_slot, ext_dpzero;
} H264;
void h264_init(H264 *h);
const char *h264_nal(H264 *h, const unsigned char *nal, unsigned len);     /* parameter sets */
/* one slice NAL (without start code): fills the job; job->len bytes (start code + NAL) go to out */
const char *h264_slice(H264 *h, const unsigned char *nal, unsigned len, VJOB *job, unsigned char *out);
const char *h264_check(const SPS *s);                    /* 0 = the decoder can do this sequence */
void picture_to_nv12(const unsigned char *mm21, unsigned w, unsigned h, unsigned vw, unsigned vh, unsigned cx, unsigned cy, unsigned char *y, unsigned char *uv);
