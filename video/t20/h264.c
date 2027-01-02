/* MP4 reading and the host side of H.264 decoding: parameter sets, slice header, reference lists. */
#include <stdlib.h>
#include <string.h>
#include "h264.h"

/* ---- MP4 ------------------------------------------------------------------------------- */
static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static unsigned long long be64(const unsigned char *p) { return (unsigned long long)be32(p) << 32 | be32(p + 4); }
typedef struct { const unsigned char *p; unsigned long long n; } BOX;
static int child(BOX in, const char *type, int nth, BOX *out)
{
    unsigned long long at = 0;
    while (at + 8 <= in.n) {
        unsigned long long len = be32(in.p + at), head = 8;
        if (len == 1) { if (at + 16 > in.n) return 0; len = be64(in.p + at + 8); head = 16; }
        else if (len == 0) len = in.n - at;
        if (len < head || len > in.n - at) return 0;
        if (!memcmp(in.p + at + 4, type, 4) && !nth--) { out->p = in.p + at + head; out->n = len - head; return 1; }
        at += len;
    }
    return 0;
}
void mp4_close(MP4 *m) { free(m->s); m->s = 0; }
const char *mp4_open(MP4 *m, const unsigned char *data, unsigned long long size)
{
    BOX file = {data, size}, moov, trak, mdia, hdlr, minf, stbl, stsd, mdhd, b, avcc, stsz, stco, stsc, stts, ctts;
    int t, wide = 0, have_ctts;
    unsigned i, n, chunks, fixed;
    memset(m, 0, sizeof *m);
    m->data = data; m->size = size;
    if (!child(file, "moov", 0, &moov)) return "Keine MP4-Datei (moov fehlt)";
    for (t = 0;; t++) {
        if (!child(moov, "trak", t, &trak)) return "Keine Videospur gefunden";
        if (child(trak, "mdia", 0, &mdia) && child(mdia, "hdlr", 0, &hdlr) && hdlr.n >= 12 && !memcmp(hdlr.p + 8, "vide", 4)) break;
    }
    if (!child(mdia, "mdhd", 0, &mdhd) || mdhd.n < 24) return "MP4 beschaedigt (mdhd)";
    m->timescale = be32(mdhd.p + (mdhd.p[0] ? 20 : 12));
    if (!child(mdia, "minf", 0, &minf) || !child(minf, "stbl", 0, &stbl) || !child(stbl, "stsd", 0, &stsd) || stsd.n < 8) return "MP4 beschaedigt (stbl)";
    b.p = stsd.p + 8; b.n = stsd.n - 8;
    {
        BOX e;
        if (!child(b, "avc1", 0, &e) && !child(b, "avc3", 0, &e)) return "Das Video ist nicht H.264 (z.B. H.265, VP9 oder AV1)";
        if (e.n < 78) return "MP4 beschaedigt (avc1)";
        e.p += 78; e.n -= 78;
        if (!child(e, "avcC", 0, &avcc) || avcc.n < 7) return "MP4 beschaedigt (avcC)";
    }
    m->nal_len = (avcc.p[4] & 3) + 1;
    {
        unsigned long long at = 5;
        int set;
        for (set = 0; set < 2; set++) {
            unsigned count, k;
            if (at >= avcc.n) break;
            count = avcc.p[at++] & (set ? 0xFF : 0x1F);
            for (k = 0; k < count; k++) {
                unsigned len;
                if (at + 2 > avcc.n) return "MP4 beschaedigt (avcC)";
                len = avcc.p[at] << 8 | avcc.p[at + 1]; at += 2;
                if (at + len > avcc.n) return "MP4 beschaedigt (avcC)";
                if (!set && m->sps_n < 32) { m->sps[m->sps_n] = avcc.p + at; m->sps_len[m->sps_n++] = len; }
                if (set && m->pps_n < 64) { m->pps[m->pps_n] = avcc.p + at; m->pps_len[m->pps_n++] = len; }
                at += len;
            }
        }
    }
    if (!child(stbl, "stsz", 0, &stsz) || stsz.n < 12 || !child(stbl, "stsc", 0, &stsc) || stsc.n < 8 || !child(stbl, "stts", 0, &stts) || stts.n < 8) return "MP4 beschaedigt (Tabellen)";
    if (!child(stbl, "stco", 0, &stco)) { if (!child(stbl, "co64", 0, &stco)) return "MP4 beschaedigt (stco)"; wide = 1; }
    if (stco.n < 8) return "MP4 beschaedigt (stco)";
    fixed = be32(stsz.p + 4); n = be32(stsz.p + 8); chunks = be32(stco.p + 4);
    if (!n) return "Fragmentiertes MP4 (z.B. Stream-Download) wird noch nicht gelesen";
    if (n > 2000000 || (!fixed && (stsz.n - 12) / 4 < n) || (stco.n - 8) / (wide ? 8 : 4) < chunks) return "MP4 beschaedigt (Anzahl)";
    m->s = (SAMPLE *)calloc(n, sizeof *m->s);
    if (!m->s) return "Zu wenig Speicher";
    m->n = n;
    {                                                  /* offsets: samples per chunk */
        unsigned entries = be32(stsc.p + 4), e = 0, c, k = 0;
        if ((stsc.n - 8) / 12 < entries || !entries) return "MP4 beschaedigt (stsc)";
        for (c = 0; c < chunks && k < n; c++) {
            unsigned long long off = wide ? be64(stco.p + 8 + 8ull * c) : be32(stco.p + 8 + 4ull * c);
            unsigned per, j;
            while (e + 1 < entries && be32(stsc.p + 8 + 12ull * (e + 1)) <= c + 1) e++;
            per = be32(stsc.p + 8 + 12ull * e + 4);
            for (j = 0; j < per && k < n; j++, k++) {
                m->s[k].offset = off; m->s[k].size = fixed ? fixed : be32(stsz.p + 12 + 4ull * k);
                off += m->s[k].size;
                if (off > size) return "Die Datei ist unvollstaendig";
            }
        }
        if (k != n) return "MP4 beschaedigt (chunks)";
    }
    have_ctts = child(stbl, "ctts", 0, &ctts) && ctts.n >= 8;
    {                                                  /* presentation times */
        unsigned entries = be32(stts.p + 4), k = 0;
        long long dts = 0;
        if ((stts.n - 8) / 8 < entries) return "MP4 beschaedigt (stts)";
        for (i = 0; i < entries; i++) {
            unsigned c = be32(stts.p + 8 + 8ull * i), d = be32(stts.p + 12 + 8ull * i), j;
            for (j = 0; j < c && k < n; j++, k++) { m->s[k].pts = dts; dts += d; }
        }
        if (have_ctts) {
            entries = be32(ctts.p + 4); k = 0;
            if ((ctts.n - 8) / 8 < entries) return "MP4 beschaedigt (ctts)";
            for (i = 0; i < entries; i++) {
                unsigned c = be32(ctts.p + 8 + 8ull * i), j; int off = (int)be32(ctts.p + 12 + 8ull * i);
                for (j = 0; j < c && k < n; j++, k++) m->s[k].pts += off;
            }
        }
    }
    return 0;
}

/* ---- bit reader over a NAL (emulation prevention removed) ------------------------------ */
typedef struct { const unsigned char *d; unsigned n, bit; int over; } BITS;
static unsigned u(BITS *b, unsigned k)
{
    unsigned v = 0;
    while (k--) {
        unsigned x = 0;
        if (b->bit < b->n * 8) x = (b->d[b->bit >> 3] >> (7 - (b->bit & 7))) & 1; else b->over = 1;
        v = v << 1 | x; b->bit++;
    }
    return v;
}
static unsigned ue(BITS *b)
{
    unsigned z = 0;
    while (z < 31 && !u(b, 1) && !b->over) z++;
    return (1u << z) - 1 + u(b, z);
}
static int se(BITS *b) { unsigned v = ue(b); return v & 1 ? (int)((v + 1) / 2) : -(int)(v / 2); }
static unsigned unescape(const unsigned char *s, unsigned n, unsigned char *d, unsigned cap)
{
    unsigned i, o = 0, z = 0;
    for (i = 0; i < n && o < cap; i++) {
        if (z >= 2 && s[i] == 3) { z = 0; continue; }
        d[o++] = s[i]; z = s[i] ? 0 : z + 1;
    }
    return o;
}
static int more_data(const BITS *b)                   /* more_rbsp_data() */
{
    unsigned i = b->n;
    unsigned last, k = 0;
    while (i && !b->d[i - 1]) i--;
    if (!i) return 0;
    last = b->d[i - 1];
    while (!(last & 1)) { last >>= 1; k++; }
    return b->bit < (i - 1) * 8 + 7 - k;
}

void h264_init(H264 *h) { memset(h, 0, sizeof *h); }

static void hrd(BITS *b)
{
    unsigned i, n = ue(b);
    u(b, 8);
    for (i = 0; i <= n && i < 32; i++) { ue(b); ue(b); u(b, 1); }
    u(b, 20);
}
static const char *parse_sps(H264 *h, BITS *b)
{
    SPS s; unsigned id;
    memset(&s, 0, sizeof s);
    s.cf = 1; s.matrixco = -1;
    s.profile = u(b, 8); u(b, 16); id = ue(b);
    if (id > 31) return "SPS beschaedigt";
    if (s.profile == 100 || s.profile == 110 || s.profile == 122 || s.profile == 244 || s.profile == 44) {
        s.cf = ue(b); if (s.cf == 3) u(b, 1);
        s.bitdepth = ue(b) | ue(b); u(b, 1);
        s.matrix = u(b, 1);
        if (s.matrix) { s.valid = 1; h->sps[id] = s; return 0; }      /* rejected by h264_check */
    }
    s.lfn = ue(b); s.poct = ue(b);
    if (s.poct == 0) s.lpoc = ue(b);
    else if (s.poct == 1) { unsigned i, n; u(b, 1); se(b); se(b); n = ue(b); for (i = 0; i < n && i < 256; i++) se(b); }
    s.maxref = ue(b); s.gaps = u(b, 1);
    s.mbw = ue(b) + 1; s.mbh = ue(b) + 1;
    s.mbs_only = u(b, 1);
    if (!s.mbs_only) u(b, 1);
    s.d8 = u(b, 1);
    if (u(b, 1)) { s.crop[0] = ue(b) * 2; s.crop[1] = ue(b) * 2; s.crop[2] = ue(b) * 2; s.crop[3] = ue(b) * 2; }
    if (u(b, 1)) {                                     /* VUI: only the colour description matters */
        if (u(b, 1) && u(b, 8) == 255) u(b, 32);
        if (u(b, 1)) u(b, 1);
        if (u(b, 1)) { u(b, 3); s.full = u(b, 1); if (u(b, 1)) { u(b, 16); s.matrixco = u(b, 8); } }
        (void)hrd;
    }
    if (b->over || s.lfn > 12 || s.lpoc > 12 || s.mbw > 512 || s.mbh > 512) return "SPS beschaedigt";
    s.valid = 1; h->sps[id] = s;
    return 0;
}
static const char *parse_pps(H264 *h, BITS *b)
{
    PPS p; unsigned id;
    memset(&p, 0, sizeof p);
    id = ue(b); p.sps = ue(b);
    if (id > 255 || p.sps > 31) return "PPS beschaedigt";
    p.cabac = u(b, 1); p.popp = u(b, 1); p.groups = ue(b);
    if (!p.groups) {
        p.d0 = ue(b); p.d1 = ue(b); p.wp = u(b, 1); p.wb = u(b, 2); p.iqp = se(b); se(b); p.cqo = se(b);
        p.dbc = u(b, 1); p.cip = u(b, 1); p.redundant = u(b, 1);
        p.cqo2 = p.cqo;
        if (more_data(b)) { p.t8 = u(b, 1); p.matrix = u(b, 1); if (!p.matrix) p.cqo2 = se(b); }
    }
    if (b->over || p.d0 > 31 || p.d1 > 31) return "PPS beschaedigt";
    p.valid = 1; h->pps[id] = p;
    return 0;
}
const char *h264_nal(H264 *h, const unsigned char *nal, unsigned len)
{
    unsigned char d[1024]; BITS b;
    unsigned type;
    if (len < 2) return 0;
    type = nal[0] & 31;
    if (type != 7 && type != 8) return 0;
    b.n = unescape(nal + 1, len - 1, d, sizeof d); b.d = d; b.bit = 0; b.over = 0;
    return type == 7 ? parse_sps(h, &b) : parse_pps(h, &b);
}
const char *h264_check(const SPS *s)
{
    if (s->cf != 1) return "Nur 4:2:0 wird unterstuetzt";
    if (s->bitdepth) return "10-Bit-Video kann dieser Decoder noch nicht";
    if (s->matrix) return "Eigene Quantisierungsmatrizen werden noch nicht unterstuetzt";
    if (!s->mbs_only) return "Zeilensprung (interlaced) wird noch nicht unterstuetzt";
    if (s->poct == 1 && !s->matrix && s->gaps != -1) return "Bildreihenfolge-Typ 1 wird noch nicht unterstuetzt";
    if (s->gaps > 0) return "Luecken in der Bildnummer werden nicht unterstuetzt";
    if (s->maxref > 16) return "Zu viele Vorgaengerbilder";
    if (s->mbw < 4 || s->mbh < 4 || s->mbw > 128 || s->mbh > 128 || s->mbw * s->mbh > 120 * 68) return "Aufloesung nicht unterstuetzt (hoechstens 1920x1088)";
    return 0;
}

/* ---- slice header and decoded picture buffer ------------------------------------------- */
typedef struct { DPBE e[34]; int n; } LIST;
static void sort(LIST *l, int (*key)(const DPBE *))       /* ascending, stable */
{
    int i, j;
    for (i = 1; i < l->n; i++) {
        DPBE x = l->e[i];
        for (j = i; j > 0 && key(&l->e[j - 1]) > key(&x); j--) l->e[j] = l->e[j - 1];
        l->e[j] = x;
    }
}
static int k_pn_desc(const DPBE *e) { return -e->pn; }
static int k_poc_desc(const DPBE *e) { return -e->poc; }
static int k_poc_asc(const DPBE *e) { return e->poc; }

static const char *modify(BITS *b, LIST *l, int num, int fn, int maxfn, const H264 *h)
{
    int pred = fn, idx = 0, guard;
    if (l->n > num) l->n = num;
    for (guard = 0; guard < 64; guard++) {
        unsigned op = ue(b);
        int diff, pn, i, j;
        DPBE e;
        LIST out;
        if (op == 3) return 0;
        if (op > 1) return "Langzeit-Referenzen werden noch nicht unterstuetzt";
        diff = (int)ue(b) + 1;
        pred = op == 0 ? pred - diff : pred + diff;
        pred = ((pred % maxfn) + maxfn) % maxfn;
        pn = pred > fn ? pred - maxfn : pred;
        for (i = 0; i < h->ndpb && h->dpb[i].pn != pn; i++) {}
        if (i == h->ndpb || idx >= num) return "Referenzbild fehlt (Datei beschaedigt?)";
        e = h->dpb[i];
        for (out.n = 0, j = 0; j < idx && j < l->n; j++) out.e[out.n++] = l->e[j];
        if (j < idx) return "Referenzliste beschaedigt";
        out.e[out.n++] = e;
        for (j = idx; j < l->n; j++) if (l->e[j].slot != e.slot) out.e[out.n++] = l->e[j];
        if (out.n > num) out.n = num;
        *l = out; idx++;
    }
    return "Referenzliste beschaedigt";
}
static void put(VREF *to, unsigned *n, const LIST *l)
{
    int i;
    *n = l->n > 16 ? 16 : l->n;
    for (i = 0; i < (int)*n; i++) { to[i].slot = l->e[i].slot; to[i].picnum = l->e[i].pn; to[i].poc = l->e[i].poc; }
}
const char *h264_slice(H264 *h, const unsigned char *nal, unsigned len, VJOB *job, unsigned char *out)
{
    static unsigned char d[8192];
    BITS b;
    const PPS *p; const SPS *s;
    LIST P, L0, L1, before, after;
    int type, ref, idr, st, fn, maxfn, maxlsb, poc, spatial = 0, n0, n1, i, weighted, tstart, tend, adaptive = 0, nmm = 0, mm[40], mmco5 = 0;
    int cii = 0, qpd, dbi = 0, a = 0, bb = 0, hb, slot, nslots;
    unsigned ppsid, first;
    if (len < 4 || len + 3 > VMAXDATA) return "Einzelbild ist zu gross";
    type = nal[0] & 31; ref = (nal[0] >> 5) & 3; idr = type == 5;
    b.n = unescape(nal + 1, len - 1, d, sizeof d); b.d = d; b.bit = 0; b.over = 0;
    first = ue(&b);
    if (first) return "Bilder aus mehreren Teilen (Slices) werden noch nicht unterstuetzt";
    st = ue(&b) % 5;
    if (st > 2) return "SP/SI-Bilder werden nicht unterstuetzt";
    ppsid = ue(&b);
    if (ppsid > 255 || !h->pps[ppsid].valid) return "PPS fehlt";
    p = &h->pps[ppsid];
    if (!h->sps[p->sps].valid) return "SPS fehlt";
    s = &h->sps[p->sps];
    {
        const char *e = h264_check(s);
        if (e) return e;
    }
    if (p->groups) return "Slice-Gruppen werden nicht unterstuetzt";
    if (p->redundant) return "Redundante Bilder werden nicht unterstuetzt";
    if (p->matrix) return "Eigene Quantisierungsmatrizen werden noch nicht unterstuetzt";
    if (p->wb > 2) return "PPS beschaedigt";
    maxfn = 1 << (s->lfn + 4); maxlsb = 1 << (s->lpoc + 4);
    fn = u(&b, s->lfn + 4);
    if (idr) { ue(&b); h->ndpb = 0; h->prevmsb = h->prevlsb = 0; h->prevfn = 0; h->fnoffset = 0; }
    if (h->external) {                                  /* the counts come with the picture: only consume */
        if (s->poct == 0) { u(&b, s->lpoc + 4); if (p->popp) se(&b); }
        else if (s->poct == 1 && !h->ext_dpzero) { se(&b); if (p->popp) se(&b); }
        poc = h->ext_poc;
    } else if (s->poct == 0) {
        int lsb = u(&b, s->lpoc + 4), msb, bottom = 0;
        if (p->popp) bottom = se(&b);
        msb = h->prevmsb;
        if (lsb < h->prevlsb && h->prevlsb - lsb >= maxlsb / 2) msb += maxlsb;
        else if (lsb > h->prevlsb && lsb - h->prevlsb > maxlsb / 2) msb -= maxlsb;
        poc = msb + lsb + (bottom < 0 ? bottom : 0);
        if (ref) { h->prevmsb = msb; h->prevlsb = lsb; }
    } else {
        if (!idr && fn < h->prevfn) h->fnoffset += maxfn;
        poc = 2 * (h->fnoffset + fn) - (ref ? 0 : 1);
        h->prevfn = fn;
    }
    n0 = p->d0 + 1; n1 = p->d1 + 1;
    if (st == 1) spatial = u(&b, 1);
    if (st != 2 && u(&b, 1)) { n0 = ue(&b) + 1; if (st == 1) n1 = ue(&b) + 1; }
    if (st != 2 && n0 > 16) return "Referenzliste beschaedigt";
    if (st == 1 && n1 > 16) return "Referenzliste beschaedigt";

    P.n = 0;
    for (i = 0; i < h->ndpb; i++) { DPBE *e = &h->dpb[i]; e->pn = e->fn > fn ? e->fn - maxfn : e->fn; P.e[P.n++] = *e; }
    sort(&P, k_pn_desc);
    before.n = after.n = 0; L0.n = L1.n = 0;
    if (st == 0) L0 = P;
    if (st == 1) {
        for (i = 0; i < h->ndpb; i++) {
            if (h->dpb[i].poc < poc) before.e[before.n++] = h->dpb[i];
            else if (h->dpb[i].poc > poc) after.e[after.n++] = h->dpb[i];
        }
        sort(&before, k_poc_desc); sort(&after, k_poc_asc);
        for (i = 0; i < before.n; i++) L0.e[L0.n++] = before.e[i];
        for (i = 0; i < after.n; i++) { L0.e[L0.n++] = after.e[i]; L1.e[L1.n++] = after.e[i]; }
        for (i = 0; i < before.n; i++) L1.e[L1.n++] = before.e[i];
        if (L1.n > 1 && L1.n == L0.n) {
            for (i = 0; i < L1.n && L1.e[i].slot == L0.e[i].slot; i++) {}
            if (i == L1.n) { DPBE x = L1.e[0]; L1.e[0] = L1.e[1]; L1.e[1] = x; }
        }
    }
    if (st != 2) {
        if (L0.n > n0) L0.n = n0;
        if (u(&b, 1)) { const char *e = modify(&b, &L0, n0, fn, maxfn, h); if (e) return e; }
    }
    if (st == 1) {
        if (L1.n > n1) L1.n = n1;
        if (u(&b, 1)) { const char *e = modify(&b, &L1, n1, fn, maxfn, h); if (e) return e; }
    }
    if ((st != 2 && !L0.n) || (st == 1 && !L1.n)) return "Referenzbild fehlt (Video beginnt nicht mit einem Schluesselbild?)";

    weighted = (p->wp && st == 0) || (p->wb == 1 && st == 1);
    tstart = b.bit;
    if (weighted) {
        int list, k;
        ue(&b); ue(&b);
        for (list = 0; list <= (st == 1); list++)
            for (i = 0; i < (list ? n1 : n0); i++) {
                if (u(&b, 1)) { se(&b); se(&b); }
                if (u(&b, 1)) for (k = 0; k < 4; k++) se(&b);
            }
    }
    tend = b.bit;
    if (ref) {
        if (idr) { u(&b, 1); if (u(&b, 1)) return "Langzeit-Referenzen werden noch nicht unterstuetzt"; }
        else if ((adaptive = u(&b, 1))) {
            for (i = 0; ; i++) {
                unsigned op = ue(&b);
                if (!op) break;
                if (i >= 66 || b.over) return "Slice beschaedigt";
                if (op == 1) { int v = fn - ((int)ue(&b) + 1); if (nmm < 40) mm[nmm++] = v; }
                else if (op == 5) mmco5 = 1;
                else return "Langzeit-Referenzen werden noch nicht unterstuetzt";
            }
        }
    }
    if (mmco5) return "Bildzaehler-Ruecksetzung (MMCO 5) wird noch nicht unterstuetzt";
    if (p->cabac && st != 2) cii = ue(&b);
    qpd = se(&b);
    if (p->dbc) { dbi = ue(&b); if (dbi != 1) { a = se(&b); bb = se(&b); } }
    hb = b.bit;
    if (b.over || (unsigned)hb / 8 + 16 > b.n && b.n == sizeof d) return "Slice-Kopf beschaedigt";

    nslots = (s->maxref > 0 ? s->maxref : 1) + 1;
    for (slot = 0; slot < nslots; slot++) {
        for (i = 0; i < h->ndpb && h->dpb[i].slot != slot; i++) {}
        if (i == h->ndpb) break;
    }
    if (h->external) slot = h->ext_slot;
    else if (slot == nslots) return "Bildspeicher voll (Datei beschaedigt?)";

    memset(job, 0, sizeof *job);
    out[0] = 0; out[1] = 0; out[2] = 1; memcpy(out + 3, nal, len);
    job->len = len + 3;
    job->bits = weighted ? tstart : hb;
    job->bits2 = weighted ? hb - tend : 0;
    job->wp = weighted;
    { BITS w = b; w.bit = hb; w.over = 0; job->word = u(&w, 32); }
    job->r88 = s->cf | s->lfn << 2 | ((s->poct << 6) & 0xff) | s->lpoc << 8 | s->maxref << 13 | 1 << 18 | s->d8 << 20 | 0x200000;
    job->r90 = p->cabac | p->popp << 1 | p->wp << 2 | p->wb << 3 | (p->iqp & 0x3f) << 5 | (p->cqo & 0x1f) << 11 | p->dbc << 16 | p->cip << 17 | p->t8 << 18 | (unsigned)(p->cqo2 & 0x1f) << 19;
    job->r94 = p->d0 | p->d1 << 5;
    job->r98 = st << 13;
    if (st != 2) job->r98 |= ((n0 - 1) & 0x1f) << 20;
    if (st == 1) job->r98 |= spatial << 19 | (unsigned)((n1 - 1) & 0x1f) << 25;
    job->r9c = (qpd & 0x7f) | dbi << 7 | (a & 0xf) << 9 | (bb & 0xf) << 13 | ref << 17 | idr << 19 | cii << 20;
    job->fn = fn; job->maxfn = maxfn; job->nal = nal[0]; job->cabac = p->cabac; job->slot = slot; job->poc = poc;
    put(job->p, &job->np, st == 0 ? &L0 : &P);
    if (st == 1) { put(job->l0, &job->n0, &L0); put(job->l1, &job->n1, &L1); }

    if (ref && !h->external) {
        for (i = 0; i < nmm; i++) {
            int k, o = 0;
            for (k = 0; k < h->ndpb; k++) if (h->dpb[k].pn != mm[i]) h->dpb[o++] = h->dpb[k];
            h->ndpb = o;
        }
        if (!idr && h->ndpb >= (s->maxref > 1 ? s->maxref : 1)) {          /* sliding window */
            int k, low = 0;
            for (k = 1; k < h->ndpb; k++) if (h->dpb[k].pn < h->dpb[low].pn) low = k;
            for (k = low; k + 1 < h->ndpb; k++) h->dpb[k] = h->dpb[k + 1];
            h->ndpb--;
        }
        h->dpb[h->ndpb].fn = h->dpb[h->ndpb].pn = fn;
        h->dpb[h->ndpb].poc = poc; h->dpb[h->ndpb].slot = slot;
        h->ndpb++;
    }
    (void)adaptive;
    return 0;
}

/* MM21: luma in 16x32 tiles, interleaved chroma in 16x16 tiles, buffer h rounded up to 32 */
void picture_to_nv12(const unsigned char *mm21, unsigned w, unsigned h, unsigned vw, unsigned vh, unsigned cx, unsigned cy, unsigned char *y, unsigned char *uv)
{
    const unsigned char *c = mm21 + (size_t)w * ((h + 31) & ~31u);
    unsigned row, x;
    for (row = 0; row < vh; row++) {
        unsigned r = row + cy, n;
        const unsigned char *line = mm21 + (size_t)(r / 32) * (w * 32) + (r % 32) * 16;
        unsigned char *d = y + (size_t)row * vw;
        for (x = 0; x < vw; x += n) {
            unsigned sx = x + cx; n = 16 - sx % 16; if (n > vw - x) n = vw - x;
            memcpy(d + x, line + (size_t)(sx / 16) * 512 + sx % 16, n);
        }
    }
    for (row = 0; row < vh / 2; row++) {
        unsigned r = row + cy / 2, n;
        const unsigned char *line = c + (size_t)(r / 16) * (w * 16) + (r % 16) * 16;
        unsigned char *d = uv + (size_t)row * vw;
        for (x = 0; x < vw; x += n) {
            unsigned sx = x + cx; n = 16 - sx % 16; if (n > vw - x) n = vw - x;
            memcpy(d + x, line + (size_t)(sx / 16) * 256 + sx % 16, n);
        }
    }
}
