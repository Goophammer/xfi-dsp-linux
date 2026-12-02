// SPDX-License-Identifier: GPL-2.0
/*
 * Creative X-Fi 20K1: the Windows mode's helpers (2026-11-27: the old separate-microcode effects and their routing,
 * which never worked, are gone).
 *   - the control setup that creates the Windows mode's effect controls and its playback / capture PCMs
 *   - the transport buffers and device pages the DSP start uses (ct_winmode.c, ct_winplay.c, ct_winrec.c)
 *   - /sys/kernel/xfi_dsp: reg_access (register read/write for debugging), regdump, transport_bufs, transport_mem
 * Register access goes through cthw20k1.c's locked accessors (index/data port pair at io_base+0/+4).
 */

#include <linux/moduleparam.h>
#include <linux/slab.h>
#include <linux/io.h>
#include <linux/pci.h>
#include <linux/unaligned.h>
#include <linux/mutex.h>
#include <linux/dma-mapping.h>
#include <linux/delay.h>
#include <sound/core.h>
#include <sound/control.h>
#include "ctatc.h"
#include "cthardware.h"
#include "cthw20k1.h"
#include "ct_dsp_fx.h"
#include "ct_winplay.h"
#include "ct_winrec.h"
#include "ct_winmode.h"
#include "ct_wm20k2.h"
#include "cthw20k2.h"
#include "ct_w2play.h"
#include "ct_w2rec.h"

/* ------------------------------------------------------------------
 * Low-level hardware access through cthw20k1.c's locked accessors.
 * The index/data port pair (io_base+0/+4) is shared with the driver's
 * interrupt and PCM code; unlocked access races with it.
 * ------------------------------------------------------------------ */
static inline void dsp_reg_write(struct hw *hw, u32 reg, u32 val)
{
	ct20k1_reg_write(hw, reg, val);	/* takes reg_20k1_lock */
}

static inline u32 dsp_reg_read(struct hw *hw, u32 reg)
{
	return ct20k1_reg_read(hw, reg);	/* takes reg_20k1_lock */
}

static struct ct_atc *sysfs_atc;	/* the card that owns /sys/kernel/xfi_dsp and the DSP modes (ct_dsp_fx_sysfs_init) */

int ct_dsp_fx_create_controls(struct ct_atc *atc)
{
	struct snd_card *card = atc->card;
	int err;

	if (atc != sysfs_atc)
		return 0;		/* a second X-Fi: plain driver only, no DSP-mode devices or controls (global state) */

	err = ct_winmode_create_controls(atc);
	if (err)
		dev_warn(card->dev, "X-Fi: Windows-mode effect controls not created (%d)\n", err);
	err = ct_winplay_create(atc);
	if (err)
		dev_warn(card->dev, "X-Fi: Windows-path playback PCM not created (%d)\n", err);
	err = ct_winrec_create(atc);
	if (err)
		dev_warn(card->dev, "X-Fi: Windows-path capture PCM not created (%d)\n", err);
	if (atc->chip_type == ATC20K2 && !ct_wm20k2_board_ok()) {
		/* no DSP devices: PipeWire's 'X-Fi DSP' profile can't open, the card stays a plain sound card */
		dev_info(card->dev, "X-Fi 20K2: board not qualified for the DSP mode - no DSP devices 6/7\n");
		return 0;
	}
	err = ct_w2play_create(atc);			/* 20K2 only */
	if (err)
		dev_warn(card->dev, "X-Fi: 20K2 DSP playback PCM not created (%d)\n", err);
	err = ct_w2rec_create(atc);			/* 20K2 only: device 7, the DSP's recording writer */
	if (err)
		dev_warn(card->dev, "X-Fi: 20K2 DSP capture PCM not created (%d)\n", err);

	return 0;
}

/* ------------------------------------------------------------------
 * Init / Free
 * ------------------------------------------------------------------ */

int ct_dsp_fx_init(struct ct_atc *atc)
{
	return ct_dsp_fx_sysfs_init(atc);
}

void ct_dsp_fx_free(struct ct_atc *atc)
{
	ct_dsp_fx_sysfs_free(atc);
}

/* ------------------------------------------------------------------
 * Sysfs debug interface for register access
 * Usage:
 *   Read:  echo "r 0x1C6070" > /sys/kernel/xfi_dsp/reg_access
 *          cat /sys/kernel/xfi_dsp/reg_access
 *   Write: echo "w 0x1C6070 0x00000010" > /sys/kernel/xfi_dsp/reg_access
 * ------------------------------------------------------------------ */

/* Log every reg_access read/write to the kernel log (bulk loaders turn this off while they run). */
static bool reg_access_log = true;
module_param(reg_access_log, bool, 0644);
MODULE_PARM_DESC(reg_access_log, "Log each /sys/kernel/xfi_dsp/reg_access read/write (default on)");

static u32  sysfs_last_reg;
static u32  sysfs_last_val;
static struct ct_atc *sysfs_atc;
static struct kobject *xfi_kobj;
/* read-only probes of the memory BARs ("m1 0x<off>", "m3 0x<off>"), mapped on first use */
static void __iomem *sysfs_bar[6];

static ssize_t reg_access_show(struct kobject *kobj,
                                struct kobj_attribute *attr, char *buf)
{
        if (!sysfs_atc)
                return sysfs_emit(buf, "no device\n");
        return sysfs_emit(buf, "reg=0x%08X val=0x%08X\n",
                          sysfs_last_reg, sysfs_last_val);
}

static ssize_t reg_access_store(struct kobject *kobj,
                                 struct kobj_attribute *attr,
                                 const char *buf, size_t count)
{
        int bar;
        u32 reg, val;
        struct hw *hw;

        if (!sysfs_atc)
                return -ENODEV;

        if (sysfs_atc->chip_type == ATC20K2) {
                /*
                 * 20K2 (2026-11-30, SVM measurement): ONLY the hp load's SVM parameter block - Creative's AGC Compressor:
                 * postGain, gainOrUnity, attack, release, thresh, slope, bb1, aa2, rms, interp, xfade at 0x10115c..0x101184 -
                 * and only while hp runs (in another load these words belong to something else). Nothing else of the chip.
                 */
                bool w = sscanf(buf, " w 0x%x 0x%x", &reg, &val) == 2;
                int e;

                if (!w && sscanf(buf, " r 0x%x", &reg) != 1)
                        return -EINVAL;
                e = ct_wm20k2_svm_word(reg, &val, w);	/* range, hp running, no load/suspend: one locked step */
                if (e)
                        return e;
                sysfs_last_reg = reg;
                sysfs_last_val = val;
                if (reg_access_log)
                        pr_info("xfi_dsp: 20K2 SVM %s 0x%08X = 0x%08X\n", w ? "write" : "read ", reg, val);
                return count;
        }
        if (sysfs_atc->chip_type != ATC20K1)
                return -ENODEV;	/* the general accessors are 20K1-only */
        hw = sysfs_atc->hw;

        if (sscanf(buf, " r 0x%x", &reg) == 1) {
                val = dsp_reg_read(hw, reg);
                sysfs_last_reg = reg;
                sysfs_last_val = val;
                if (reg_access_log)
                        pr_info("xfi_dsp: read  0x%08X = 0x%08X\n", reg, val);
        } else if (sscanf(buf, " w 0x%x 0x%x", &reg, &val) == 2) {
                dsp_reg_write(hw, reg, val);
                sysfs_last_reg = reg;
                sysfs_last_val = val;
                if (reg_access_log)
                        pr_info("xfi_dsp: write 0x%08X = 0x%08X\n", reg, val);
        } else if (sscanf(buf, " m%d 0x%x", &bar, &reg) == 2) {
                struct pci_dev *pci = sysfs_atc->pci;

                if (bar < 0 || bar > 5 ||
                    !(pci_resource_flags(pci, bar) & IORESOURCE_MEM) ||
                    reg & 3 || reg + 4 > pci_resource_len(pci, bar))
                        return -EINVAL;
                if (!sysfs_bar[bar])
                        sysfs_bar[bar] = pci_iomap(pci, bar, 0);
                if (!sysfs_bar[bar])
                        return -EIO;
                val = ioread32(sysfs_bar[bar] + reg);	/* read only */
                sysfs_last_reg = reg;
                sysfs_last_val = val;
                pr_info("xfi_dsp: mmio%d 0x%08X = 0x%08X\n", bar, reg, val);
        } else {
                return -EINVAL;
        }

        return count;
}

static struct kobj_attribute reg_access_attr =
        __ATTR(reg_access, 0664, reg_access_show, reg_access_store);

/*
 * Host DMA buffers for the transport engine, sized from the Windows driver's transport map (VM trace 2026-10-28,
 * driver start): map entries are [pages << 16 | 0x1000, physHi, physLo, ...]; the map points
 * 1300 entries at one default page (MAPPLA too), one entry at a 72-page buffer and one at a 32-page buffer.
 * Linux never programs the transport map, so it never allocated these; Windows mode (ct_winmode.c) writes the map
 * with their bus addresses in place of Windows' addresses.
 */
/*
 * Windows-mode memory (2026-10-28, VM trace): Windows registers 16 device page-table pages (PTPALX/PTPAHX + 15
 * TANSPPAGETABLEPHYADDR entries; 64-bit entries = physical page per 4 KB device page, like Linux's ctvmem, 512 per
 * page -> 32 MB of device addresses), and plays through SRC 202 from device addresses 0x1b7d000-0x1b7ee00
 * (S32 stereo, 960 frames). The transport map entries are [device addr, physHi, physLo]: 0x481000 -> buf72,
 * 0x201000 -> buf32, 0x101000 -> BAR3 window, rest -> the default page. Our page tables point every device page at
 * the default page except those; "audio" holds a seamless 1 kHz S32 stereo test tone (20 periods in 960 frames).
 */
enum { XB_DEFAULT, XB_BUF72, XB_BUF32, XB_AUDIO, XB_PT0, XB_NUM = XB_PT0 + 16 };
static size_t xfer_buf_size[XB_NUM];
static char xfer_buf_name[XB_NUM][12];
static void *xfer_buf_cpu[XB_NUM];
static dma_addr_t xfer_buf_dma[XB_NUM];
#define WIN_PLAY_VA	0x1b7d000
/* recording loop (ct_winrec.c): where Windows records while it plays (VM trace xfi_20261030_122052: converter 75,
 * 0x1b55000..0x1b56e00, map entry 74). NOT near the playback buffer: 0x1b70000-0x1b7ffff is DSP memory (a loop at
 * 0x1b7b000 put the mic into the DSP - distortion, 2026-10-30). Backed by the xfer_full_mem chunks. */
#define WIN_REC_VA	0x1b55000
#define WIN_REC_BYTES	0x1e00
/* converter loop SA..SA + win_loop_frames * 8. Default = Windows' own 960 frames (0x1e00 bytes, 2 device pages).
 * 2026-10-29: with 4800 frames (10 pages, 0x1b7d000-0x1b86fff) everything through the DSP path was distorted - even
 * the idle tone - while the mixer-only path stayed clean: the pages after Windows' playback buffer are apparently
 * used by something else on the DSP side, so our buffer must not grow into them. Any multiple of 48 frames keeps the
 * idle tone seamless. Published in transport_bufs ('loop'). */
static unsigned int win_loop_frames = 960;
module_param(win_loop_frames, uint, 0444);
MODULE_PARM_DESC(win_loop_frames, "Windows mode: converter loop length in frames (960 = Windows' own buffer)");
#define WIN_LOOP_BYTES	(win_loop_frames * 8)
/* 8 pages: a 7.1 firmware's loop is 960 frames x 8 channels x 4 bytes = 0x7800 (0x1b7d000-0x1b84800, as Windows) */
#define WIN_AUDIO_BYTES	((size_t)max(8u, DIV_ROUND_UP(WIN_LOOP_BYTES, 4096u)) * 4096)
static bool winmode_test_tone;
module_param(winmode_test_tone, bool, 0444);
MODULE_PARM_DESC(winmode_test_tone, "Windows mode: idle 1 kHz test tone in the playback loop instead of silence");
static const s32 tone_1k[48] = {
	0, 70075716, 138952417, 205451603, 268435456, 326826303, 379625062, 425928331, 464943848, 496004047,
	518577479, 532277907, 536870912, 532277907, 518577479, 496004047, 464943848, 425928331, 379625062,
	326826303, 268435456, 205451603, 138952417, 70075716, 0, -70075716, -138952417, -205451603, -268435456,
	-326826303, -379625062, -425928331, -464943848, -496004047, -518577479, -532277907, -536870912,
	-532277907, -518577479, -496004047, -464943848, -425928331, -379625062, -326826303, -268435456,
	-205451603, -138952417, -70075716 };

/*
 * xfer_full_mem=1 (default): back EVERY device page (16 page tables x 512 x 4 KB = 32 MB) with its own zeroed memory
 * instead of aliasing unknown pages onto the 4 KB 'default' page. 2026-10-29: with Windows' DSP output path live, the
 * front chains carried static - the tank (DSP delay-line memory; native TKSCADR ~0x1EFCA0 while playing) reaches host
 * memory through these page tables, and all its delay lines collapsed onto one page. 32 chunks of 1 MB.
 */
static bool xfer_full_mem = true;
module_param(xfer_full_mem, bool, 0444);
MODULE_PARM_DESC(xfer_full_mem, "back all 32 MB of device pages with real memory (Windows mode tank)");
/*
 * tank_bar3=1 (default): device pages 0x1000-0x1FFFFF -> the card's OWN memory (BAR3), as Creative's Windows driver
 * maps them: device address D -> BAR3 + D - 0x1000 (real-Windows register dump 2026-10-30: transport map entries of
 * the DSP's delay-line streams 0x72000..0x1fe000 point to 0xE80xxxxx-0xE81xxxxx = BAR3; 0x101000 -> BAR3 + 1 MB is
 * also the trace's map entry). That 1 MB+ is the tank (delay-line memory). In host RAM it is reached over the PCIe-
 * to-PCI bridge: fine for Game mode (2x), but Entertainment mode (4x, more delay lines) starved - TKSC entries empty,
 * transport queue full (TRNQCNT 16 vs 3), tank entries flagged, music distorted. (In the VM the guest used guest
 * BAR3 addresses here -> the IO_PAGE_FAULTs at 0x8005..0x8007xxxx: the trace never had a working tank.)
 */
static bool tank_bar3 = true;
module_param(tank_bar3, bool, 0444);
MODULE_PARM_DESC(tank_bar3, "Windows mode: device pages 0x1000-0x1FFFFF (the tank) in the card's own memory (BAR3), as Windows");
#define TANK_BAR3_FIRST	0x1		/* device page */
#define TANK_BAR3_LAST	0x1FF

#define XF_CHUNKS	32
#define XF_CHUNK	(1024 * 1024)
static void *xf_cpu[XF_CHUNKS];
static dma_addr_t xf_dma[XF_CHUNKS];

void *ct_dsp_fx_audio_buf(u32 *devaddr, size_t *size)
{
        if (!xfer_buf_cpu[XB_AUDIO])
                return NULL;
        *devaddr = WIN_PLAY_VA;
        *size = xfer_buf_size[XB_AUDIO];
        return xfer_buf_cpu[XB_AUDIO];
}

void *ct_dsp_fx_rec_buf(u32 *devaddr, size_t *size)
{
	unsigned int c = WIN_REC_VA / XF_CHUNK;

	if (!xf_cpu[c])
		return NULL;
	*devaddr = WIN_REC_VA;
	*size = WIN_REC_BYTES;
	return (char *)xf_cpu[c] + WIN_REC_VA % XF_CHUNK;
}

int ct_dsp_fx_xfer_buf(unsigned int id, u64 *bus, void **cpu)
{
        if (id < XB_NUM) {
                if (!xfer_buf_cpu[id])
                        return -ENOENT;
                *bus = xfer_buf_dma[id];
                *cpu = xfer_buf_cpu[id];
                return 0;
        }
        if ((id == 20 || id == 21) && sysfs_atc) {
                *bus = pci_resource_start(sysfs_atc->pci, 3) + (id == 21 ? 0x100000 : 0);
                *cpu = NULL;
                return 0;
        }
        return -ENOENT;
}

int ct_dsp_fx_devpage(u32 dev, u64 *bus)
{
        unsigned int page = dev >> 12, pt = page / 512;

        if (pt >= 16 || !xfer_buf_cpu[XB_PT0 + pt])
                return -ERANGE;
        *bus = ((u64 *)xfer_buf_cpu[XB_PT0 + pt])[page % 512] + (dev & 0xFFF);
        return 0;
}

void ct_dsp_fx_loop(u32 *sa, u32 *bytes)
{
        *sa = WIN_PLAY_VA;
        *bytes = WIN_LOOP_BYTES;
}

static void xfer_bufs_free(void)
{
        for (int i = 0; i < XF_CHUNKS; i++) {
                if (xf_cpu[i] && sysfs_atc)
                        dma_free_coherent(&sysfs_atc->pci->dev, XF_CHUNK, xf_cpu[i], xf_dma[i]);
                xf_cpu[i] = NULL;
        }
        for (int i = 0; i < XB_NUM; i++) {
                if (xfer_buf_cpu[i] && sysfs_atc)
                        dma_free_coherent(&sysfs_atc->pci->dev, xfer_buf_size[i], xfer_buf_cpu[i], xfer_buf_dma[i]);
                xfer_buf_cpu[i] = NULL;
        }
}

static void pt_set(unsigned int devpage, dma_addr_t addr)
{
        unsigned int pt = devpage / 512, e = devpage % 512;

        if (pt < 16)
                ((u64 *)xfer_buf_cpu[XB_PT0 + pt])[e] = addr;
}

static void xfer_bufs_alloc(struct ct_atc *atc)
{
        static const char * const fixed[] = { "default", "buf72", "buf32", "audio" };
        size_t fixed_size[4];

        if (win_loop_frames < 96 || win_loop_frames > 16384)
                win_loop_frames = 960;
        win_loop_frames -= win_loop_frames % 48;
        fixed_size[0] = 4096;
        fixed_size[1] = 72 * 4096;
        fixed_size[2] = 32 * 4096;
        fixed_size[3] = WIN_AUDIO_BYTES;

        for (int i = 0; i < XB_NUM; i++) {
                if (i < XB_PT0) {
                        xfer_buf_size[i] = fixed_size[i];
                        strscpy(xfer_buf_name[i], fixed[i], sizeof(xfer_buf_name[i]));
                } else {
                        xfer_buf_size[i] = 4096;
                        snprintf(xfer_buf_name[i], sizeof(xfer_buf_name[i]), "pt%d", i - XB_PT0);
                }
                xfer_buf_cpu[i] = dma_alloc_coherent(&atc->pci->dev, xfer_buf_size[i], &xfer_buf_dma[i], GFP_KERNEL);
                if (!xfer_buf_cpu[i]) {
                        dev_warn(atc->card->dev, "X-Fi: transport buffer %s not allocated\n", xfer_buf_name[i]);
                        xfer_bufs_free();
                        return;
                }
        }
        /* page tables: everything -> default page, then Windows' known device pages */
        for (unsigned int p = 0; p < 16 * 512; p++)
                pt_set(p, xfer_buf_dma[XB_DEFAULT]);
        if (xfer_full_mem) {
                int n = 0;

                for (int c = 0; c < XF_CHUNKS; c++) {
                        xf_cpu[c] = dma_alloc_coherent(&atc->pci->dev, XF_CHUNK, &xf_dma[c], GFP_KERNEL);
                        if (!xf_cpu[c])
                                break;
                        for (unsigned int k = 0; k < XF_CHUNK / 4096; k++)
                                pt_set(c * (XF_CHUNK / 4096) + k, xf_dma[c] + k * 4096);
                        n++;
                }
                dev_info(atc->card->dev, "X-Fi: transport: %d MB of device pages backed by real memory\n", n);
        }
        if (tank_bar3 && pci_resource_len(atc->pci, 3) >= (TANK_BAR3_LAST + 1) * 4096) {
                resource_size_t bar3 = pci_resource_start(atc->pci, 3);

                for (unsigned int p = TANK_BAR3_FIRST; p <= TANK_BAR3_LAST; p++)
                        pt_set(p, bar3 + (p - 1) * 4096);
                dev_info(atc->card->dev, "X-Fi: transport: device 0x%x-0x%x (tank) -> card memory (BAR3 0x%llx)\n",
                         TANK_BAR3_FIRST << 12, ((TANK_BAR3_LAST + 1) << 12) - 1, (unsigned long long)bar3);
        }
        for (unsigned int k = 0; k < WIN_AUDIO_BYTES / 4096; k++)
                pt_set((WIN_PLAY_VA >> 12) + k, xfer_buf_dma[XB_AUDIO] + k * 4096);
        for (unsigned int k = 0; k < 72; k++)
                pt_set((0x481000 >> 12) + k, xfer_buf_dma[XB_BUF72] + k * 4096);
        for (unsigned int k = 0; k < 32; k++)
                pt_set((0x201000 >> 12) + k, xfer_buf_dma[XB_BUF32] + k * 4096);
        /* audio: silence (dma_alloc_coherent memory is zeroed). winmode_test_tone=1: a 1 kHz S32 stereo test tone
         * instead - the debugging signal that proved the Windows path before any player was involved; any loop of a
         * multiple of 48 frames is seamless (Windows' 960 = the default win_loop_frames). */
        if (!winmode_test_tone)
                return;
        for (unsigned int f = 0; f < WIN_AUDIO_BYTES / 8; f++) {
                ((s32 *)xfer_buf_cpu[XB_AUDIO])[2 * f] = tone_1k[f % 48];
                ((s32 *)xfer_buf_cpu[XB_AUDIO])[2 * f + 1] = tone_1k[f % 48];
        }
}

static ssize_t transport_bufs_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
        int n = 0;

        if (!sysfs_atc || !xfer_buf_cpu[0])
                return sysfs_emit(buf, "none\n");
        for (int i = 0; i < XB_NUM; i++)
                n += sysfs_emit_at(buf, n, "%s 0x%llx %zu\n", xfer_buf_name[i],
                                   (unsigned long long)xfer_buf_dma[i], xfer_buf_size[i]);
        n += sysfs_emit_at(buf, n, "loop 0x%x %u\n", WIN_PLAY_VA, WIN_LOOP_BYTES);
        n += sysfs_emit_at(buf, n, "bar3 0x%llx %llu\n",
                           (unsigned long long)pci_resource_start(sysfs_atc->pci, 3),
                           (unsigned long long)pci_resource_len(sysfs_atc->pci, 3));
        return n;
}

static struct kobj_attribute transport_bufs_attr = __ATTR(transport_bufs, 0444, transport_bufs_show, NULL);

/*
 * transport_mem: host access to the transport buffers' contents (Windows mode: the converter's address list at
 * SRCALBA = device 0x481000 = buf72 lives in memory, not registers). Writes:
 *   "fill NAME BASE"      every 32-bit word <- BASE + its byte offset (marker pattern)
 *   "poke NAME OFF VAL"   one 32-bit word
 *   "peek NAME OFF N"     reading the file then shows N words from OFF
 */
static int xmem_peek_buf = -1;
static size_t xmem_peek_off, xmem_peek_n;

static int xmem_find(const char *name)
{
        for (int i = 0; i < XB_NUM; i++)
                if (xfer_buf_cpu[i] && !strcmp(xfer_buf_name[i], name))
                        return i;
        return -1;
}

static ssize_t transport_mem_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count)
{
        char cmd[8], name[12];
        unsigned long a = 0, b = 0;
        int i, n;
        u32 *w;

        n = sscanf(buf, "%7s %11s %li %li", cmd, name, &a, &b);
        if (n < 3 || (i = xmem_find(name)) < 0)
                return -EINVAL;
        w = xfer_buf_cpu[i];
        if (!strcmp(cmd, "fill")) {
                for (size_t o = 0; o < xfer_buf_size[i]; o += 4)
                        w[o / 4] = (u32)(a + o);
        } else if (!strcmp(cmd, "poke") && n == 4 && a + 4 <= xfer_buf_size[i] && !(a & 3)) {
                w[a / 4] = (u32)b;
        } else if (!strcmp(cmd, "peek") && n == 4 && !(a & 3) && a < xfer_buf_size[i]) {
                xmem_peek_buf = i;
                xmem_peek_off = a;
                xmem_peek_n = min_t(size_t, b, min_t(size_t, 256, (xfer_buf_size[i] - a) / 4));
        } else {
                return -EINVAL;
        }
        return count;
}

static ssize_t transport_mem_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
        int n = 0;

        if (xmem_peek_buf < 0 || !xfer_buf_cpu[xmem_peek_buf])
                return sysfs_emit(buf, "none\n");
        for (size_t k = 0; k < xmem_peek_n; k++)
                n += sysfs_emit_at(buf, n, "%#x %#010x\n", (unsigned int)(xmem_peek_off + 4 * k),
                                   ((u32 *)xfer_buf_cpu[xmem_peek_buf])[xmem_peek_off / 4 + k]);
        return n;
}

static struct kobj_attribute transport_mem_attr = __ATTR(transport_mem, 0600, transport_mem_show, transport_mem_store);

/*
 * regdump (root, read-only binary): file offset = register address, 4 bytes each, 0..0x1FFFFF. Only the areas Windows'
 * start writes are read (+ DSP RAM/core); everything else reads as 0. For comparing
 * the card's real state with Windows' (Entertainment mode debugging, 2026-10-30):
 *   sudo dd if=/sys/kernel/xfi_dsp/regdump of=dump.bin bs=64K
 */
static const u32 regdump_ranges[][2] = {
	{ 0x000000, 0x0C0000 }, { 0x100000, 0x10C000 }, { 0x110000, 0x114A00 }, { 0x130000, 0x13B440 },
	{ 0x140000, 0x15C000 }, { 0x16C000, 0x16D800 }, { 0x198000, 0x19C000 }, { 0x1B0000, 0x1C2000 },
	{ 0x1C5000, 0x1C6000 }, { 0x1C6060, 0x1C6074 }, { 0x1C7000, 0x1C7100 },
};

static bool regdump_readable(u32 reg)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(regdump_ranges); i++)
		if (reg >= regdump_ranges[i][0] && reg < regdump_ranges[i][1])
			return true;
	return false;
}

static ssize_t regdump_read(struct file *f, struct kobject *k, const struct bin_attribute *a, char *buf,
			    loff_t off, size_t count)
{
	struct hw *hw = sysfs_atc ? sysfs_atc->hw : NULL;
	size_t n;

	if (!hw)
		return -ENODEV;
	if (off >= 0x200000)
		return 0;
	count = min_t(size_t, count, 0x200000 - off);
	for (n = 0; n + 4 <= count; n += 4) {
		u32 reg = (u32)(off + n) & ~3u;
		u32 v = regdump_readable(reg) ? dsp_reg_read(hw, reg) : 0;

		memcpy(buf + n, &v, 4);
		if (!(n & 0x3FFF))
			cond_resched();
	}
	return n;
}

static const struct bin_attribute regdump_attr = {
	.attr = { .name = "regdump", .mode = 0400 },
	.size = 0x200000,
	.read = regdump_read,
};

int ct_dsp_fx_sysfs_init(struct ct_atc *atc)
{
        int err;

        /* one card owns /sys/kernel/xfi_dsp and the DSP modes (Codex review 2026-11-29: a second X-Fi overwrote the
         * owner here, its failed kobject_create_and_add then lost the first card's directory, and teardown released DMA
         * buffers through the wrong PCI device). A second card keeps the plain driver. */
        if (sysfs_atc) {
                dev_info(atc->card->dev, "X-Fi: another X-Fi has the DSP interface (/sys/kernel/xfi_dsp) - this card runs the plain driver\n");
                return 0;
        }
        sysfs_atc = atc;
        xfi_kobj = kobject_create_and_add("xfi_dsp", kernel_kobj);
        if (!xfi_kobj) {
                sysfs_atc = NULL;
                return -ENOMEM;
        }

        if (atc->chip_type == ATC20K2 && ct_wm20k2_init(atc, xfi_kobj))
                dev_warn(atc->card->dev, "X-Fi: 20K2 Windows-mode test (winmode20k2) not available\n");
        if (atc->chip_type == ATC20K1) {
                xfer_bufs_alloc(atc);
                if (sysfs_create_file(xfi_kobj, &transport_bufs_attr.attr))
                        dev_warn(atc->card->dev, "X-Fi: transport_bufs sysfs file not created\n");
                if (sysfs_create_file(xfi_kobj, &transport_mem_attr.attr))
                        dev_warn(atc->card->dev, "X-Fi: transport_mem sysfs file not created\n");
                if (sysfs_create_bin_file(xfi_kobj, &regdump_attr))
                        dev_warn(atc->card->dev, "X-Fi: regdump sysfs file not created\n");
                if (ct_winmode_init(atc, xfi_kobj))
                        dev_warn(atc->card->dev, "X-Fi: Windows mode (winmode) not available\n");
        }
        /* reg_access last, after the chip's backend is set up (Codex recheck CA749EBF #1: a Titanium write before
         * ct_wm20k2_init reached its lock uninitialised); removed first in ct_dsp_fx_sysfs_free */
        err = sysfs_create_file(xfi_kobj, &reg_access_attr.attr);
        if (err)
                dev_warn(atc->card->dev, "X-Fi: reg_access sysfs file not created (%d)\n", err);
        return 0;
}

void ct_dsp_fx_sysfs_free(struct ct_atc *atc)
{
        if (!atc || atc != sysfs_atc)
                return;			/* not the owner: nothing of ours belongs to this card */
        if (xfi_kobj) {
                /* reg_access first: removing it waits for a write in progress, so none runs while the backend goes (Codex
                 * recheck CA749EBF #1) */
                sysfs_remove_file(xfi_kobj, &reg_access_attr.attr);
                /* only the backend this card's chip initialized (Codex final B1, 2026-11-30: ct_winmode_free on a Titanium
                 * locked wm.lock, which only ct_winmode_init sets up) */
                if (atc->chip_type == ATC20K2)
                        ct_wm20k2_free(xfi_kobj);
                if (atc->chip_type == ATC20K1)
                        ct_winmode_free(xfi_kobj);
                sysfs_remove_file(xfi_kobj, &transport_mem_attr.attr);
                sysfs_remove_bin_file(xfi_kobj, &regdump_attr);
                sysfs_remove_file(xfi_kobj, &transport_bufs_attr.attr);
                kobject_put(xfi_kobj);
                xfi_kobj = NULL;
        }
        for (int i = 0; i < 6; i++) {
                if (sysfs_bar[i] && sysfs_atc)
                        pci_iounmap(sysfs_atc->pci, sysfs_bar[i]);
                sysfs_bar[i] = NULL;
        }
        /* stop the card's bus mastering (transport off, PLL off - as suspend) before its buffers go: after the DSP halt
         * the converters kept fetching (address lists, loops) from freed memory = IOMMU faults on every reload, and they
         * resumed at the old addresses when the next driver enabled the device (hundreds of IOMMU faults per reload since
         * 2026-10-28; with this + hw_card_start's transport off: 0-1). Suspected (not proven) to be what twice left the
         * playback converter running past its loop, silent until a power-off (2026-11-11, 2026-11-20). */
        /* 20K1 only (2026-11-27): on the 20K2 card_stop switches the PLL off, and without the reset of a suspend the
         * next probe (rmmod + modprobe) finds a chip without clock - its register reads no longer complete, the PCIe
         * switch stalls, the PC hangs (Titanium dev test, 23:16). The 20K2 path has no transport buffers to protect. */
        if (sysfs_atc && sysfs_atc->chip_type == ATC20K1 && sysfs_atc->hw && sysfs_atc->hw->card_stop) {
                sysfs_atc->hw->card_stop(sysfs_atc->hw);
                usleep_range(2000, 3000);
        }
        xfer_bufs_free();
        sysfs_atc = NULL;
}
