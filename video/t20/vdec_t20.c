/* H.264 on the MT6789 video decoder through t20video.sys: the Windows side. Plain C, no Mesa headers. */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vdec_t20.h"

#define T20_PATH L"\\\\.\\T20Video"

struct t20_dec {
    HANDLE dev;
    unsigned mbw, mbh;                                 /* what the session is open for */
    T20DXVA dxva;
    unsigned char *in, *mm21, *nv12;
    size_t pic;                                        /* bytes of one decoder picture */
    int used;                                          /* has been asked to decode */
};

/* The driver takes one session. Chromium makes the decoder for a video's coded
 * size while the one for its display size still exists, so a decoder of this
 * process that never decoded gives its session up to the next one. */
static SRWLOCK lock = SRWLOCK_INIT;
static t20_dec *holder;

static void drop(t20_dec *d)                           /* lock held */
{
    if (d->dev != INVALID_HANDLE_VALUE) CloseHandle(d->dev);
    d->dev = INVALID_HANDLE_VALUE;
    d->mbw = d->mbh = 0;
    if (holder == d) holder = NULL;
}

static HANDLE open_device(void)
{
    return CreateFileW(T20_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}
int t20_present(void)
{
    static int present = -1;
    if (present < 0) {
        DWORD off = 0, size = sizeof off;
        HANDLE h;
        /* HKLM\SOFTWARE\T20\Video, Aus = 1: as if there were no decoder */
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\T20\\Video", L"Aus", RRF_RT_REG_DWORD, NULL, &off, &size) == ERROR_SUCCESS && off) {
            present = 0;
            return 0;
        }
        h = open_device();
        present = h != INVALID_HANDLE_VALUE;
        if (present) CloseHandle(h);
    }
    return present;
}
/* a session for pictures of mbw x mbh macroblocks; NULL or what failed; lock held */
static const char *session(t20_dec *d, unsigned mbw, unsigned mbh, char *err, size_t errlen)
{
    VOPEN o;
    VRESULT res = {0, 0, 0};
    DWORD done = 0;
    unsigned w = mbw * 16, h = mbh * 16;

    if (d->dev != INVALID_HANDLE_VALUE && d->mbw == mbw && d->mbh == mbh) return NULL;
    if (!mbw || !mbh || mbw > 120 || mbh > 68) { snprintf(err, errlen, "%ux%u is more than the decoder takes", w, h); return err; }
    if (holder && holder != d && !holder->used) drop(holder);
    if (d->dev == INVALID_HANDLE_VALUE) d->dev = open_device();
    if (d->dev == INVALID_HANDLE_VALUE) { snprintf(err, errlen, "T20Video cannot be opened (error %lu)", GetLastError()); return err; }
    o.w = w; o.h = h; o.slots = VMAXSLOTS;
    d->mbw = d->mbh = 0;
    if (!DeviceIoControl(d->dev, IOCTL_V_OPEN, &o, sizeof o, &res, sizeof res, &done, NULL) || res.err) {
        snprintf(err, errlen, res.err == 99 ? "the decoder is in use by another video" : "the decoder did not open (error %u)", res.err);
        drop(d);
        return err;
    }
    free(d->mm21); free(d->nv12);
    d->pic = (size_t)w * ((h + 31) & ~31u) * 3 / 2;
    d->mm21 = (unsigned char *)malloc(d->pic);
    d->nv12 = (unsigned char *)malloc((size_t)w * h * 3 / 2);
    if (!d->mm21 || !d->nv12) { snprintf(err, errlen, "no memory for the picture"); return err; }
    d->mbw = mbw; d->mbh = mbh;
    holder = d;
    t20_dxva_init(&d->dxva);
    return NULL;
}
t20_dec *t20_create(unsigned width, unsigned height, char *err, size_t errlen)
{
    t20_dec *d = (t20_dec *)calloc(1, sizeof *d);
    if (!d) return NULL;
    d->dev = INVALID_HANDLE_VALUE;
    d->in = (unsigned char *)malloc(sizeof(VJOB) + VMAXDATA);
    /* claimed now, so that a second video falls back to software instead of staying black */
    if (!d->in) { t20_destroy(d); return NULL; }
    AcquireSRWLockExclusive(&lock);
    const char *e = session(d, (width + 15) / 16, (height + 15) / 16, err, errlen);
    ReleaseSRWLockExclusive(&lock);
    if (e) { t20_destroy(d); return NULL; }
    return d;
}
void t20_destroy(t20_dec *d)
{
    if (!d) return;
    AcquireSRWLockExclusive(&lock);
    drop(d);
    ReleaseSRWLockExclusive(&lock);
    free(d->in); free(d->mm21); free(d->nv12); free(d);
}
int t20_decode(t20_dec *d, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
               const uint8_t *bits, unsigned len, const uint8_t **data, unsigned *stride, unsigned *rows,
               unsigned *width, unsigned *height, unsigned *us, char *err, size_t errlen)
{
    VJOB job;
    VRESULT res = {0, 0, 0};
    DWORD done = 0;
    const char *e;
    unsigned w, h, slot;

    AcquireSRWLockExclusive(&lock);
    d->used = 1;                                       /* from here on nobody takes the session away */
    e = session(d, pp->wFrameWidthInMbsMinus1 + 1u, pp->wFrameHeightInMbsMinus1 + 1u, err, errlen);
    ReleaseSRWLockExclusive(&lock);
    if (e) return -1;
    w = d->mbw * 16; h = d->mbh * 16;
    e = t20_dxva_job(&d->dxva, pp, qm, bits, len, &job, d->in + sizeof job);
    if (e) { snprintf(err, errlen, "%s", e); return -1; }
    memcpy(d->in, &job, sizeof job);
    if (!DeviceIoControl(d->dev, IOCTL_V_DECODE, d->in, (DWORD)(sizeof job + job.len), &res, sizeof res, &done, NULL) || res.err) {
        snprintf(err, errlen, "decoder error %u (0x%x)", res.err, res.hw);
        if (res.err == 98) d->mbw = 0;                 /* the session is gone (sleep): open again */
        return -1;
    }
    *us = res.us;
    slot = job.slot;
    if (!DeviceIoControl(d->dev, IOCTL_V_READ, &slot, sizeof slot, d->mm21, (DWORD)d->pic, &done, NULL) || done != d->pic) {
        snprintf(err, errlen, "the picture could not be read (error %lu)", GetLastError());
        return -1;
    }
    picture_to_nv12(d->mm21, w, h, w, h, 0, 0, d->nv12, d->nv12 + (size_t)w * h);
    *data = d->nv12; *stride = w; *rows = h; *width = w; *height = h;
    return 0;
}
