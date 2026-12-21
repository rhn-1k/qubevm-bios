// QubeVM graphical boot screen, boot menu and setup utility.
//
// Copyright (C) 2026  NixelTech
// Copyright (C) 2026  Rhn
//
// This file may be distributed under the terms of the GNU LGPLv3 license.

#include "biosvar.h"
#include "bregs.h"
#include "config.h"
#include "farptr.h"
#include "fw/paravirt.h"
#include "hw/pcidevice.h"
#include "hw/ps2port.h"
#include "hw/rtc.h"
#include "hw/usb-hid.h"
#include "hw/virtio-pci.h"
#include "hw/virtio-ring.h"
#include "malloc.h"
#include "output.h"
#include "qube_assets.h"
#include "qube_ui.h"
#include "stacks.h"
#include "std/bda.h"
#include "std/vbe.h"
#include "string.h"
#include "tcgbios.h"
#include "util.h"
#include "x86.h"

#define QUBE_IPL_FLOPPY   0x01
#define QUBE_IPL_HARDDISK 0x02
#define QUBE_IPL_CDROM    0x03
#define QUBE_IPL_CBFS     0x20
#define QUBE_IPL_BEV      0x80
#define QUBE_IPL_BCV      0x81
#define QUBE_IPL_HALT     0xf0

#define QUBE_BAR_BLOCKS   12
#define QUBE_BAR_BLK_W    16
#define QUBE_BAR_BLK_H    12
#define QUBE_BAR_BLK_GAP  4

#define CMOS_QUBE_MAGIC   0x60
#define CMOS_QUBE_FLAGS   0x61
#define CMOS_QUBE_TIMEOUT 0x62
#define CMOS_QUBE_RETRY   0x63
#define CMOS_QUBE_EXTRA   0x64
#define CMOS_QUBE_CSUM    0x65
#define QUBE_CMOS_SIG     0xA6

#define COL_BLACK         0x000000
#define COL_WHITE         0xF8FAFC
#define COL_SILVER        0xCBD5E1
#define COL_MUTED         0x64748B
#define COL_CYAN          0x38BDF8
#define COL_LAVENDER      0x818CF8
#define COL_BAR_EMPTY     0x1E2536
#define COL_ERR_RED       0xFB7185
#define COL_OK_GREEN      0x34D399
#define COL_WARN_AMBER    0xFBBF24

#define COL_BG_DARK       0x090B10
#define COL_HDR_BG        0x10141F
#define COL_PANEL_BG      0x141926
#define COL_CARD_BG       0x181F2E
#define COL_HELP_BG       0x101520
#define COL_BORDER        0x252E42
#define COL_TAB_ACTIVE    0x1C2538
#define COL_SEL_BG        0x1E3A5F
#define COL_FOOTER_BG     0x0D111A

#define CURSOR_W 12
#define CURSOR_H 16

u32 QubeFbAddr VARLOW;
u32 QubeBackBuf VARLOW;
u16 QubeFbW VARLOW;
u16 QubeFbH VARLOW;
u16 QubeFbPitch VARLOW;
u8  QubeFbBpp VARLOW;
u8  QubeGfxActive VARLOW;
u8  QubeQuietBoot VARLOW;
u8  QubeFastBar VARLOW;
u8  QubeLang VARLOW;
u8  QubeUsbFirst VARLOW;
u8  QubeMouseSens VARLOW;
u8  QubeNumLock VARLOW;
u8  QubeMinimalSplash VARLOW;
u16 QubeMenuTimeoutMs VARLOW;
u8  QubeBootBeep VARLOW;
u8  QubePreferVirtio VARLOW;
u8  QubeKbdFast VARLOW;
u8  QubeUsbMousePoll VARLOW;
u8  QubeVirtioGpuActive VARLOW;
u16 QubeVbeMode VARLOW;
u8  QubeResumeGfx VARLOW;

static struct vp_device QubeVgpuDev;
static struct vring_virtqueue *QubeVgpuVq;

static u8  QubeCursorSave[CURSOR_W * CURSOR_H * 4];
static u8  QubeCursorVisible;
static int QubeCursorX;
static int QubeCursorY;

#define T(en, ru) (QubeLang ? (ru) : (en))

int
qube_is_ru(void)
{
    return QubeLang ? 1 : 0;
}

static void
qube_int10(struct bregs *br)
{
    br->flags = F_IF;
    call16_int(0x10, br);
}

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO        0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D      0x0101
#define VIRTIO_GPU_CMD_SET_SCANOUT             0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH          0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D     0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM       2
#define VIRTIO_GPU_MAX_SCANOUTS                16

struct virtio_gpu_ctrl_hdr {
    u32 type;
    u32 flags;
    u64 fence_id;
    u32 ctx_id;
    u32 padding;
} PACKED;

struct virtio_gpu_rect {
    u32 x;
    u32 y;
    u32 width;
    u32 height;
} PACKED;

struct virtio_gpu_display_one {
    struct virtio_gpu_rect r;
    u32 enabled;
    u32 flags;
} PACKED;

struct virtio_gpu_resp_display_info {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_display_one pmodes[VIRTIO_GPU_MAX_SCANOUTS];
} PACKED;

struct virtio_gpu_resource_create_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    u32 resource_id;
    u32 format;
    u32 width;
    u32 height;
} PACKED;

struct virtio_gpu_mem_entry {
    u64 addr;
    u32 length;
    u32 padding;
} PACKED;

struct virtio_gpu_resource_attach_backing {
    struct virtio_gpu_ctrl_hdr hdr;
    u32 resource_id;
    u32 nr_entries;
    struct virtio_gpu_mem_entry entry;
} PACKED;

struct virtio_gpu_set_scanout {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    u32 scanout_id;
    u32 resource_id;
} PACKED;

struct virtio_gpu_transfer_to_host_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    u64 offset;
    u32 resource_id;
    u32 padding;
} PACKED;

struct virtio_gpu_resource_flush {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    u32 resource_id;
    u32 padding;
} PACKED;

static u8 QubeVgpuReqBuf[256] __attribute__((aligned(16)));
static u8 QubeVgpuRespBuf[512] __attribute__((aligned(16)));

static int
qube_vgpu_cmd(u32 req_len, u32 resp_len)
{
    if (!QubeVgpuVq)
        return -1;
    struct vring_list sg[2];
    sg[0].addr = (char *)QubeVgpuReqBuf;
    sg[0].length = req_len;
    sg[1].addr = (char *)QubeVgpuRespBuf;
    sg[1].length = resp_len;
    memset(QubeVgpuRespBuf, 0, resp_len);
    vring_add_buf(QubeVgpuVq, sg, 1, 1, 0, 0);
    vring_kick(&QubeVgpuDev, QubeVgpuVq, 1);
    u32 end = irqtimer_calc(1000);
    while (!vring_more_used(QubeVgpuVq)) {
        if (irqtimer_check(end))
            return -1;
        yield_toirq();
    }
    vring_get_buf(QubeVgpuVq, NULL);
    return 0;
}

static void
qube_vgpu_flush_rect(int x, int y, int w, int h)
{
    if (!QubeVirtioGpuActive || !QubeVgpuVq)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > QubeFbW) w = QubeFbW - x;
    if (y + h > QubeFbH) h = QubeFbH - y;
    if (w <= 0 || h <= 0)
        return;

    struct virtio_gpu_transfer_to_host_2d *xfer = (void *)QubeVgpuReqBuf;
    memset(xfer, 0, sizeof(*xfer));
    xfer->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer->r.x = x;
    xfer->r.y = y;
    xfer->r.width = w;
    xfer->r.height = h;
    xfer->offset = (u64)(((u32)y * QubeFbW + (u32)x) * 4);
    xfer->resource_id = 1;
    qube_vgpu_cmd(sizeof(*xfer), sizeof(struct virtio_gpu_ctrl_hdr));

    struct virtio_gpu_resource_flush *fl = (void *)QubeVgpuReqBuf;
    memset(fl, 0, sizeof(*fl));
    fl->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    fl->r.x = x;
    fl->r.y = y;
    fl->r.width = w;
    fl->r.height = h;
    fl->resource_id = 1;
    qube_vgpu_cmd(sizeof(*fl), sizeof(struct virtio_gpu_ctrl_hdr));
}

static int
qube_virtio_gpu_init(void)
{
    struct pci_device *pci = NULL;
    struct pci_device *p;
    foreachpci(p) {
        if (p->vendor == 0x1af4 && p->device == 0x1050) {
            pci = p;
            break;
        }
    }
    if (!pci)
        return 0;

    vp_init_simple(&QubeVgpuDev, pci);
    u64 features = vp_get_features(&QubeVgpuDev);
    if (!(features & (1ULL << VIRTIO_F_VERSION_1))) {
        vp_reset(&QubeVgpuDev);
        return 0;
    }
    vp_set_features(&QubeVgpuDev, 1ULL << VIRTIO_F_VERSION_1);
    vp_set_status(&QubeVgpuDev, VIRTIO_CONFIG_S_ACKNOWLEDGE |
                  VIRTIO_CONFIG_S_DRIVER | VIRTIO_CONFIG_S_FEATURES_OK);
    if (vp_find_vq(&QubeVgpuDev, 0, &QubeVgpuVq) < 0) {
        vp_reset(&QubeVgpuDev);
        return 0;
    }
    vp_set_status(&QubeVgpuDev, VIRTIO_CONFIG_S_ACKNOWLEDGE |
                  VIRTIO_CONFIG_S_DRIVER | VIRTIO_CONFIG_S_FEATURES_OK |
                  VIRTIO_CONFIG_S_DRIVER_OK);

    int w = 800, h = 600;
    struct virtio_gpu_ctrl_hdr *dreq = (void *)QubeVgpuReqBuf;
    memset(dreq, 0, sizeof(*dreq));
    dreq->type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
    if (qube_vgpu_cmd(sizeof(*dreq), sizeof(struct virtio_gpu_resp_display_info)) == 0) {
        struct virtio_gpu_resp_display_info *dresp = (void *)QubeVgpuRespBuf;
        if (dresp->pmodes[0].enabled && dresp->pmodes[0].r.width >= 640
            && dresp->pmodes[0].r.height >= 480
            && dresp->pmodes[0].r.width <= 1024
            && dresp->pmodes[0].r.height <= 768) {
            w = dresp->pmodes[0].r.width;
            h = dresp->pmodes[0].r.height;
        }
    }

    u32 fb_size = (u32)w * (u32)h * 4;
    void *fb = memalign_tmphigh(PAGE_SIZE, fb_size);
    if (!fb) {
        vp_reset(&QubeVgpuDev);
        QubeVgpuVq = NULL;
        return 0;
    }
    memset(fb, 0, fb_size);

    struct virtio_gpu_resource_create_2d *rc = (void *)QubeVgpuReqBuf;
    memset(rc, 0, sizeof(*rc));
    rc->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    rc->resource_id = 1;
    rc->format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    rc->width = w;
    rc->height = h;
    qube_vgpu_cmd(sizeof(*rc), sizeof(struct virtio_gpu_ctrl_hdr));

    struct virtio_gpu_resource_attach_backing *ab = (void *)QubeVgpuReqBuf;
    memset(ab, 0, sizeof(*ab));
    ab->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    ab->resource_id = 1;
    ab->nr_entries = 1;
    ab->entry.addr = (u64)(u32)fb;
    ab->entry.length = fb_size;
    qube_vgpu_cmd(sizeof(*ab), sizeof(struct virtio_gpu_ctrl_hdr));

    struct virtio_gpu_set_scanout *ss = (void *)QubeVgpuReqBuf;
    memset(ss, 0, sizeof(*ss));
    ss->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    ss->r.x = 0;
    ss->r.y = 0;
    ss->r.width = w;
    ss->r.height = h;
    ss->scanout_id = 0;
    ss->resource_id = 1;
    qube_vgpu_cmd(sizeof(*ss), sizeof(struct virtio_gpu_ctrl_hdr));

    QubeFbAddr = (u32)fb;
    QubeFbW = w;
    QubeFbH = h;
    QubeFbPitch = w * 4;
    QubeFbBpp = 32;
    QubeBackBuf = (u32)memalign_tmphigh(PAGE_SIZE, fb_size);
    if (QubeBackBuf)
        memset((void *)QubeBackBuf, 0, fb_size);
    QubeGfxActive = 1;
    QubeVirtioGpuActive = 1;
    qube_vgpu_flush_rect(0, 0, w, h);
    return 1;
}

static void
qube_beep(u16 freq_hz, u32 ms)
{
    if (!QubeBootBeep || freq_hz == 0)
        return;
    u16 div = (u16)(1193180 / freq_hz);
    outb(0xb6, 0x43);
    outb(div & 0xff, 0x42);
    outb((div >> 8) & 0xff, 0x42);
    u8 tmp = inb(0x61);
    outb(tmp | 0x03, 0x61);
    u32 end = irqtimer_calc(ms);
    while (!irqtimer_check(end))
        yield_toirq();
    outb(tmp & ~0x03, 0x61);
}


static inline u32
qube_draw_target(void)
{
    return QubeBackBuf ? QubeBackBuf : QubeFbAddr;
}

static void
qube_cursor_hide(void)
{
    if (!QubeCursorVisible || !QubeGfxActive || !QubeFbAddr)
        return;
    int bpp_bytes = QubeFbBpp / 8;
    int w = CURSOR_W;
    int h = CURSOR_H;
    if (QubeCursorX + w > QubeFbW) w = QubeFbW - QubeCursorX;
    if (QubeCursorY + h > QubeFbH) h = QubeFbH - QubeCursorY;
    if (w > 0 && h > 0) {
        int r;
        int row_bytes = w * bpp_bytes;
        for (r = 0; r < h; r++) {
            u32 off = (u32)(QubeCursorY + r) * QubeFbPitch + (u32)QubeCursorX * bpp_bytes;
            memcpy((void *)(QubeFbAddr + off),
                   &QubeCursorSave[r * CURSOR_W * bpp_bytes], row_bytes);
        }
    }
    if (QubeVirtioGpuActive)
        qube_vgpu_flush_rect(QubeCursorX, QubeCursorY, w, h);
    QubeCursorVisible = 0;
}

static inline void
qube_putpixel_at(u32 base, int x, int y, u32 rgb)
{
    if (x < 0 || y < 0 || x >= QubeFbW || y >= QubeFbH)
        return;
    u8 *p = (u8 *)base + (u32)y * QubeFbPitch;
    if (QubeFbBpp == 32) {
        *((volatile u32 *)(p + x * 4)) = rgb;
    } else if (QubeFbBpp == 24) {
        volatile u8 *q = p + x * 3;
        q[0] = rgb & 0xff;
        q[1] = (rgb >> 8) & 0xff;
        q[2] = (rgb >> 16) & 0xff;
    } else if (QubeFbBpp == 16) {
        u16 r = (rgb >> 19) & 0x1f;
        u16 g = (rgb >> 10) & 0x3f;
        u16 b = (rgb >> 3) & 0x1f;
        *((volatile u16 *)(p + x * 2)) = (r << 11) | (g << 5) | b;
    }
}

static void
qube_cursor_show(int mx, int my)
{
    static const char *const cursor[CURSOR_H] = {
        "X...........",
        "XX..........",
        "XOX.........",
        "XOOX........",
        "XOOOX.......",
        "XOOOOX......",
        "XOOOOOX.....",
        "XOOOOOOX....",
        "XOOOOOOOX...",
        "XOOOOOOOOX..",
        "XOOOOOXXXXX.",
        "XOOXOOX.....",
        "XOX.XOOX....",
        "XX..XOOX....",
        "X....XOOX...",
        ".....XXXX..."
    };
    if (!QubeGfxActive || !QubeFbAddr)
        return;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (mx >= QubeFbW) mx = QubeFbW - 1;
    if (my >= QubeFbH) my = QubeFbH - 1;

    int bpp_bytes = QubeFbBpp / 8;
    int w = CURSOR_W;
    int h = CURSOR_H;
    if (mx + w > QubeFbW) w = QubeFbW - mx;
    if (my + h > QubeFbH) h = QubeFbH - my;

    if (w > 0 && h > 0) {
        int r;
        int row_bytes = w * bpp_bytes;
        for (r = 0; r < h; r++) {
            u32 off = (u32)(my + r) * QubeFbPitch + (u32)mx * bpp_bytes;
            memcpy(&QubeCursorSave[r * CURSOR_W * bpp_bytes],
                   (const void *)(QubeFbAddr + off), row_bytes);
        }
        int c;
        for (r = 0; r < h; r++) {
            for (c = 0; c < w; c++) {
                char ch = cursor[r][c];
                if (ch == 'X')
                    qube_putpixel_at(QubeFbAddr, mx + c, my + r, COL_BLACK);
                else if (ch == 'O')
                    qube_putpixel_at(QubeFbAddr, mx + c, my + r, COL_WHITE);
            }
        }
    }
    if (QubeVirtioGpuActive)
        qube_vgpu_flush_rect(mx, my, w, h);
    QubeCursorX = mx;
    QubeCursorY = my;
    QubeCursorVisible = 1;
}

static void
qube_present_rect(int x, int y, int w, int h)
{
    if (!QubeGfxActive || !QubeBackBuf || !QubeFbAddr)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > QubeFbW) w = QubeFbW - x;
    if (y + h > QubeFbH) h = QubeFbH - y;
    if (w <= 0 || h <= 0)
        return;
    u32 bpp_bytes = QubeFbBpp / 8;
    u32 row_bytes = (u32)w * bpp_bytes;
    u32 x_off = (u32)x * bpp_bytes;
    int row;
    for (row = 0; row < h; row++) {
        u32 off = (u32)(y + row) * QubeFbPitch + x_off;
        memcpy((void *)(QubeFbAddr + off), (const void *)(QubeBackBuf + off), row_bytes);
    }
    if (QubeVirtioGpuActive)
        qube_vgpu_flush_rect(x, y, w, h);
}

static void
qube_present(void)
{
    if (!QubeGfxActive || !QubeBackBuf || !QubeFbAddr)
        return;
    memcpy((void *)QubeFbAddr, (const void *)QubeBackBuf, (u32)QubeFbH * QubeFbPitch);
    if (QubeVirtioGpuActive)
        qube_vgpu_flush_rect(0, 0, QubeFbW, QubeFbH);
}

static inline void
qube_putpixel(int x, int y, u32 rgb)
{
    qube_putpixel_at(qube_draw_target(), x, y, rgb);
}

static void
qube_fillrect(int x, int y, int w, int h, u32 rgb)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > QubeFbW) w = QubeFbW - x;
    if (y + h > QubeFbH) h = QubeFbH - y;
    if (w <= 0 || h <= 0)
        return;
    u32 base = qube_draw_target();
    int row, col;
    if (QubeFbBpp == 32) {
        for (row = 0; row < h; row++) {
            u32 *p = (u32 *)((u8 *)base + (u32)(y + row) * QubeFbPitch) + x;
            for (col = 0; col < w; col++)
                p[col] = rgb;
        }
    } else if (QubeFbBpp == 24) {
        u8 b = rgb & 0xff;
        u8 g = (rgb >> 8) & 0xff;
        u8 r = (rgb >> 16) & 0xff;
        for (row = 0; row < h; row++) {
            u8 *p = (u8 *)base + (u32)(y + row) * QubeFbPitch + x * 3;
            for (col = 0; col < w; col++) {
                p[0] = b;
                p[1] = g;
                p[2] = r;
                p += 3;
            }
        }
    } else if (QubeFbBpp == 16) {
        u16 c16 = (((rgb >> 19) & 0x1f) << 11) | (((rgb >> 10) & 0x3f) << 5) | ((rgb >> 3) & 0x1f);
        for (row = 0; row < h; row++) {
            u16 *p = (u16 *)((u8 *)base + (u32)(y + row) * QubeFbPitch) + x;
            for (col = 0; col < w; col++)
                p[col] = c16;
        }
    }
}

static void
qube_draw_grad_hline(int x, int y, int w, int h, u32 c1, u32 c2)
{
    if (w <= 0 || h <= 0)
        return;
    int r1 = (c1 >> 16) & 0xff, g1 = (c1 >> 8) & 0xff, b1 = c1 & 0xff;
    int r2 = (c2 >> 16) & 0xff, g2 = (c2 >> 8) & 0xff, b2 = c2 & 0xff;
    int i, j;
    for (i = 0; i < w; i++) {
        int r = r1 + ((r2 - r1) * i) / (w > 1 ? w - 1 : 1);
        int g = g1 + ((g2 - g1) * i) / (w > 1 ? w - 1 : 1);
        int b = b1 + ((b2 - b1) * i) / (w > 1 ? w - 1 : 1);
        u32 col = ((u32)r << 16) | ((u32)g << 8) | (u32)b;
        for (j = 0; j < h; j++)
            qube_putpixel(x + i, y + j, col);
    }
}

static void
qube_draw_border(int x, int y, int w, int h, u32 rgb)
{
    qube_fillrect(x, y, w, 1, rgb);
    qube_fillrect(x, y + h - 1, w, 1, rgb);
    qube_fillrect(x, y, 1, h, rgb);
    qube_fillrect(x + w - 1, y, 1, h, rgb);
}

static u32
qube_utf8_next(const char **p)
{
    const u8 *s = (const u8 *)(*p);
    u8 c = s[0];
    if (c < 0x80) {
        *p += 1;
        return c;
    }
    if ((c & 0xe0) == 0xc0 && (s[1] & 0xc0) == 0x80) {
        u32 cp = ((u32)(c & 0x1f) << 6) | (u32)(s[1] & 0x3f);
        *p += 2;
        return cp;
    }
    if ((c & 0xf0) == 0xe0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
        u32 cp = ((u32)(c & 0x0f) << 12) | ((u32)(s[1] & 0x3f) << 6) | (u32)(s[2] & 0x3f);
        *p += 3;
        return cp;
    }
    *p += 1;
    return '?';
}

static int
qube_utf8_len(const char *s)
{
    int n = 0;
    while (*s) {
        qube_utf8_next(&s);
        n++;
    }
    return n;
}

static int
qube_glyph_index(u32 cp)
{
    if (cp >= 32 && cp <= 126)
        return (int)(cp - 32);
    if (cp >= 0x0410 && cp <= 0x044f)
        return 95 + (int)(cp - 0x0410);
    if (cp == 0x0401)
        return 159;
    if (cp == 0x0451)
        return 160;
    return 0;
}

static void
qube_draw_glyph(int x, int y, u32 cp, u32 fg, u32 bg, int opaque)
{
    int gidx = qube_glyph_index(cp);
    const u8 *glyph = &qube_font16[gidx * 16];
    int row, bit;
    for (row = 0; row < 16; row++) {
        u8 line = glyph[row];
        for (bit = 0; bit < 8; bit++) {
            if (line & (0x80 >> bit))
                qube_putpixel(x + bit, y + row, fg);
            else if (opaque)
                qube_putpixel(x + bit, y + row, bg);
        }
    }
}

static void
qube_draw_str(int x, int y, const char *s, u32 fg, u32 bg, int opaque)
{
    while (*s) {
        u32 cp = qube_utf8_next(&s);
        qube_draw_glyph(x, y, cp, fg, bg, opaque);
        x += 8;
    }
}

static void
qube_draw_str_n(int x, int y, const char *s, int max_chars, u32 fg, u32 bg, int opaque)
{
    int i = 0;
    while (*s && i < max_chars) {
        u32 cp = qube_utf8_next(&s);
        qube_draw_glyph(x, y, cp, fg, bg, opaque);
        x += 8;
        i++;
    }
}

static void
qube_draw_str_center(int y, const char *s, u32 fg, u32 bg, int opaque)
{
    int len = qube_utf8_len(s);
    int x = (QubeFbW - len * 8) / 2;
    qube_draw_str(x, y, s, fg, bg, opaque);
}

static void
qube_draw_logo_alpha(int ox, int oy, int fade_num, int fade_den)
{
    int idx = 0;
    int px = 0;
    int total = QUBE_LOGO_W * QUBE_LOGO_H;
    while (idx < QUBE_LOGO_RLE_LEN && px < total) {
        u8 run = qube_logo_rle[idx++];
        u8 a4 = qube_logo_rle[idx++];
        if (a4 == 0) {
            px += run;
            continue;
        }
        while (run-- && px < total) {
            int x = px % QUBE_LOGO_W;
            int y = px / QUBE_LOGO_W;
            int r = (QUBE_GRAD_R0 + (QUBE_GRAD_RX * x) / (QUBE_LOGO_W - 1)
                     + (QUBE_GRAD_RY * y) / (QUBE_LOGO_H - 1)) >> 8;
            int g = (QUBE_GRAD_G0 + (QUBE_GRAD_GX * x) / (QUBE_LOGO_W - 1)
                     + (QUBE_GRAD_GY * y) / (QUBE_LOGO_H - 1)) >> 8;
            int b = (QUBE_GRAD_B0 + (QUBE_GRAD_BX * x) / (QUBE_LOGO_W - 1)
                     + (QUBE_GRAD_BY * y) / (QUBE_LOGO_H - 1)) >> 8;
            if (r < 0) r = 0;
            if (r > 255) r = 255;
            if (g < 0) g = 0;
            if (g > 255) g = 255;
            if (b < 0) b = 0;
            if (b > 255) b = 255;
            if (a4 < 15) {
                r = (r * a4) / 15;
                g = (g * a4) / 15;
                b = (b * a4) / 15;
            }
            if (fade_num < fade_den) {
                r = (r * fade_num) / fade_den;
                g = (g * fade_num) / fade_den;
                b = (b * fade_num) / fade_den;
            }
            qube_putpixel(ox + x, oy + y, ((u32)r << 16) | ((u32)g << 8) | (u32)b);
            px++;
        }
    }
}


static void
qube_draw_pill(int x, int y, int w, int h, u32 fill, u32 border)
{
    if (w < 4 || h < 4)
        return;
    qube_fillrect(x + 1, y, w - 2, h, fill);
    qube_fillrect(x, y + 1, 1, h - 2, border);
    qube_fillrect(x + w - 1, y + 1, 1, h - 2, border);
    qube_fillrect(x + 1, y, w - 2, 1, border);
    qube_fillrect(x + 1, y + h - 1, w - 2, 1, border);
}

static int
qube_splash_logo_y(void)
{
    int y = (QubeFbH - QUBE_LOGO_H) / 2 - 60;
    if (y < 24)
        y = 24;
    return y;
}

static int
qube_splash_prompt_y(void)
{
    return qube_splash_logo_y() + QUBE_LOGO_H + 26;
}

static int
qube_splash_status_y(void)
{
    return qube_splash_prompt_y() + 44;
}

static u32
qube_scale_rgb(u32 rgb, int num, int den)
{
    if (num >= den)
        return rgb;
    int r = (((rgb >> 16) & 0xff) * num) / den;
    int g = (((rgb >> 8) & 0xff) * num) / den;
    int b = ((rgb & 0xff) * num) / den;
    return ((u32)r << 16) | ((u32)g << 8) | (u32)b;
}

static void
qube_draw_splash_prompt_fade(int num, int den)
{
    int y = qube_splash_prompt_y();
    const char *k1 = "F2";
    const char *p1 = T(" BIOS Utility", " Утилита BIOS");
    const char *k2 = "Esc";
    const char *p2 = T(" Boot Menu", " Меню загрузки");
    int w1 = (qube_utf8_len(k1) + qube_utf8_len(p1)) * 8 + 20;
    int w2 = (qube_utf8_len(k2) + qube_utf8_len(p2)) * 8 + 20;
    int gap = 16;
    int total_w = w1 + gap + w2;
    int x1 = (QubeFbW - total_w) / 2;
    int x2 = x1 + w1 + gap;

    u32 c_bg = qube_scale_rgb(COL_HDR_BG, num, den);
    u32 c_bd = qube_scale_rgb(COL_BORDER, num, den);
    u32 c_key = qube_scale_rgb(COL_CYAN, num, den);
    u32 c_txt = qube_scale_rgb(COL_SILVER, num, den);

    qube_fillrect(0, y - 4, QubeFbW, 28, COL_BLACK);
    qube_draw_pill(x1, y - 2, w1, 22, c_bg, c_bd);
    qube_draw_str(x1 + 10, y + 1, k1, c_key, c_bg, 1);
    qube_draw_str(x1 + 10 + qube_utf8_len(k1) * 8, y + 1, p1, c_txt, c_bg, 1);

    qube_draw_pill(x2, y - 2, w2, 22, c_bg, c_bd);
    qube_draw_str(x2 + 10, y + 1, k2, c_key, c_bg, 1);
    qube_draw_str(x2 + 10 + qube_utf8_len(k2) * 8, y + 1, p2, c_txt, c_bg, 1);
}

static void
qube_delay_ms(u32 ms)
{
    if (ms == 0)
        return;
    u32 end = irqtimer_calc(ms);
    while (!irqtimer_check(end))
        yield_toirq();
}

static void
qube_draw_splash_base(int show_prompt, int do_fade)
{
    if (!QubeGfxActive)
        return;
    qube_cursor_hide();
    qube_fillrect(0, 0, QubeFbW, QubeFbH, COL_BLACK);
    qube_present();

    int lx = (QubeFbW - QUBE_LOGO_W) / 2;
    int ly = qube_splash_logo_y();
    if (do_fade) {
        int step;
        for (step = 1; step <= 6; step++) {
            qube_draw_logo_alpha(lx, ly, step, 6);
            qube_present_rect(lx, ly, QUBE_LOGO_W, QUBE_LOGO_H);
            if (show_prompt && step >= 3) {
                qube_draw_splash_prompt_fade(step - 2, 4);
                qube_present_rect(0, qube_splash_prompt_y() - 4, QubeFbW, 28);
            }
            qube_delay_ms(28);
        }
    } else {
        qube_draw_logo_alpha(lx, ly, 6, 6);
        qube_present_rect(lx, ly, QUBE_LOGO_W, QUBE_LOGO_H);
        if (show_prompt) {
            qube_draw_splash_prompt_fade(4, 4);
            qube_present_rect(0, qube_splash_prompt_y() - 4, QubeFbW, 28);
        }
    }

    if (!QubeMinimalSplash) {
        qube_draw_str_center(QubeFbH - 26, QUBE_BIOS_VERSION_STR, COL_MUTED, COL_BLACK, 1);
        qube_present_rect(0, QubeFbH - 28, QubeFbW, 22);
    }
}

static void
qube_draw_bar(int filled, int is_error)
{
    if (!QubeGfxActive)
        return;
    if (filled < 0) filled = 0;
    if (filled > QUBE_BAR_BLOCKS) filled = QUBE_BAR_BLOCKS;

    int bar_w = 288;
    int bar_h = 12;
    int bar_x = (QubeFbW - bar_w) / 2;
    int bar_y = qube_splash_status_y() + 26;

    qube_draw_pill(bar_x, bar_y, bar_w, bar_h, COL_BAR_EMPTY, COL_BORDER);
    int inner_w = ((bar_w - 4) * filled) / QUBE_BAR_BLOCKS;
    if (inner_w > 0) {
        if (is_error)
            qube_fillrect(bar_x + 2, bar_y + 2, inner_w, bar_h - 4, COL_ERR_RED);
        else
            qube_draw_grad_hline(bar_x + 2, bar_y + 2, inner_w, bar_h - 4, COL_CYAN, COL_LAVENDER);
    }
}

static void
qube_present_status_zone(void)
{
    qube_present_rect(0, qube_splash_status_y() - 4, QubeFbW, 96);
}

static void
qube_clear_status_zone(void)
{
    if (!QubeGfxActive)
        return;
    qube_fillrect(0, qube_splash_status_y() - 4, QubeFbW, 96, COL_BLACK);
}

int
qube_gfx_is_active(void)
{
    return QubeGfxActive;
}

void
qube_boot_stage(const char *msg, int filled_blocks)
{
    if (!QubeGfxActive)
        return;
    qube_clear_status_zone();
    qube_draw_str_center(qube_splash_status_y(), msg, COL_WHITE, COL_BLACK, 1);
    int step;
    int step_ms = QubeFastBar ? 12 : 32;
    for (step = 1; step <= filled_blocks && step <= QUBE_BAR_BLOCKS; step++) {
        qube_draw_bar(step, 0);
        qube_present_status_zone();
        qube_delay_ms(step_ms);
    }
    if (filled_blocks == 0) {
        qube_draw_bar(0, 0);
        qube_present_status_zone();
    }
}

void
qube_boot_progress(int filled_blocks)
{
    if (!QubeGfxActive)
        return;
    qube_draw_bar(filled_blocks, 0);
    qube_present_status_zone();
    qube_delay_ms(QubeFastBar ? 12 : 28);
}

void
qube_boot_error(const char *msg, int filled_blocks)
{
    if (!QubeGfxActive)
        return;
    qube_draw_bar(filled_blocks, 1);
    qube_draw_str_center(qube_splash_status_y() + 48, msg, COL_ERR_RED, COL_BLACK, 1);
    qube_present_status_zone();
    qube_delay_ms(QubeFastBar ? 350 : 750);
}

// A key hint in the same style as the F2 and Esc hints
static int
qube_hint_width(const char *key, const char *text)
{
    return (qube_utf8_len(key) + qube_utf8_len(text)) * 8 + 20;
}

static void
qube_draw_hint(int x, int y, const char *key, const char *text)
{
    qube_draw_pill(x, y - 2, qube_hint_width(key, text), 22,
                   COL_HDR_BG, COL_BORDER);
    qube_draw_str(x + 10, y + 1, key, COL_CYAN, COL_HDR_BG, 1);
    qube_draw_str(x + 10 + qube_utf8_len(key) * 8, y + 1, text,
                  COL_SILVER, COL_HDR_BG, 1);
}

void
qube_boot_noboot(int retry_time_ms, int offer_network)
{
    if (!QubeGfxActive)
        return;
    qube_clear_status_zone();
    qube_draw_str_center(qube_splash_status_y() + 6,
                         T("No bootable device.", "Загрузочное устройство не найдено."),
                         COL_ERR_RED, COL_BLACK, 1);
    if (retry_time_ms == -1) {
        qube_draw_str_center(qube_splash_status_y() + 34,
                             offer_network
                             ? T("Press Ctrl+Alt+Del to Reboot.",
                                 "Нажмите Ctrl+Alt+Del для перезагрузки.")
                             : T("Press Enter to Reboot, or Ctrl+Alt+Del.",
                                 "Нажмите Enter для перезагрузки или Ctrl+Alt+Del."),
                             COL_MUTED, COL_BLACK, 1);
    } else {
        char buf[80];
        snprintf(buf, sizeof(buf),
                 T("Retrying in %d seconds...", "Повтор через %d сек..."),
                 retry_time_ms / 1000);
        qube_draw_str_center(qube_splash_status_y() + 34, buf, COL_SILVER, COL_BLACK, 1);
    }
    if (offer_network) {
        const char *text = T(" iPXE Mode", " Режим iPXE");
        qube_draw_hint((QubeFbW - qube_hint_width("Enter", text)) / 2,
                       qube_splash_status_y() + 64, "Enter", text);
    }
    qube_present_status_zone();
}

int
qube_confirm_network_boot(void)
{
    const char *yes = T(" Yes", " Да");
    const char *no = T(" No", " Нет");
    int w1 = qube_hint_width("Enter", yes);
    int w2 = qube_hint_width("Esc", no);
    int x = (QubeFbW - (w1 + 16 + w2)) / 2;
    int y = qube_splash_status_y();

    qube_clear_status_zone();
    qube_draw_str_center(y + 6,
                         T("Start iPXE network boot?",
                           "Запустить сетевую загрузку iPXE?"),
                         COL_WHITE, COL_BLACK, 1);
    qube_draw_hint(x, y + 38, "Enter", yes);
    qube_draw_hint(x + w1 + 16, y + 38, "Esc", no);
    qube_present_status_zone();

    while (get_keystroke(0) >= 0)
        ;
    for (;;) {
        int ks = get_keystroke(50);
        if (ks == 0x1c)
            return 1;
        if (ks == 0x01)
            return 0;
    }
}

void
qube_network_starting(void)
{
    if (QubeGfxActive && !QubeVirtioGpuActive)
        QubeResumeGfx = 1;
}

// Bring the graphical screen back after a network boot ROM has returned
void
qube_resume_after_network(void)
{
    if (!QubeResumeGfx || QubeGfxActive)
        return;
    QubeResumeGfx = 0;
    // Leave the ROM's messages readable for a moment
    qube_delay_ms(2000);
    struct bregs br;
    memset(&br, 0, sizeof(br));
    br.ax = 0x4f02;
    br.bx = QubeVbeMode | VBE_MODE_LINEAR_FRAME_BUFFER;
    qube_int10(&br);
    if (br.ax != 0x004f)
        return;
    // The back buffer was temporary memory, so draw directly from now on
    QubeBackBuf = 0;
    QubeCursorVisible = 0;
    QubeGfxActive = 1;
    qube_draw_splash_base(0, 0);
}
void
qube_gfx_exit(void)
{
    if (!QubeGfxActive)
        return;
    qube_cursor_hide();
    qube_mouse_stop();
    QubeGfxActive = 0;
    QubeBackBuf = 0;
    if (QubeVirtioGpuActive) {
        vp_reset(&QubeVgpuDev);
        QubeVirtioGpuActive = 0;
        QubeVgpuVq = NULL;
        return;
    }
    struct bregs br;
    memset(&br, 0, sizeof(br));
    br.ax = 0x0003;
    qube_int10(&br);
}

void
qube_boot_finish_and_exit(void)
{
    if (!QubeGfxActive)
        return;
    qube_draw_bar(QUBE_BAR_BLOCKS, 0);
    qube_present_status_zone();
    qube_delay_ms(QubeFastBar ? 25 : 80);
    if (QubeNumLock)
        SET_BDA(kbd_flag0, GET_BDA(kbd_flag0) | KF0_NUMACTIVE);
    else
        SET_BDA(kbd_flag0, GET_BDA(kbd_flag0) & ~KF0_NUMACTIVE);
    qube_gfx_exit();
}

static int
qube_find_vbe_mode(struct vbe_info *vesa_info, struct vbe_mode_info *mode_info,
                   int width, int height, int bpp_req)
{
    u16 *modes = SEGOFF_TO_FLATPTR(vesa_info->video_mode);
    for (;; modes++) {
        u16 mode = *modes;
        if (mode == 0xffff)
            return -1;
        struct bregs br;
        memset(&br, 0, sizeof(br));
        br.ax = 0x4f01;
        br.cx = mode;
        br.di = FLATPTR_TO_OFFSET(mode_info);
        br.es = FLATPTR_TO_SEG(mode_info);
        qube_int10(&br);
        if (br.ax != 0x004f)
            continue;
        if (!(mode_info->mode_attributes & 0x80))
            continue;
        if (!mode_info->phys_base)
            continue;
        if (mode_info->xres != width || mode_info->yres != height)
            continue;
        if (mode_info->bits_per_pixel != bpp_req)
            continue;
        if (bpp_req == 16 && mode_info->green_size == 5)
            continue;
        return mode;
    }
}

static int
qube_gfx_init(void)
{
    if (QubeGfxActive)
        return 1;
    if (QubePreferVirtio && qube_virtio_gpu_init())
        return 1;
    struct vbe_info *vesa_info = malloc_tmplow(sizeof(*vesa_info));
    struct vbe_mode_info *mode_info = malloc_tmplow(sizeof(*mode_info));
    if (!vesa_info || !mode_info) {
        free(vesa_info);
        free(mode_info);
        return 0;
    }

    memset(vesa_info, 0, sizeof(*vesa_info));
    vesa_info->signature = VBE2_SIGNATURE;
    struct bregs br;
    memset(&br, 0, sizeof(br));
    br.ax = 0x4f00;
    br.di = FLATPTR_TO_OFFSET(vesa_info);
    br.es = FLATPTR_TO_SEG(vesa_info);
    qube_int10(&br);
    if (br.ax != 0x004f || vesa_info->signature != VESA_SIGNATURE) {
        free(vesa_info);
        free(mode_info);
        return qube_virtio_gpu_init();
    }

    static const u16 req_w[] = { 800, 1024, 640 };
    static const u16 req_h[] = { 600, 768,  480 };
    static const u8  req_b[] = { 32,  24,   16 };
    int videomode = -1;
    int r, b;
    for (r = 0; r < 3 && videomode < 0; r++) {
        for (b = 0; b < 3 && videomode < 0; b++) {
            videomode = qube_find_vbe_mode(vesa_info, mode_info,
                                           req_w[r], req_h[r], req_b[b]);
        }
    }

    if (videomode < 0) {
        free(vesa_info);
        free(mode_info);
        return qube_virtio_gpu_init();
    }

    memset(&br, 0, sizeof(br));
    br.ax = 0x4f02;
    br.bx = videomode | VBE_MODE_LINEAR_FRAME_BUFFER;
    qube_int10(&br);
    if (br.ax != 0x004f) {
        free(vesa_info);
        free(mode_info);
        return 0;
    }

    QubeVbeMode = videomode;
    QubeFbAddr = mode_info->phys_base;
    QubeFbW = mode_info->xres;
    QubeFbH = mode_info->yres;
    QubeFbPitch = mode_info->bytes_per_scanline;
    QubeFbBpp = mode_info->bits_per_pixel;
    void *bb = malloc_tmphigh((u32)QubeFbH * QubeFbPitch);
    QubeBackBuf = bb ? (u32)bb : 0;
    QubeCursorVisible = 0;
    QubeGfxActive = 1;

    free(vesa_info);
    free(mode_info);
    return 1;
}

static u8
qube_retry_to_code(int ms)
{
    if (ms == -1) return 0;
    if (ms <= 5000) return 1;
    if (ms <= 15000) return 2;
    return 3;
}

static int
qube_code_to_retry(u8 code)
{
    if (code == 0) return -1;
    if (code == 1) return 5000;
    if (code == 2) return 15000;
    return 60000;
}

static void
qube_save_cmos(int retry_time, int check_floppy_sig)
{
    u8 flags = 0;
    if (QubeQuietBoot) flags |= (1 << 0);
    if (QubeFastBar)   flags |= (1 << 1);
    if (QubeLang)      flags |= (1 << 2);
    if (check_floppy_sig) flags |= (1 << 3);
    if (QubeUsbFirst)  flags |= (1 << 4);
    if (QubeNumLock)   flags |= (1 << 5);
    if (QubeMinimalSplash) flags |= (1 << 6);
    u8 to_sec = (u8)(QubeMenuTimeoutMs / 1000);
    if (to_sec < 1 || to_sec > 15) to_sec = 2;
    u8 rcode = qube_retry_to_code(retry_time);
    u8 extra = (QubeMouseSens & 0x03)
             | (QubeBootBeep ? (1 << 2) : 0)
             | (QubePreferVirtio ? (1 << 3) : 0)
             | (QubeKbdFast ? (1 << 4) : 0)
             | (QubeUsbMousePoll ? (1 << 5) : 0);
    u8 csum = (QUBE_CMOS_SIG ^ flags ^ to_sec ^ rcode ^ extra) & 0xff;
    rtc_write(CMOS_QUBE_MAGIC, QUBE_CMOS_SIG);
    rtc_write(CMOS_QUBE_FLAGS, flags);
    rtc_write(CMOS_QUBE_TIMEOUT, to_sec);
    rtc_write(CMOS_QUBE_RETRY, rcode);
    rtc_write(CMOS_QUBE_EXTRA, extra);
    rtc_write(CMOS_QUBE_CSUM, csum);
}

static void
qube_load_cmos(int *retry_time, int *check_floppy_sig)
{
    u8 sig = rtc_read(CMOS_QUBE_MAGIC);
    if (sig != QUBE_CMOS_SIG)
        return;
    u8 flags = rtc_read(CMOS_QUBE_FLAGS);
    u8 to_sec = rtc_read(CMOS_QUBE_TIMEOUT);
    u8 rcode = rtc_read(CMOS_QUBE_RETRY);
    u8 extra = rtc_read(CMOS_QUBE_EXTRA);
    u8 csum = rtc_read(CMOS_QUBE_CSUM);
    if (((QUBE_CMOS_SIG ^ flags ^ to_sec ^ rcode ^ extra) & 0xff) != csum)
        return;
    QubeQuietBoot = (flags & (1 << 0)) ? 1 : 0;
    QubeFastBar   = (flags & (1 << 1)) ? 1 : 0;
    QubeLang      = (flags & (1 << 2)) ? 1 : 0;
    *check_floppy_sig = (flags & (1 << 3)) ? 1 : 0;
    QubeUsbFirst  = (flags & (1 << 4)) ? 1 : 0;
    QubeNumLock   = (flags & (1 << 5)) ? 1 : 0;
    QubeMinimalSplash = (flags & (1 << 6)) ? 1 : 0;
    QubeMouseSens = (extra & 0x03);
    if (QubeMouseSens < 1 || QubeMouseSens > 3)
        QubeMouseSens = 2;
    QubeBootBeep = (extra & (1 << 2)) ? 1 : 0;
    QubePreferVirtio = (extra & (1 << 3)) ? 1 : 0;
    QubeKbdFast = (extra & (1 << 4)) ? 1 : 0;
    QubeUsbMousePoll = (extra & (1 << 5)) ? 1 : 0;
    qube_mouse_set_speed(QubeMouseSens);
    if (to_sec >= 1 && to_sec <= 15)
        QubeMenuTimeoutMs = (u16)to_sec * 1000;
    *retry_time = qube_code_to_retry(rcode);
}

static u8
qube_rtc_val(u8 reg, int is_bin)
{
    u8 v = rtc_read(reg);
    if (is_bin)
        return v;
    return ((v >> 4) * 10) + (v & 0x0f);
}

static void
qube_rtc_write_val(u8 reg, u8 val, int is_bin)
{
    u8 v = is_bin ? val : (((val / 10) << 4) | (val % 10));
    rtc_write(reg, v);
}

static void
qube_adj_time(int d_hr, int d_min)
{
    int is_bin = (rtc_read(CMOS_STATUS_B) & 0x04) ? 1 : 0;
    int hr = qube_rtc_val(CMOS_RTC_HOURS, is_bin);
    int mn = qube_rtc_val(CMOS_RTC_MINUTES, is_bin);
    hr = (hr + d_hr + 24) % 24;
    mn = (mn + d_min + 60) % 60;
    qube_rtc_write_val(CMOS_RTC_HOURS, (u8)hr, is_bin);
    qube_rtc_write_val(CMOS_RTC_MINUTES, (u8)mn, is_bin);
    qube_rtc_write_val(CMOS_RTC_SECONDS, 0, is_bin);
}

static void
qube_adj_date(int d_day, int d_mon)
{
    int is_bin = (rtc_read(CMOS_STATUS_B) & 0x04) ? 1 : 0;
    int day = qube_rtc_val(CMOS_RTC_DAY_MONTH, is_bin);
    int mon = qube_rtc_val(CMOS_RTC_MONTH, is_bin);
    day = ((day - 1 + d_day + 31) % 31) + 1;
    mon = ((mon - 1 + d_mon + 12) % 12) + 1;
    qube_rtc_write_val(CMOS_RTC_DAY_MONTH, (u8)day, is_bin);
    qube_rtc_write_val(CMOS_RTC_MONTH, (u8)mon, is_bin);
}


static void
qube_format_datetime(char *date_buf, char *time_buf)
{
    int is_bin = (rtc_read(CMOS_STATUS_B) & 0x04) ? 1 : 0;
    u8 sec = qube_rtc_val(CMOS_RTC_SECONDS, is_bin);
    u8 min = qube_rtc_val(CMOS_RTC_MINUTES, is_bin);
    u8 hr  = qube_rtc_val(CMOS_RTC_HOURS, is_bin);
    u8 day = qube_rtc_val(CMOS_RTC_DAY_MONTH, is_bin);
    u8 mon = qube_rtc_val(CMOS_RTC_MONTH, is_bin);
    u8 yr  = qube_rtc_val(CMOS_RTC_YEAR, is_bin);
    u8 cen = qube_rtc_val(CMOS_CENTURY, is_bin);
    if (cen < 19 || cen > 21)
        cen = 20;
    if (date_buf) {
        date_buf[0] = '0' + (cen / 10) % 10; date_buf[1] = '0' + (cen % 10);
        date_buf[2] = '0' + (yr / 10) % 10;  date_buf[3] = '0' + (yr % 10);
        date_buf[4] = '-';
        date_buf[5] = '0' + (mon / 10) % 10; date_buf[6] = '0' + (mon % 10);
        date_buf[7] = '-';
        date_buf[8] = '0' + (day / 10) % 10; date_buf[9] = '0' + (day % 10);
        date_buf[10] = '\0';
    }
    if (time_buf) {
        time_buf[0] = '0' + (hr / 10) % 10;  time_buf[1] = '0' + (hr % 10);
        time_buf[2] = ':';
        time_buf[3] = '0' + (min / 10) % 10; time_buf[4] = '0' + (min % 10);
        time_buf[5] = ':';
        time_buf[6] = '0' + (sec / 10) % 10; time_buf[7] = '0' + (sec % 10);
        time_buf[8] = '\0';
    }
}

static void
qube_get_cpu_brand(char *out, int maxlen)
{
    u32 max_ext = 0, ebx, ecx, edx;
    __cpuid(0x80000000, &max_ext, &ebx, &ecx, &edx);
    if (max_ext >= 0x80000004 && maxlen >= 49) {
        u32 *p = (u32 *)out;
        __cpuid(0x80000002, &p[0], &p[1], &p[2], &p[3]);
        __cpuid(0x80000003, &p[4], &p[5], &p[6], &p[7]);
        __cpuid(0x80000004, &p[8], &p[9], &p[10], &p[11]);
        out[48] = '\0';
        int i = 0;
        while (out[i] == ' ') i++;
        if (i > 0) {
            int j = 0;
            while (out[i]) out[j++] = out[i++];
            out[j] = '\0';
        }
        if (out[0])
            return;
    }
    u32 eax;
    __cpuid(0, &eax, &ebx, &ecx, &edx);
    u32 v[4] = { ebx, edx, ecx, 0 };
    strtcpy(out, (const char *)v, maxlen);
}

static void
qube_get_cpu_features(char *out, int maxlen)
{
    u32 eax = 0, ebx = 0, ecx = 0, edx = 0;
    u32 e_eax = 0, e_ebx = 0, e_ecx = 0, e_edx = 0;
    __cpuid(1, &eax, &ebx, &ecx, &edx);
    __cpuid(0x80000001, &e_eax, &e_ebx, &e_ecx, &e_edx);
    snprintf(out, maxlen, "%s%s%s%s%s%s",
             (e_edx & (1 << 29)) ? "x64 " : "x86 ",
             (edx & (1 << 26)) ? "SSE2 " : "",
             (ecx & (1 << 28)) ? "AVX " : "",
             (ecx & (1 << 25)) ? "AES " : "",
             (ecx & (1 << 5))  ? "VMX " : "",
             (edx & (1 << 9))  ? "APIC" : "");
}

struct qube_hw_summary {
    char chipset[40];
    char gpu[40];
    char nic[40];
    char audio[40];
    char storage[48];
    char usb[40];
    int pci_count;
};

static const char *
qube_pci_name(struct pci_device *p)
{
    if (p->vendor == 0x8086 && p->device == 0x1237) return "Intel i440FX Host";
    if (p->vendor == 0x8086 && p->device == 0x29c0) return "Intel Q35 Host";
    if (p->vendor == 0x8086 && p->device == 0x7000) return "PIIX3 ISA Bridge";
    if (p->vendor == 0x8086 && p->device == 0x7010) return "PIIX3 IDE Controller";
    if (p->vendor == 0x8086 && p->device == 0x7113) return "PIIX4 ACPI PM";
    if (p->vendor == 0x8086 && p->device == 0x2918) return "ICH9 LPC Bridge";
    if (p->vendor == 0x8086 && p->device == 0x2922) return "ICH9 AHCI SATA";
    if (p->vendor == 0x8086 && p->device == 0x2930) return "ICH9 SMBus";
    if (p->vendor == 0x8086 && p->device == 0x100e) return "Intel e1000 NIC";
    if (p->vendor == 0x8086 && p->device == 0x10d3) return "Intel e1000e NIC";
    if (p->vendor == 0x8086 && p->device == 0x2415) return "Intel AC97 Audio";
    if (p->vendor == 0x8086 && (p->device == 0x2668 || p->device == 0x293e)) return "Intel HD Audio";
    if (p->vendor == 0x1234 && p->device == 0x1111) return "QEMU Standard VGA";
    if (p->vendor == 0x1b36 && p->device == 0x0100) return "QEMU QXL GPU";
    if (p->vendor == 0x15ad && p->device == 0x0405) return "VMware SVGA II";
    if (p->vendor == 0x1013 && p->device == 0x00b8) return "Cirrus CLGD 5446";
    if (p->vendor == 0x10ec && p->device == 0x8139) return "Realtek RTL8139";
    if (p->vendor == 0x1000 && p->device == 0x0012) return "LSI53c895a SCSI";
    if (p->vendor == 0x1af4 && p->device == 0x1000) return "VirtIO Network";
    if (p->vendor == 0x1af4 && p->device == 0x1001) return "VirtIO Block";
    if (p->vendor == 0x1af4 && p->device == 0x1002) return "VirtIO Balloon";
    if (p->vendor == 0x1af4 && p->device == 0x1003) return "VirtIO Console";
    if (p->vendor == 0x1af4 && p->device == 0x1004) return "VirtIO SCSI";
    if (p->vendor == 0x1af4 && p->device == 0x1005) return "VirtIO RNG";
    if (p->vendor == 0x1af4 && p->device == 0x1050) return "VirtIO GPU";
    if (p->vendor == 0x1b36 && p->device == 0x000d) return "QEMU xHCI USB 3.0";
    if (p->vendor == 0x1b36 && p->device == 0x0010) return "QEMU NVMe SSD";
    if ((p->class >> 8) == 0x0c && (p->class & 0xff) == 0x03) {
        if (p->prog_if == 0x30) return "USB xHCI (3.0)";
        if (p->prog_if == 0x20) return "USB EHCI (2.0)";
        if (p->prog_if == 0x10) return "USB OHCI (1.1)";
        return "USB UHCI (1.1)";
    }
    if ((p->class >> 8) == 0x01 && (p->class & 0xff) == 0x08) return "NVMe Controller";
    if ((p->class >> 8) == 0x01 && (p->class & 0xff) == 0x06) return "AHCI SATA";
    if ((p->class >> 8) == 0x01 && (p->class & 0xff) == 0x01) return "IDE Controller";
    if ((p->class >> 8) == 0x02) return "Network Controller";
    if ((p->class >> 8) == 0x03) return "Display Adapter";
    if ((p->class >> 8) == 0x04) return "Audio Device";
    if ((p->class >> 8) == 0x06) return "PCI Bridge";
    if ((p->class >> 8) == 0x08 && (p->class & 0xff) == 0x05) return "SD Host Controller";
    return "PCI Device";
}

static void
qube_scan_hw(struct qube_hw_summary *hw)
{
    strtcpy(hw->chipset, "QEMU Standard PC", sizeof(hw->chipset));
    strtcpy(hw->gpu, "VBE / VGA", sizeof(hw->gpu));
    strtcpy(hw->nic, T("Not Present", "Отсутствует"), sizeof(hw->nic));
    strtcpy(hw->audio, T("Not Present", "Отсутствует"), sizeof(hw->audio));
    hw->storage[0] = '\0';
    hw->usb[0] = '\0';
    hw->pci_count = 0;

    int has_ide = 0, has_ahci = 0, has_nvme = 0, has_vblk = 0, has_scsi = 0;
    int has_uhci = 0, has_ohci = 0, has_ehci = 0, has_xhci = 0;

    struct pci_device *pci;
    foreachpci(pci) {
        hw->pci_count++;
        u8 base_cls = pci->class >> 8;
        u8 sub_cls = pci->class & 0xff;
        if (pci->bdf == 0x0000) {
            if (pci->vendor == 0x8086 && pci->device == 0x1237)
                strtcpy(hw->chipset, "Intel i440FX (PC)", sizeof(hw->chipset));
            else if (pci->vendor == 0x8086 && pci->device == 0x29c0)
                strtcpy(hw->chipset, "Intel Q35 (ICH9)", sizeof(hw->chipset));
        } else if (base_cls == 0x03) {
            strtcpy(hw->gpu, qube_pci_name(pci), sizeof(hw->gpu));
        } else if (base_cls == 0x02) {
            strtcpy(hw->nic, qube_pci_name(pci), sizeof(hw->nic));
        } else if (base_cls == 0x04) {
            strtcpy(hw->audio, qube_pci_name(pci), sizeof(hw->audio));
        } else if (base_cls == 0x01) {
            if (pci->vendor == 0x1af4 && pci->device == 0x1001) has_vblk = 1;
            else if (pci->vendor == 0x1af4 && pci->device == 0x1004) has_scsi = 1;
            else if (sub_cls == 0x08) has_nvme = 1;
            else if (sub_cls == 0x06) has_ahci = 1;
            else if (sub_cls == 0x01) has_ide = 1;
            else has_scsi = 1;
        } else if (base_cls == 0x0c && sub_cls == 0x03) {
            if (pci->prog_if == 0x30) has_xhci++;
            else if (pci->prog_if == 0x20) has_ehci++;
            else if (pci->prog_if == 0x10) has_ohci++;
            else has_uhci++;
        }
    }

    snprintf(hw->storage, sizeof(hw->storage), "%s%s%s%s%s",
             has_nvme ? "NVMe " : "",
             has_ahci ? "AHCI " : "",
             has_vblk ? "VirtIO " : "",
             has_scsi ? "SCSI " : "",
             has_ide  ? "IDE" : "");
    if (!hw->storage[0])
        strtcpy(hw->storage, T("None", "Нет"), sizeof(hw->storage));

    snprintf(hw->usb, sizeof(hw->usb), "%s%s%s%s",
             has_xhci ? "xHCI " : "",
             has_ehci ? "EHCI " : "",
             has_uhci ? "UHCI " : "",
             has_ohci ? "OHCI" : "");
    if (!hw->usb[0])
        strtcpy(hw->usb, T("None", "Нет"), sizeof(hw->usb));
}

static const char *
qube_type_tag(struct qube_boot_item *it)
{
    if (it->is_usb)
        return "[USB]";
    switch (it->type) {
    case QUBE_IPL_HARDDISK: return "[HDD]";
    case QUBE_IPL_CDROM:    return "[CD ]";
    case QUBE_IPL_FLOPPY:   return "[FDD]";
    case QUBE_IPL_CBFS:     return "[CBF]";
    case QUBE_IPL_BEV:      return "[ROM]";
    case QUBE_IPL_BCV:      return "[BCV]";
    default:                return "[DEV]";
    }
}

static void
qube_poll_mouse_hw(void)
{
    u8 param[4];
    ps2_mouse_command(PSMOUSE_CMD_RESET_BAT, param);
    ps2_mouse_command(PSMOUSE_CMD_ENABLE, NULL);
    if (QubeUsbMousePoll) usb_mouse_command(PSMOUSE_CMD_ENABLE, NULL);
}


static void
qube_draw_boot_menu(struct qube_boot_item *items, int count, int sel, int has_tpm,
                    int mx, int my, int list_only)
{
    int total = count + (has_tpm ? 1 : 0);
    int win_w = QubeFbW >= 740 ? 600 : (QubeFbW - 40);
    int row_h = 32;
    int row_gap = 6;
    int row_step = row_h + row_gap;
    int win_h = 128 + (total > 0 ? total : 1) * row_step + 44;
    if (win_h > QubeFbH - 44)
        win_h = QubeFbH - 44;
    int wx = (QubeFbW - win_w) / 2;
    int wy = (QubeFbH - win_h) / 2;
    int list_y = wy + 78;
    int max_desc = (win_w - 156) / 8;

    qube_cursor_hide();

    if (!list_only) {
        qube_fillrect(0, 0, QubeFbW, QubeFbH, COL_BG_DARK);
        qube_fillrect(wx, wy, win_w, win_h, COL_PANEL_BG);
        qube_draw_border(wx, wy, win_w, win_h, COL_BORDER);
        qube_draw_grad_hline(wx + 1, wy + 1, win_w - 2, 3, COL_CYAN, COL_LAVENDER);

        qube_draw_str(wx + 22, wy + 16,
                      T("QubeVM Boot Manager", "Менеджер загрузки QubeVM"),
                      COL_WHITE, COL_PANEL_BG, 1);
        qube_draw_str(wx + 22, wy + 38,
                      T("Choose a volume or device to boot", "Выберите том или устройство для запуска"),
                      COL_MUTED, COL_PANEL_BG, 1);

        qube_draw_pill(wx + win_w - 176, wy + 16, 76, 22, COL_CARD_BG, COL_BORDER);
        qube_draw_str(wx + win_w - 166, wy + 19, "F2 BIOS", COL_CYAN, COL_CARD_BG, 1);
        qube_draw_pill(wx + win_w - 92, wy + 16, 72, 22, COL_CARD_BG, COL_BORDER);
        qube_draw_str(wx + win_w - 82, wy + 19, "Esc", COL_SILVER, COL_CARD_BG, 1);

        qube_fillrect(wx + 16, wy + 64, win_w - 32, 1, COL_BORDER);

        qube_fillrect(wx + 1, wy + win_h - 36, win_w - 2, 35, COL_FOOTER_BG);
        qube_fillrect(wx + 1, wy + win_h - 37, win_w - 2, 1, COL_BORDER);
        qube_draw_str(wx + 20, wy + win_h - 25,
                      T("[Up/Dn/Mouse] Select   [Enter/Click] Boot   [1-9] Quick Boot",
                        "[Стрелки/Мышь] Выбор   [Enter/Клик] Запуск   [1-9] Быстрый старт"),
                      COL_MUTED, COL_FOOTER_BG, 1);
    }

    if (total == 0) {
        qube_draw_str(wx + 24, list_y + 8,
                      T("No bootable devices detected.", "Загрузочные устройства не найдены."),
                      COL_ERR_RED, COL_PANEL_BG, 1);
    } else {
        int i;
        for (i = 0; i < total; i++) {
            int ry = list_y + i * row_step;
            if (ry + row_h > wy + win_h - 46)
                break;
            int is_sel = (i == sel);
            u32 row_bg = is_sel ? COL_SEL_BG : COL_CARD_BG;
            u32 row_bd = is_sel ? COL_CYAN : COL_BORDER;
            qube_draw_pill(wx + 18, ry, win_w - 36, row_h, row_bg, row_bd);
            if (is_sel)
                qube_fillrect(wx + 18, ry + 4, 4, row_h - 8, COL_CYAN);

            if (i < count) {
                char num[4];
                num[0] = (i < 9) ? ('1' + i) : ('a' + i - 9);
                num[1] = '.';
                num[2] = '\0';
                u32 tag_col = items[i].is_usb ? COL_OK_GREEN : (is_sel ? COL_CYAN : COL_LAVENDER);
                qube_draw_str(wx + 32, ry + 8, num, is_sel ? COL_CYAN : COL_MUTED, row_bg, 1);
                qube_draw_str(wx + 56, ry + 8, qube_type_tag(&items[i]), tag_col, row_bg, 1);
                qube_draw_str_n(wx + 108, ry + 8, items[i].desc, max_desc,
                                is_sel ? COL_WHITE : COL_SILVER, row_bg, 1);
            } else {
                qube_draw_str(wx + 32, ry + 8, "T.", is_sel ? COL_CYAN : COL_MUTED, row_bg, 1);
                qube_draw_str(wx + 56, ry + 8, "[TPM]", COL_WARN_AMBER, row_bg, 1);
                qube_draw_str(wx + 108, ry + 8, T("TPM Configuration", "Настройка TPM"),
                              is_sel ? COL_WHITE : COL_SILVER, row_bg, 1);
            }
        }
    }

    if (list_only)
        qube_present_rect(wx + 18, list_y, win_w - 36, total * row_step);
    else
        qube_present();

    qube_cursor_show(mx, my);
}

static int qube_run_bios_utility(int *boot_retry_time, int *check_floppy_sig);

static int
qube_run_boot_menu(int *boot_retry_time, int *check_floppy_sig)
{
    struct qube_boot_item items[QUBE_MAX_BOOT_ITEMS];
    wait_threads();
    int count = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
    int has_tpm = tpm_can_show_menu() ? 1 : 0;
    int total = count + has_tpm;
    int sel = 0;

    while (get_keystroke(0) >= 0)
        ;

    qube_mouse_start(QubeFbW, QubeFbH);
    qube_poll_mouse_hw();

    int mx = QubeFbW / 2, my = QubeFbH / 2, mbtn = 0, prev_btn = 0, mdirty = 0;
    int old_mx = mx, old_my = my;
    qube_mouse_state(&mx, &my, &mbtn, &mdirty);
    qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
    int esc_accepted_time = irqtimer_calc(1500);

    for (;;) {
        int ks = get_keystroke_full(0);
        old_mx = mx;
        old_my = my;
        qube_mouse_state(&mx, &my, &mbtn, &mdirty);

        int win_w = QubeFbW >= 740 ? 600 : (QubeFbW - 40);
        int row_step = 38;
        int win_h = 128 + (total > 0 ? total : 1) * row_step + 44;
        if (win_h > QubeFbH - 44) win_h = QubeFbH - 44;
        int wx = (QubeFbW - win_w) / 2;
        int wy = (QubeFbH - win_h) / 2;
        int list_y = wy + 78;

        int clicked = (mbtn & 1) && !(prev_btn & 1);
        prev_btn = mbtn;

        if (clicked) {
            if (my >= wy + 16 && my < wy + 38) {
                if (mx >= wx + win_w - 176 && mx < wx + win_w - 100) {
                    qube_run_bios_utility(boot_retry_time, check_floppy_sig);
                    count = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
                    total = count + has_tpm;
                    if (sel >= total) sel = total > 0 ? total - 1 : 0;
                    qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
                    continue;
                }
                if (mx >= wx + win_w - 92 && mx < wx + win_w - 20)
                    return 0;
            }
            if (mx >= wx + 18 && mx < wx + win_w - 18 && total > 0) {
                int row = (my - list_y) / row_step;
                if (my >= list_y && row >= 0 && row < total && (my - list_y) % row_step < 32) {
                    if (sel == row) {
                        if (sel < count) {
                            qube_promote_boot_item(items[sel].handle);
                            return 1;
                        } else if (has_tpm) {
                            qube_gfx_exit();
                            tpm_menu();
                            qube_gfx_init();
                            qube_mouse_start(QubeFbW, QubeFbH);
                            qube_poll_mouse_hw();
                            qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
                            continue;
                        }
                    } else {
                        sel = row;
                        qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 1);
                        continue;
                    }
                }
            }
        }

        if (ks < 0) {
            if (mdirty) {
                int new_sel = sel;
                if (mx >= wx + 18 && mx < wx + win_w - 18 && total > 0) {
                    int row = (my - list_y) / row_step;
                    if (my >= list_y && row >= 0 && row < total && (my - list_y) % row_step < 32)
                        new_sel = row;
                }
                if (new_sel != sel) {
                    sel = new_sel;
                    qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 1);
                } else if (old_mx != mx || old_my != my) {
                    qube_cursor_hide();
                    qube_cursor_show(mx, my);
                }
            } else {
                yield_toirq();
            }
            continue;
        }

        if (ks == 0x011b && !irqtimer_check(esc_accepted_time))
            continue;

        int sc = ks >> 8;
        int ch = ks & 0xff;

        if (sc == 0x01)
            return 0;
        if (sc == 0x3c) {
            qube_run_bios_utility(boot_retry_time, check_floppy_sig);
            count = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
            total = count + has_tpm;
            if (sel >= total)
                sel = total > 0 ? total - 1 : 0;
            qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
            continue;
        }
        if (sc == 0x48 && total > 0) {
            sel = (sel > 0) ? sel - 1 : total - 1;
            qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 1);
            continue;
        }
        if (sc == 0x50 && total > 0) {
            sel = (sel + 1 < total) ? sel + 1 : 0;
            qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 1);
            continue;
        }
        if ((sc == 0x1c || ch == '\r') && total > 0) {
            if (sel < count) {
                qube_promote_boot_item(items[sel].handle);
                return 1;
            } else if (has_tpm) {
                qube_gfx_exit();
                tpm_menu();
                qube_gfx_init();
                qube_mouse_start(QubeFbW, QubeFbH);
                qube_poll_mouse_hw();
                qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
                continue;
            }
        }
        if (has_tpm && (ch == 't' || ch == 'T')) {
            qube_gfx_exit();
            tpm_menu();
            qube_gfx_init();
            qube_mouse_start(QubeFbW, QubeFbH);
            qube_poll_mouse_hw();
            qube_draw_boot_menu(items, count, sel, has_tpm, mx, my, 0);
            continue;
        }
        if (ch >= '1' && ch <= '9') {
            int idx = ch - '1';
            if (idx < count) {
                qube_promote_boot_item(items[idx].handle);
                return 1;
            }
        }
    }
}

static const char *
qube_retry_label(int ms)
{
    if (ms == -1) return T("[Halt]", "[Стоп]");
    if (ms <= 5000) return T("[Reboot 5s]", "[Перезагр. 5с]");
    if (ms <= 15000) return T("[Reboot 15s]", "[Перезагр. 15с]");
    return T("[Reboot 60s]", "[Перезагр. 60с]");
}

static const char *
qube_sens_label(u8 s)
{
    if (s == 1) return T("[Slow]", "[Низкая]");
    if (s == 3) return T("[Fast]", "[Высокая]");
    return T("[Normal]", "[Обычная]");
}

static int
qube_tab_max_sel(int tab, int item_cnt)
{
    if (tab == 0) return 2;
    if (tab == 1) return 1;
    if (tab == 2) return 7 + (item_cnt > 4 ? 4 : item_cnt) - 1;
    if (tab == 3) return 6;
    return 4;
}

static void
qube_draw_kv_row(int x, int y, int w, const char *key, const char *val,
                 int selected, u32 val_col)
{
    u32 bg = selected ? COL_SEL_BG : COL_PANEL_BG;
    if (selected)
        qube_draw_pill(x, y, w, 24, bg, COL_CYAN);
    else
        qube_fillrect(x, y, w, 24, bg);
    if (selected)
        qube_fillrect(x, y + 4, 4, 16, COL_CYAN);
    qube_draw_str(x + 12, y + 4, key, selected ? COL_WHITE : COL_SILVER, bg, 1);
    int vlen = qube_utf8_len(val) * 8;
    int vx = x + w - vlen - 12;
    if (vx < x + 170) vx = x + 170;
    int max_vc = (x + w - 10 - vx) / 8;
    if (max_vc > 0)
        qube_draw_str_n(vx, y + 4, val, max_vc, val_col, bg, 1);
}

static void
qube_draw_toggle_row(int x, int y, int w, const char *key, int on, int selected)
{
    u32 bg = selected ? COL_SEL_BG : COL_PANEL_BG;
    if (selected)
        qube_draw_pill(x, y, w, 24, bg, COL_CYAN);
    else
        qube_fillrect(x, y, w, 24, bg);
    if (selected)
        qube_fillrect(x, y + 4, 4, 16, COL_CYAN);
    qube_draw_str(x + 12, y + 4, key, selected ? COL_WHITE : COL_SILVER, bg, 1);

    int pw = 56;
    int px = x + w - pw - 10;
    u32 pbg = on ? 0x10332A : 0x2A1822;
    u32 pbd = on ? COL_OK_GREEN : COL_BORDER;
    u32 ptx = on ? COL_OK_GREEN : COL_ERR_RED;
    const char *lbl = on ? T(" ON ", " ВКЛ") : T(" OFF", "ВЫКЛ");
    qube_draw_pill(px, y + 2, pw, 20, pbg, pbd);
    qube_draw_str(px + 12, y + 4, lbl, ptx, pbg, 1);
}

static void
qube_draw_wrapped_help(int x, int y, int w, const char *text)
{
    int chars_per_line = w / 8;
    if (chars_per_line < 12) chars_per_line = 12;
    char line[96];
    const char *p = text;
    int cy = y;
    while (*p && cy < QubeFbH - 70) {
        int len = 0;
        int last_space = -1;
        const char *q = p;
        const char *last_space_p = NULL;
        while (*q && len < chars_per_line) {
            if (*q == ' ') {
                last_space = len;
                last_space_p = q;
            }
            if ((*q & 0xC0) != 0x80)
                len++;
            q++;
        }
        const char *end_p = q;
        if (*q && last_space > 0)
            end_p = last_space_p;
        int bytes = end_p - p;
        if (bytes >= (int)sizeof(line))
            bytes = sizeof(line) - 1;
        memcpy(line, p, bytes);
        line[bytes] = '\0';
        qube_draw_str(x, cy, line, COL_SILVER, COL_HELP_BG, 1);
        cy += 18;
        p = end_p;
        while (*p == ' ')
            p++;
    }
}

#define REDRAW_FULL  0
#define REDRAW_BODY  1
#define REDRAW_CLOCK 2

#define QUBE_HDR_H   42
#define QUBE_FTR_H   38
#define QUBE_NAV_W   168

static void
qube_draw_bios_utility(int tab, int sel, struct qube_boot_item *items, int item_cnt,
                       struct qube_hw_summary *hw, int pci_scroll,
                       int retry_time, int check_floppy, const char *status_msg,
                       int mx, int my, int mode)
{
    int pad = 12;
    int body_y = QUBE_HDR_H + pad;
    int body_h = QubeFbH - body_y - QUBE_FTR_H - pad;
    int nav_x = pad;
    int main_x = nav_x + QUBE_NAV_W + pad;
    int avail_w = QubeFbW - main_x - pad;
    int center_w = avail_w * 68 / 100;
    int help_x = main_x + center_w + pad;
    int help_w = QubeFbW - help_x - pad;
    int lx = main_x + 12;
    int lw = center_w - 24;

    char date_buf[16], time_buf[16];
    qube_format_datetime(date_buf, time_buf);
    char hdr_r[64];
    snprintf(hdr_r, sizeof(hdr_r), "%s  %s", date_buf, time_buf);

    qube_cursor_hide();

    if (mode == REDRAW_CLOCK) {
        int hx = QubeFbW - 340;
        if (hx < 300) hx = 300;
        qube_fillrect(hx, 8, QubeFbW - hx - pad, 26, COL_HDR_BG);
        qube_draw_str(QubeFbW - qube_utf8_len(hdr_r) * 8 - pad, 13, hdr_r, COL_CYAN, COL_HDR_BG, 1);
        qube_present_rect(hx, 8, QubeFbW - hx - pad, 26);
        if (tab == 0) {
            int ty = body_y + 44 + 27;
            qube_draw_kv_row(lx, ty, lw, T("System Time (+1h / +/- min)", "Время (+1ч / +/- мин)"),
                             time_buf, sel == 1, COL_CYAN);
            qube_present_rect(lx, ty, lw, 24);
        }
        qube_cursor_show(mx, my);
        return;
    }

    if (mode == REDRAW_FULL) {
        const char *tabs[5];
        tabs[0] = T("Main", "Главная");
        tabs[1] = T("Devices", "Устройства");
        tabs[2] = T("Boot", "Загрузка");
        tabs[3] = T("Advanced", "Доп. опции");
        tabs[4] = T("Save & Exit", "Выход");

        qube_fillrect(0, 0, QubeFbW, QubeFbH, COL_BG_DARK);

        qube_fillrect(0, 0, QubeFbW, QUBE_HDR_H, COL_HDR_BG);
        qube_draw_grad_hline(0, QUBE_HDR_H - 2, QubeFbW, 2, COL_CYAN, COL_LAVENDER);
        qube_draw_str(pad + 4, 13,
                      QUBE_BIOS_VERSION_STR,
                      COL_WHITE, COL_HDR_BG, 1);
        qube_draw_str(QubeFbW - qube_utf8_len(hdr_r) * 8 - pad, 13, hdr_r, COL_CYAN, COL_HDR_BG, 1);

        qube_fillrect(nav_x, body_y, QUBE_NAV_W, body_h, COL_HDR_BG);
        qube_draw_border(nav_x, body_y, QUBE_NAV_W, body_h, COL_BORDER);
        qube_draw_str(nav_x + 14, body_y + 14,
                      T("SECTIONS", "РАЗДЕЛЫ"), COL_MUTED, COL_HDR_BG, 1);
        qube_fillrect(nav_x + 12, body_y + 34, QUBE_NAV_W - 24, 1, COL_BORDER);

        int t;
        for (t = 0; t < 5; t++) {
            int ty = body_y + 44 + t * 38;
            int active = (t == tab);
            u32 tbg = active ? COL_TAB_ACTIVE : COL_HDR_BG;
            if (active) {
                qube_draw_pill(nav_x + 8, ty, QUBE_NAV_W - 16, 32, tbg, COL_CYAN);
                qube_fillrect(nav_x + 8, ty + 5, 4, 22, COL_CYAN);
            } else {
                qube_fillrect(nav_x + 8, ty, QUBE_NAV_W - 16, 32, tbg);
            }
            qube_draw_str(nav_x + 22, ty + 8, tabs[t],
                          active ? COL_WHITE : COL_SILVER, tbg, 1);
        }

        qube_fillrect(0, QubeFbH - QUBE_FTR_H, QubeFbW, QUBE_FTR_H, COL_FOOTER_BG);
        qube_fillrect(0, QubeFbH - QUBE_FTR_H, QubeFbW, 1, COL_BORDER);
        qube_draw_str(pad + 4, QubeFbH - QUBE_FTR_H + 11,
                      T("[<-/->] Section  [Up/Dn/Mouse] Item  [Enter] Toggle",
                        "[<-/->] Раздел  [Мышь/Стрелки] Пункт  [Enter] Изменить"),
                      COL_MUTED, COL_FOOTER_BG, 1);

        int bx = QubeFbW - 312;
        qube_draw_pill(bx, QubeFbH - QUBE_FTR_H + 7, 94, 24, COL_CARD_BG, COL_BORDER);
        qube_draw_str(bx + 10, QubeFbH - QUBE_FTR_H + 11, T("F9 Reset", "F9 Сброс"), COL_WARN_AMBER, COL_CARD_BG, 1);
        qube_draw_pill(bx + 102, QubeFbH - QUBE_FTR_H + 7, 102, 24, COL_CARD_BG, COL_OK_GREEN);
        qube_draw_str(bx + 112, QubeFbH - QUBE_FTR_H + 11, T("F10 Save", "F10 Сохр."), COL_OK_GREEN, COL_CARD_BG, 1);
        qube_draw_pill(bx + 212, QubeFbH - QUBE_FTR_H + 7, 88, 24, COL_CARD_BG, COL_BORDER);
        qube_draw_str(bx + 222, QubeFbH - QUBE_FTR_H + 11, T("Esc Exit", "Esc Выход"), COL_ERR_RED, COL_CARD_BG, 1);
    }

    qube_fillrect(main_x, body_y, center_w, body_h, COL_PANEL_BG);
    qube_draw_border(main_x, body_y, center_w, body_h, COL_BORDER);

    qube_fillrect(help_x, body_y, help_w, body_h, COL_HELP_BG);
    qube_draw_border(help_x, body_y, help_w, body_h, COL_BORDER);
    qube_draw_str(help_x + 14, body_y + 14,
                  T("Item Help", "Справка"), COL_CYAN, COL_HELP_BG, 1);
    qube_fillrect(help_x + 12, body_y + 34, help_w - 24, 1, COL_BORDER);

    const char *help_text = "";
    int ry = body_y + 14;
    char buf[96];

    if (tab == 0) {
        qube_draw_str(lx + 4, ry, T("System Overview", "Обзор системы"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        qube_fillrect(lx, ry, lw, 1, COL_BORDER);
        ry += 8;

        qube_draw_kv_row(lx, ry, lw, T("System Language", "Язык интерфейса"),
                         QubeLang ? "[Русский]" : "[English]", sel == 0, COL_CYAN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("System Time (+1h / +/- min)", "Время (+1ч / +/- мин)"),
                         time_buf, sel == 1, COL_CYAN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("System Date (+1d / +/- mon)", "Дата (+1д / +/- мес)"),
                         date_buf, sel == 2, COL_CYAN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("BIOS Version", "Версия BIOS"), QUBE_BIOS_VERSION_STR, 0, COL_WHITE);
        ry += 27;
        qube_get_cpu_brand(buf, sizeof(buf));
        qube_draw_kv_row(lx, ry, lw, T("Processor", "Процессор"), buf, 0, COL_WHITE);
        ry += 27;
        qube_get_cpu_features(buf, sizeof(buf));
        qube_draw_kv_row(lx, ry, lw, T("CPU Extensions", "Инструкции CPU"), buf, 0, COL_LAVENDER);
        ry += 27;
        snprintf(buf, sizeof(buf), "%d", MaxCountCPUs);
        qube_draw_kv_row(lx, ry, lw, T("Logical CPUs", "Логические CPU"), buf, 0, COL_SILVER);
        ry += 27;
        u32 mb = (u32)(RamSize / (1024 * 1024));
        if (RamSizeOver4G)
            mb += (u32)(RamSizeOver4G / (1024 * 1024));
        snprintf(buf, sizeof(buf), "%u MB", mb);
        qube_draw_kv_row(lx, ry, lw, T("System Memory", "Оперативная память"), buf, 0, COL_OK_GREEN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("Display Driver", "Драйвер экрана"),
                         QubeVirtioGpuActive ? "VirtIO-GPU 2D" : "VBE Linear FB", 0, COL_CYAN);

        if (sel == 0) help_text = T("Switch BIOS Setup language between English and Russian.", "Переключает язык BIOS Setup между русским и английским.");
        else if (sel == 1) help_text = T("Press Enter/Click for +1 hour, or + / - to adjust minutes.", "Enter/Клик добавляет +1 час, клавиши + / - меняют минуты.");
        else help_text = T("Press Enter/Click for +1 day, or + / - to adjust month.", "Enter/Клик добавляет +1 день, клавиши + / - меняют месяц.");
    } else if (tab == 1) {
        qube_draw_str(lx + 4, ry, T("QEMU Devices & PCI Bus", "Устройства QEMU и шина PCI"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        qube_fillrect(lx, ry, lw, 1, COL_BORDER);
        ry += 8;

        qube_draw_kv_row(lx, ry, lw, T("Graphics Adapter", "Видеоадаптер"), hw->gpu, 0, COL_CYAN);
        ry += 25;
        qube_draw_kv_row(lx, ry, lw, T("Storage Controllers", "Контроллеры дисков"), hw->storage, 0, COL_OK_GREEN);
        ry += 25;
        qube_draw_kv_row(lx, ry, lw, T("USB Host", "Контроллеры USB"), hw->usb, 0, COL_LAVENDER);
        ry += 25;
        qube_draw_kv_row(lx, ry, lw, T("Network Adapter", "Сетевая карта"), hw->nic, 0, COL_SILVER);
        ry += 25;
        qube_draw_kv_row(lx, ry, lw, T("Audio Device", "Аудиоустройство"), hw->audio, 0, COL_SILVER);
        ry += 28;

        qube_draw_str(lx + 4, ry, T("PCI Device Explorer", "Список PCI-устройств"), COL_CYAN, COL_PANEL_BG, 1);
        snprintf(buf, sizeof(buf), "[%d/%d]", pci_scroll + 1, hw->pci_count > 0 ? hw->pci_count : 1);
        qube_draw_str(lx + lw - 64, ry, buf, COL_MUTED, COL_PANEL_BG, 1);
        ry += 22;

        int max_rows = (body_y + body_h - ry - 40) / 24;
        if (max_rows < 3) max_rows = 3;
        int idx = 0, shown = 0;
        struct pci_device *pci;
        foreachpci(pci) {
            if (idx >= pci_scroll && shown < max_rows) {
                char lhs[32], rhs[48];
                snprintf(lhs, sizeof(lhs), "%02x:%02x.%x [%04x:%04x]",
                         pci->bdf >> 8, (pci->bdf >> 3) & 0x1f, pci->bdf & 0x07,
                         pci->vendor, pci->device);
                snprintf(rhs, sizeof(rhs), "%s", qube_pci_name(pci));
                qube_draw_kv_row(lx, ry, lw, lhs, rhs, 0, COL_WHITE);
                ry += 24;
                shown++;
            }
            idx++;
        }

        int btn_y = body_y + body_h - 34;
        qube_draw_pill(lx, btn_y, 124, 24, sel == 0 ? COL_SEL_BG : COL_CARD_BG, sel == 0 ? COL_CYAN : COL_BORDER);
        qube_draw_str(lx + 14, btn_y + 4, T("< Prev (PgUp)", "< Назад (PgUp)"),
                      sel == 0 ? COL_WHITE : COL_SILVER, sel == 0 ? COL_SEL_BG : COL_CARD_BG, 1);
        qube_draw_pill(lx + 134, btn_y, 132, 24, sel == 1 ? COL_SEL_BG : COL_CARD_BG, sel == 1 ? COL_CYAN : COL_BORDER);
        qube_draw_str(lx + 148, btn_y + 4, T("Next (PgDn) >", "Далее (PgDn) >"),
                      sel == 1 ? COL_WHITE : COL_SILVER, sel == 1 ? COL_SEL_BG : COL_CARD_BG, 1);

        help_text = T("Live QEMU hardware and PCI bus scan. Click Prev/Next or press PgUp/PgDn to scroll.",
                      "Сканирование оборудования QEMU и шины PCI. Нажмите Назад/Далее или PgUp/PgDn.");
    } else if (tab == 2) {
        qube_draw_str(lx + 4, ry, T("Boot Configuration", "Параметры загрузки"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        qube_fillrect(lx, ry, lw, 1, COL_BORDER);
        ry += 8;

        qube_draw_toggle_row(lx, ry, lw, T("Quiet Boot Logo", "Графический сплеш"), QubeQuietBoot, sel == 0);
        ry += 27;
        snprintf(buf, sizeof(buf), "[%d s]", QubeMenuTimeoutMs / 1000);
        qube_draw_kv_row(lx, ry, lw, T("Boot Menu Timeout", "Таймаут меню"), buf, sel == 1, COL_CYAN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("Progress Bar Speed", "Скорость полосы"),
                         QubeFastBar ? T("[Fast]", "[Быстро]") : T("[Normal]", "[Обычная]"), sel == 2, COL_CYAN);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("USB First Priority", "Приоритет USB"), QubeUsbFirst, sel == 3);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("Check Floppy Signature", "Проверка сигнатуры FDD"), check_floppy, sel == 4);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("On Boot Failure", "При ошибке загрузки"),
                         qube_retry_label(retry_time), sel == 5, COL_WARN_AMBER);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("Boot Beep (Speaker)", "Звук спикера при входе"), QubeBootBeep, sel == 6);
        ry += 30;

        qube_draw_str(lx + 4, ry, T("Boot Priority Order (+/-)", "Приоритет загрузки (+/-)"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        int show_cnt = item_cnt > 4 ? 4 : item_cnt;
        int i;
        for (i = 0; i < show_cnt; i++) {
            char key[24];
            snprintf(key, sizeof(key), "%s #%d", qube_type_tag(&items[i]), i + 1);
            qube_draw_kv_row(lx, ry, lw, key, items[i].desc, sel == (7 + i),
                             items[i].is_usb ? COL_OK_GREEN : COL_SILVER);
            ry += 26;
        }

        if (sel == 0) help_text = T("Show QubeVM graphical logo and progress bar during boot.", "Показывать графический логотип и полосу загрузки QubeVM.");
        else if (sel == 1) help_text = T("Seconds to wait for F2 or Esc hotkey at startup.", "Время ожидания нажатия F2 или Esc при старте.");
        else if (sel == 2) help_text = T("Controls animation speed of the boot progress bar.", "Скорость анимации полосы загрузки.");
        else if (sel == 3) help_text = T("Automatically promote USB drives to the top of boot order.", "Автоматически поднимать USB-накопители в начало списка.");
        else if (sel == 4) help_text = T("Verify 0xAA55 boot signature on floppy disks.", "Проверять загрузочную сигнатуру 0xAA55 на дискетах.");
        else if (sel == 5) help_text = T("Action when no bootable disk is found.", "Действие при отсутствии загрузочного диска.");
        else help_text = T("Select a boot device and press + / - to change its priority.", "Выберите устройство и нажмите + / - для смены приоритета.");
    } else if (tab == 3) {
        qube_draw_str(lx + 4, ry, T("Advanced Firmware & Input", "Расширенные настройки"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        qube_fillrect(lx, ry, lw, 1, COL_BORDER);
        ry += 8;

        qube_draw_kv_row(lx, ry, lw, T("Mouse Sensitivity", "Чувствительность мыши"),
                         qube_sens_label(QubeMouseSens), sel == 0, COL_CYAN);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("NumLock State at Boot", "NumLock при загрузке"), QubeNumLock, sel == 1);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("Hide Splash Footer", "Скрыть версию внизу"), QubeMinimalSplash, sel == 2);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("Display Driver Mode", "Режим видеодрайвера"),
                         QubePreferVirtio ? T("[VirtIO-GPU First]", "[Сначала VirtIO]") : T("[Auto VBE/VirtIO]", "[Авто VBE/VirtIO]"),
                         sel == 3, COL_CYAN);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("Keyboard Repeat Rate", "Скорость повтора клавиш"),
                         QubeKbdFast ? T("[Fast]", "[Быстрая]") : T("[Normal]", "[Обычная]"), sel == 4, COL_CYAN);
        ry += 27;
        qube_draw_toggle_row(lx, ry, lw, T("USB HID Mouse Poll", "Опрос USB-мыши"), QubeUsbMousePoll, sel == 5);
        ry += 27;
        qube_draw_kv_row(lx, ry, lw, T("CMOS NVRAM Storage", "Память настроек CMOS"), "0x60..0x65 (Active)", sel == 6, COL_OK_GREEN);

        if (sel == 0) help_text = T("Adjust PS/2 and USB mouse pointer speed inside BIOS menus.", "Скорость указателя PS/2 и USB-мыши в меню BIOS.");
        else if (sel == 1) help_text = T("Set keyboard NumLock LED state before booting OS.", "Состояние NumLock перед запуском ОС.");
        else if (sel == 2) help_text = T("Hide the version string at the bottom of the splash screen.", "Скрыть строку версии внизу экрана загрузки.");
        else if (sel == 3) help_text = T("Choose VirtIO-GPU 2D driver priority over VBE (takes effect next boot).", "Приоритет драйвера VirtIO-GPU 2D над VBE (при следующем запуске).");
        else if (sel == 4) help_text = T("Set keyboard typematic repeat rate.", "Скорость автоповтора нажатой клавиши.");
        else if (sel == 5) help_text = T("Enable USB HID mouse polling inside BIOS menus.", "Опрос USB HID-мыши в меню BIOS.");
        else help_text = T("CMOS NVRAM checksummed storage for persistent BIOS settings.", "Энергонезависимая память CMOS для хранения настроек.");
    } else {
        qube_draw_str(lx + 4, ry, T("Save & Exit", "Сохранение и выход"), COL_CYAN, COL_PANEL_BG, 1);
        ry += 22;
        qube_fillrect(lx, ry, lw, 1, COL_BORDER);
        ry += 8;

        qube_draw_kv_row(lx, ry, lw, T("Save Changes and Continue", "Сохранить и продолжить"), "[F10 / Enter]", sel == 0, COL_OK_GREEN);
        ry += 29;
        qube_draw_kv_row(lx, ry, lw, T("Discard Changes and Exit", "Выйти без сохранения"), "[Esc]", sel == 1, COL_ERR_RED);
        ry += 29;
        qube_draw_kv_row(lx, ry, lw, T("Load Optimal Defaults", "Сбросить настройки"), "[F9]", sel == 2, COL_WARN_AMBER);
        ry += 29;
        qube_draw_kv_row(lx, ry, lw, T("Save and Reboot System", "Сохранить и перезагрузить"), "[Reboot]", sel == 3, COL_CYAN);
        ry += 29;
        qube_draw_kv_row(lx, ry, lw, T("Power Off Virtual Machine", "Выключить виртуальную машину"), "[ACPI Off]", sel == 4, COL_ERR_RED);

        help_text = T("Save settings to CMOS NVRAM, restore defaults, reboot, or shut down.",
                      "Сохраните настройки в CMOS, сбросьте параметры, перезагрузите или выключите ВМ.");
    }

    qube_draw_wrapped_help(help_x + 14, body_y + 46, help_w - 28, help_text);

    if (status_msg && status_msg[0]) {
        qube_draw_pill(help_x + 12, body_y + body_h - 42, help_w - 24, 28, COL_CARD_BG, COL_OK_GREEN);
        qube_draw_str_n(help_x + 22, body_y + body_h - 35, status_msg, (help_w - 40) / 8, COL_OK_GREEN, COL_CARD_BG, 1);
    }

    if (mode == REDRAW_FULL)
        qube_present();
    else
        qube_present_rect(main_x, body_y, QubeFbW - main_x - pad, body_h);

    qube_cursor_show(mx, my);
}

static int
qube_run_bios_utility(int *boot_retry_time, int *check_floppy_sig)
{
    struct qube_boot_item items[QUBE_MAX_BOOT_ITEMS];
    wait_threads();
    int item_cnt = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
    struct qube_hw_summary hw;
    qube_scan_hw(&hw);

    int orig_retry = *boot_retry_time;
    int orig_floppy = *check_floppy_sig;
    u8 orig_quiet = QubeQuietBoot;
    u8 orig_fast = QubeFastBar;
    u8 orig_lang = QubeLang;
    u8 orig_usb = QubeUsbFirst;
    u8 orig_sens = QubeMouseSens;
    u8 orig_num = QubeNumLock;
    u8 orig_min = QubeMinimalSplash;
    u16 orig_timeout = QubeMenuTimeoutMs;

    int tab = 0;
    int sel = 0;
    int pci_scroll = 0;
    const char *status = "";

    qube_mouse_start(QubeFbW, QubeFbH);
    qube_poll_mouse_hw();

    int mx = QubeFbW / 2, my = QubeFbH / 2, mbtn = 0, prev_btn = 0, mdirty = 0;
    int old_mx = mx, old_my = my;
    qube_mouse_state(&mx, &my, &mbtn, &mdirty);
    u8 last_sec = rtc_read(CMOS_RTC_SECONDS);

    qube_draw_bios_utility(tab, sel, items, item_cnt, &hw, pci_scroll,
                           *boot_retry_time, *check_floppy_sig, status, mx, my, REDRAW_FULL);

    for (;;) {
        int ks = get_keystroke_full(0);
        old_mx = mx;
        old_my = my;
        qube_mouse_state(&mx, &my, &mbtn, &mdirty);

        int pad = 12;
        int body_y = QUBE_HDR_H + pad;
        int body_h = QubeFbH - body_y - QUBE_FTR_H - pad;
        int nav_x = pad;
        int main_x = nav_x + QUBE_NAV_W + pad;
        int avail_w = QubeFbW - main_x - pad;
        int center_w = avail_w * 68 / 100;
        int lx = main_x + 12;
        int lw = center_w - 24;

        int clicked = (mbtn & 1) && !(prev_btn & 1);
        prev_btn = mbtn;
        int redraw_mode = -1;

        if (clicked) {
            int ftr_y = QubeFbH - QUBE_FTR_H + 7;
            int bx = QubeFbW - 312;
            if (my >= ftr_y && my < ftr_y + 24) {
                if (mx >= bx && mx < bx + 94) {
                    ks = 0x4300;
                } else if (mx >= bx + 102 && mx < bx + 204) {
                    ks = 0x4400;
                } else if (mx >= bx + 212 && mx < bx + 300) {
                    ks = 0x011b;
                }
            }
            if (ks < 0 && mx >= nav_x + 8 && mx < nav_x + QUBE_NAV_W - 8) {
                int t;
                for (t = 0; t < 5; t++) {
                    int ty = body_y + 44 + t * 38;
                    if (my >= ty && my < ty + 32) {
                        if (tab != t) {
                            tab = t;
                            sel = 0;
                            status = "";
                            redraw_mode = REDRAW_FULL;
                        }
                        break;
                    }
                }
            }
            if (ks < 0 && redraw_mode < 0 && mx >= lx && mx < lx + lw) {
                if (tab == 0) {
                    int row_y = body_y + 44;
                    int i;
                    for (i = 0; i < 3; i++) {
                        if (my >= row_y + i * 27 && my < row_y + i * 27 + 24) {
                            sel = i;
                            ks = 0x1c0d;
                            break;
                        }
                    }
                } else if (tab == 1) {
                    int btn_y = body_y + body_h - 34;
                    if (my >= btn_y && my < btn_y + 24) {
                        if (mx >= lx && mx < lx + 124) {
                            sel = 0;
                            if (pci_scroll > 0) pci_scroll--;
                            redraw_mode = REDRAW_BODY;
                        } else if (mx >= lx + 134 && mx < lx + 266) {
                            sel = 1;
                            if (pci_scroll + 1 < hw.pci_count) pci_scroll++;
                            redraw_mode = REDRAW_BODY;
                        }
                    }
                } else if (tab == 2) {
                    int ry0 = body_y + 44;
                    int r = -1;
                    int i;
                    for (i = 0; i < 7; i++) {
                        if (my >= ry0 + i * 27 && my < ry0 + i * 27 + 24) {
                            r = i;
                            break;
                        }
                    }
                    if (r >= 0) {
                        sel = r;
                        ks = 0x1c0d;
                    } else {
                        int bstart = ry0 + 7 * 27 + 25;
                        int show_cnt = item_cnt > 4 ? 4 : item_cnt;
                        for (i = 0; i < show_cnt; i++) {
                            if (my >= bstart + i * 26 && my < bstart + i * 26 + 24) {
                                int new_sel = 7 + i;
                                if (sel == new_sel && i > 0) {
                                    qube_swap_boot_items(i, i - 1);
                                    item_cnt = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
                                    sel = 7 + i - 1;
                                    status = T("Boot priority updated.", "Приоритет обновлен.");
                                } else {
                                    sel = new_sel;
                                }
                                redraw_mode = REDRAW_BODY;
                                break;
                            }
                        }
                    }
                } else if (tab == 3) {
                    int ry0 = body_y + 44;
                    int i;
                    for (i = 0; i < 7; i++) {
                        if (my >= ry0 + i * 27 && my < ry0 + i * 27 + 24) {
                            sel = i;
                            ks = 0x1c0d;
                            break;
                        }
                    }
                } else if (tab == 4) {
                    int ry0 = body_y + 44;
                    int i;
                    for (i = 0; i < 5; i++) {
                        if (my >= ry0 + i * 29 && my < ry0 + i * 29 + 24) {
                            sel = i;
                            ks = 0x1c0d;
                            break;
                        }
                    }
                }
            }
        }

        if (ks >= 0) {
            int sc = ks >> 8;
            int ch = ks & 0xff;
            int max_s = qube_tab_max_sel(tab, item_cnt);

            if (sc == 0x01) {
                *boot_retry_time = orig_retry;
                *check_floppy_sig = orig_floppy;
                QubeQuietBoot = orig_quiet; QubeFastBar = orig_fast;
                QubeLang = orig_lang; QubeUsbFirst = orig_usb;
                QubeMouseSens = orig_sens; QubeNumLock = orig_num;
                QubeMinimalSplash = orig_min; QubeMenuTimeoutMs = orig_timeout;
                qube_mouse_set_speed(QubeMouseSens);
                return 0;
            }
            if (sc == 0x44) {
                qube_save_cmos(*boot_retry_time, *check_floppy_sig);
                if (QubeUsbFirst) qube_promote_usb_items();
                return 1;
            }
            if (sc == 0x43) {
                QubeQuietBoot = 1; QubeFastBar = 0; QubeLang = 0; QubeUsbFirst = 0;
                QubeMouseSens = 2; QubeNumLock = 1; QubeMinimalSplash = 0;
                QubeMenuTimeoutMs = 2500; *boot_retry_time = 60000; *check_floppy_sig = 1;
                qube_mouse_set_speed(QubeMouseSens);
                qube_save_cmos(*boot_retry_time, *check_floppy_sig);
                status = T("Setup defaults loaded.", "Настройки сброшены.");
                redraw_mode = REDRAW_FULL;
            } else if (sc == 0x4b || sc == 0x4d) {
                if (sc == 0x4b) tab = (tab > 0) ? tab - 1 : 4;
                else tab = (tab + 1) % 5;
                sel = 0;
                status = "";
                redraw_mode = REDRAW_FULL;
            } else if (sc == 0x48) {
                sel = (sel > 0) ? sel - 1 : max_s;
                redraw_mode = REDRAW_BODY;
            } else if (sc == 0x50) {
                sel = (sel < max_s) ? sel + 1 : 0;
                redraw_mode = REDRAW_BODY;
            } else if (tab == 1 && (sc == 0x49 || sc == 0x51)) {
                if (sc == 0x49 && pci_scroll > 0) pci_scroll--;
                if (sc == 0x51 && pci_scroll + 1 < hw.pci_count) pci_scroll++;
                redraw_mode = REDRAW_BODY;
            } else {
                redraw_mode = REDRAW_BODY;
                if (tab == 0) {
                    if (sel == 0 && (sc == 0x1c || ch == '\r' || ch == ' ')) {
                        QubeLang = !QubeLang;
                        redraw_mode = REDRAW_FULL;
                    } else if (sel == 1) {
                        if (sc == 0x1c || ch == '\r' || ch == ' ')
                            qube_adj_time(1, 0);
                        else if (ch == '+' || ch == '=')
                            qube_adj_time(0, 1);
                        else if (ch == '-' || ch == '_')
                            qube_adj_time(0, -1);
                    } else if (sel == 2) {
                        if (sc == 0x1c || ch == '\r' || ch == ' ')
                            qube_adj_date(1, 0);
                        else if (ch == '+' || ch == '=')
                            qube_adj_date(0, 1);
                        else if (ch == '-' || ch == '_')
                            qube_adj_date(0, -1);
                    }
                } else if (tab == 1 && (sc == 0x1c || ch == '\r' || ch == ' ')) {
                    if (sel == 0 && pci_scroll > 0) pci_scroll--;
                    else if (sel == 1 && pci_scroll + 1 < hw.pci_count) pci_scroll++;
                } else if (tab == 2) {
                    if (sel < 7 && (sc == 0x1c || ch == '\r' || ch == ' ')) {
                        if (sel == 0) QubeQuietBoot = !QubeQuietBoot;
                        else if (sel == 1) {
                            QubeMenuTimeoutMs += 1000;
                            if (QubeMenuTimeoutMs > 10000) QubeMenuTimeoutMs = 1000;
                        } else if (sel == 2) QubeFastBar = !QubeFastBar;
                        else if (sel == 3) {
                            QubeUsbFirst = !QubeUsbFirst;
                            if (QubeUsbFirst) {
                                qube_promote_usb_items();
                                item_cnt = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
                            }
                        } else if (sel == 4) *check_floppy_sig = !(*check_floppy_sig);
                        else if (sel == 5) {
                            if (*boot_retry_time == -1) *boot_retry_time = 5000;
                            else if (*boot_retry_time <= 5000) *boot_retry_time = 15000;
                            else if (*boot_retry_time <= 15000) *boot_retry_time = 60000;
                            else *boot_retry_time = -1;
                        } else if (sel == 6) {
                            QubeBootBeep = !QubeBootBeep;
                            if (QubeBootBeep) qube_beep(880, 40);
                        }
                    } else if (sel >= 7) {
                        int bidx = sel - 7;
                        if ((ch == '+' || ch == '=') && bidx > 0) {
                            qube_swap_boot_items(bidx, bidx - 1);
                            item_cnt = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
                            sel--;
                        } else if ((ch == '-' || ch == '_') && bidx + 1 < item_cnt) {
                            qube_swap_boot_items(bidx, bidx + 1);
                            item_cnt = qube_get_boot_items(items, QUBE_MAX_BOOT_ITEMS);
                            sel++;
                        }
                    }
                } else if (tab == 3 && (sc == 0x1c || ch == '\r' || ch == ' ')) {
                    if (sel == 0) {
                        QubeMouseSens++;
                        if (QubeMouseSens > 3) QubeMouseSens = 1;
                        qube_mouse_set_speed(QubeMouseSens);
                    } else if (sel == 1) {
                        QubeNumLock = !QubeNumLock;
                    } else if (sel == 2) {
                        QubeMinimalSplash = !QubeMinimalSplash;
                    } else if (sel == 3) {
                        QubePreferVirtio = !QubePreferVirtio;
                    } else if (sel == 4) {
                        QubeKbdFast = !QubeKbdFast;
                        struct bregs kbr;
                        memset(&kbr, 0, sizeof(kbr));
                        kbr.ax = 0x0305;
                        kbr.bx = QubeKbdFast ? 0x0000 : 0x010c;
                        kbr.flags = F_IF;
                        call16_int(0x16, &kbr);
                    } else if (sel == 5) {
                        QubeUsbMousePoll = !QubeUsbMousePoll;
                    }
                } else if (tab == 4 && (sc == 0x1c || ch == '\r')) {
                    if (sel == 0) {
                        qube_save_cmos(*boot_retry_time, *check_floppy_sig);
                        if (QubeUsbFirst) qube_promote_usb_items();
                        return 1;
                    } else if (sel == 1) {
                        *boot_retry_time = orig_retry;
                        *check_floppy_sig = orig_floppy;
                        QubeQuietBoot = orig_quiet; QubeFastBar = orig_fast;
                        QubeLang = orig_lang; QubeUsbFirst = orig_usb;
                        QubeMouseSens = orig_sens; QubeNumLock = orig_num;
                        QubeMinimalSplash = orig_min; QubeMenuTimeoutMs = orig_timeout;
                        qube_mouse_set_speed(QubeMouseSens);
                        return 0;
                    } else if (sel == 2) {
                        QubeQuietBoot = 1; QubeFastBar = 0; QubeLang = 0; QubeUsbFirst = 0;
                        QubeMouseSens = 2; QubeNumLock = 1; QubeMinimalSplash = 0;
                        QubeMenuTimeoutMs = 2500; *boot_retry_time = 60000; *check_floppy_sig = 1;
                        qube_mouse_set_speed(QubeMouseSens);
                        qube_save_cmos(*boot_retry_time, *check_floppy_sig);
                        status = T("Setup defaults loaded.", "Настройки сброшены.");
                        redraw_mode = REDRAW_FULL;
                    } else if (sel == 3) {
                        qube_save_cmos(*boot_retry_time, *check_floppy_sig);
                        qube_gfx_exit();
                        reset();
                    } else if (sel == 4) {
                        qube_gfx_exit();
                        apm_shutdown();
                    }
                }
            }
        }

        if (redraw_mode >= 0) {
            qube_draw_bios_utility(tab, sel, items, item_cnt, &hw, pci_scroll,
                                   *boot_retry_time, *check_floppy_sig, status, mx, my, redraw_mode);
        } else {
            u8 cur_sec = rtc_read(CMOS_RTC_SECONDS);
            if (cur_sec != last_sec) {
                last_sec = cur_sec;
                qube_draw_bios_utility(tab, sel, items, item_cnt, &hw, pci_scroll,
                                       *boot_retry_time, *check_floppy_sig, status, mx, my, REDRAW_CLOCK);
            } else if (mdirty && (old_mx != mx || old_my != my)) {
                qube_cursor_hide();
                qube_cursor_show(mx, my);
            } else {
                yield_toirq();
            }
        }
    }
}

int
qube_interactive_boot(int menutime, int *boot_retry_time, int *check_floppy_sig)
{
    QubeFbAddr = 0;
    QubeBackBuf = 0;
    QubeFbW = 0;
    QubeFbH = 0;
    QubeFbPitch = 0;
    QubeFbBpp = 0;
    QubeGfxActive = 0;
    QubeCursorVisible = 0;
    QubeQuietBoot = 1;
    QubeFastBar = 0;
    QubeLang = 0;
    QubeUsbFirst = 0;
    QubeMouseSens = 2;
    QubeNumLock = 1;
    QubeMinimalSplash = 0;
    QubeBootBeep = 0;
    QubePreferVirtio = 0;
    QubeKbdFast = 0;
    QubeUsbMousePoll = 1;
    QubeVirtioGpuActive = 0;
    QubeMenuTimeoutMs = (menutime > 0 && menutime < 60000) ? menutime : 2500;

    qube_mouse_set_speed(QubeMouseSens);
    qube_load_cmos(boot_retry_time, check_floppy_sig);

    QubeResumeGfx = 0;
    if (!qube_gfx_init())
        return 0;

    qube_draw_splash_base(1, 1);
    qube_beep(784, 35);

    while (get_keystroke(0) >= 0)
        ;

    u32 end = irqtimer_calc(QubeMenuTimeoutMs);
    while (!irqtimer_check(end)) {
        int ks = get_keystroke_full(50);
        if (ks < 0)
            continue;
        int sc = ks >> 8;
        if (sc == 0x3c) {
            qube_run_bios_utility(boot_retry_time, check_floppy_sig);
            break;
        }
        if (sc == 0x01) {
            qube_run_boot_menu(boot_retry_time, check_floppy_sig);
            break;
        }
    }

    if (QubeUsbFirst)
        qube_promote_usb_items();

    if (!QubeQuietBoot) {
        qube_gfx_exit();
    } else {
        // F2 and Esc stop working here, so redraw without their hints
        qube_draw_splash_base(0, 0);
    }
    return 1;
}
