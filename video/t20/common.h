/* Interface between the player (user mode) and t20video.sys */
typedef struct { int slot, picnum, poc; } VREF;
typedef struct { unsigned w, h; } VSIZE;               /* coded size, multiples of 16 */
typedef struct { unsigned w, h, slots; } VOPEN;
typedef struct {
    unsigned len;                                      /* bytes of the slice NAL (with start code) that follow */
    unsigned bits, bits2, wp, word, r88, r90, r94, r98, r9c, fn, maxfn, nal, cabac, slot; int poc;
    unsigned np, n0, n1; VREF p[16], l0[16], l1[16];
} VJOB;
typedef struct { unsigned err, hw, us; } VRESULT;      /* err 0 = picture is complete */

#define VMAXSLOTS 17u
#define VMAXDATA  0x1F0000u
#define VCTL(n, m) CTL_CODE(0x8000, 0x800 + (n), m, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_V_OPEN   VCTL(0, METHOD_BUFFERED)        /* in VOPEN, out VRESULT */
#define IOCTL_V_DECODE VCTL(1, METHOD_BUFFERED)        /* in VJOB + data, out VRESULT */
#define IOCTL_V_READ   VCTL(2, METHOD_OUT_DIRECT)      /* in unsigned slot, out MM21 picture */
#if !defined(T20_HOST) && defined(GUID_DEFINED)
static const GUID GUID_T20VIDEO = {0x7b0c1f6e,0x2a41,0x4d0b,{0x9c,0x3e,0x54,0x32,0x30,0x76,0x69,0x64}};
#endif
