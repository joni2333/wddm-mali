/* H.264 on the MT6789 video decoder (t20video.sys), behind the calls of vdec.h */
#ifndef VDEC_T20_H
#define VDEC_T20_H
#include <stddef.h>
#include <stdint.h>
#include "../vdpu383/lib/v383_dxva.h"
#include "h264.h"
#ifdef __cplusplus
extern "C" {
#endif
/* What one DXVA picture needs: parameters plus the DPB state that maps surfaces to decoder slots */
typedef struct { H264 h; int surface[VMAXSLOTS]; } T20DXVA;
void t20_dxva_init(T20DXVA *t);
const char *t20_dxva_job(T20DXVA *t, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                         const uint8_t *bits, unsigned len, VJOB *job, unsigned char *out);
typedef struct t20_dec t20_dec;
int t20_present(void);
t20_dec *t20_create(unsigned width, unsigned height, char *err, size_t errlen);
void t20_destroy(t20_dec *d);
int t20_decode(t20_dec *d, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
               const uint8_t *bits, unsigned len, const uint8_t **data, unsigned *stride, unsigned *rows,
               unsigned *width, unsigned *height, unsigned *us, char *err, size_t errlen);
#ifdef __cplusplus
}
#endif
#endif
