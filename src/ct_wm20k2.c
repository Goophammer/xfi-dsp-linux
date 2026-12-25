// SPDX-License-Identifier: GPL-2.0-only
/*
 * ct_wm20k2.c - X-Fi Titanium (20K2) Windows-mode TEST, milestone 1 (2026-11-27): does the DSP run our firmware?
 *
 * The 20K2 runs the same DSP code as the 20K1 with the same DSP memory layout (X/Y data, program 0x80000-0xbffff, GP at the
 * same offsets; mixer/parameters/SRC/COEF 0x10000 lower; analysis/ti20k2/NOTES_221212.txt). Windows (ha20x22k.sys 2.17)
 * hands the program to the chip's embedded ARC CPU as a DMA write list, but it also writes the program window directly
 * (the 0xbffe0 end stub), so direct writes should load it too. This test replays a 20K1 Windows-mode firmware converted
 * to 20K2 addresses (analysis/tools/fw_20k1_to_20k2.py: only WRITE, DELAY, WAITZ, WAITEQ) and reports how many of the
 * DSP's handshakes answered - the same waits that make the 20K1 start reliable (X 0x4FA9.. idle words, kernel command
 * mailbox 0x1458.. = 2). No sound path yet (milestone 2: the playback stream through the 20K2's VMEM), no controls.
 *
 *   firmware:  /lib/firmware/ctxfi/xfi20k2-dsp-<mode>.bin (hp, ent51; build.sh / src/fw_20k1_to_20k2.py)
 *   start:     echo load > /sys/kernel/xfi_dsp/winmode20k2      (result in dmesg and: cat /sys/kernel/xfi_dsp/winmode20k2)
 *   stop DSP:  echo halt > /sys/kernel/xfi_dsp/winmode20k2
 *   milestone 3 prep: echo stream > ...   the same loop silent, fed by ALSA device 6 (ct_w2play.c)
 *   milestone 2: echo tone > ...   375 Hz on front L/R through the firmware's playback converter (8 ch, converter 220 for hp),
 *              its address list + loop mapped into the 20K2's VMEM; echo stop > ... turns the converters off
 *
 * Safety: every 4096 ops the card's PCI vendor/device ID is read from config space; all-ones (the card stopped answering,
 * as in the 2026-11-27 passthrough crashes) aborts at once. More than 100 timed-out handshakes abort too (on the 20K1
 * that is a bad load).
 */
#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/fixp-arith.h>
#include <linux/firmware.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/pci.h>
#include <linux/stdarg.h>
#include <linux/sysfs.h>
#include <linux/unaligned.h>
#include <sound/core.h>
#include "ctatc.h"
#include "cthw20k2.h"
#include "ctvmem.h"
#include "ct_wm20k2.h"
#include "ct_winmode.h"
#include "ct_w2fx.h"

/*
 * Modes (2026-11-29): one firmware per mode, ctxfi/xfi20k2-dsp-<mode>.bin. 'echo mode ent51 > winmode20k2' loads
 * another mode IN the running driver - the second-load path (no unload: a module reload needs a power cycle of the 20K2), the
 * firmware's controls replace the old set (ct_w2fx.c). The status line ends with ' (mode <name>)' once a load finished.
 */
/*
 * Default: the tested SB0880 0043 rev 03/04 with T=0, S=5. Other SB0880 IDs/revisions
 * require opt-in. A separate opt-in permits the strap-selected RAM settings recovered
 * from the XP 2.17 HAL (88ca4-88de1), still only on a known cold controller.
 * T=1 has a different PLL path and is excluded. Other model families need I/O
 * qualification as well as RAM qualification.
 */
static bool w2_any_board;
module_param(w2_any_board, bool, 0444);
MODULE_PARM_DESC(w2_any_board, "20K2 Windows mode: log candidate DDR settings on unqualified boards (diagnostic only)");
/*
 * Read-only marker for xfi_dsp_install.sh reload (Codex recheck 01ED0EB1 'reloading older development modules'): this build
 * stops the card safely when it unloads (card stop + DSP halt + DMA users off before the buffers go; the Codex final review
 * fixes). The installer unloads a running driver only when it shows this; older builds (w2_mode and winmode20k2 exist there
 * too) get 'reboot instead' before any sound stops.
 */
static bool w2_safe_unload = true;
module_param(w2_safe_unload, bool, 0444);
MODULE_PARM_DESC(w2_safe_unload, "marker: this driver build unloads safely (read by xfi_dsp_install.sh reload)");
/* test only (Codex recheck 0C0C71FE #1: 'exercise a refused cold start and a refused switch'): the next loads read the card RAM
 * controller as in an unknown state - they are refused before the takeover; nothing is written. 0 = normal */
static bool w2_test_ddr_refuse;
module_param(w2_test_ddr_refuse, bool, 0644);
MODULE_PARM_DESC(w2_test_ddr_refuse, "20K2 test: treat the card RAM controller state as unknown (loads refused, nothing written)");
static bool w2_force_board;
module_param(w2_force_board, bool, 0444);
MODULE_PARM_DESC(w2_force_board, "20K2 Windows mode on other SB0880 boards (1102:0041-0046, 0048, any revision) with the "
		 "qualified RAM straps (T=0 S=5) - untested, at your own risk");
static bool w2_adaptive_ram;
module_param(w2_adaptive_ram, bool, 0444);
MODULE_PARM_DESC(w2_adaptive_ram, "20K2 experimental strap-selected DDR on SB0880 (requires w2_force_board=1, T!=1, S=1..5)");
static char w2_mode[16] = "hp";
module_param_string(w2_mode, w2_mode, sizeof(w2_mode), 0644);
MODULE_PARM_DESC(w2_mode, "20K2 Windows mode: the mode the next 'load' takes: ctxfi/xfi20k2-dsp-<mode>.bin (hp, ent51)");

/* daily use (2026-11-28): after a successful load the firmware's playback stream runs at once (a silent loop that ALSA
 * device 6 fills), so PipeWire can play without anyone writing 'stream' */
static bool w2_autostream = true;
module_param(w2_autostream, bool, 0644);
MODULE_PARM_DESC(w2_autostream, "20K2 Windows mode: start the playback stream (ALSA device 6) after each DSP load");

/* after a resume the load waited for nothing: it began before the kernel's resume had even ended, right after the plain re-init
 * reset the ADC and the I2S clocks - and the DSP's mix carried a constant -72 dB pattern (23.4 kHz + 6/12/18 kHz + 144 Hz, a
 * faint buzz) until reboot, while a boot (which waits for udev + 1 s, xfi-ti-daily.sh) is digital silence (2026-11-28) */
static unsigned int w2_resume_settle_ms = 1500;
module_param(w2_resume_settle_ms, uint, 0644);
MODULE_PARM_DESC(w2_resume_settle_ms, "20K2 Windows mode: wait this long after a resume before loading the DSP again");
#define OP_WRITE	1
#define OP_DELAY	2
#define OP_WAITZ	5
#define OP_WAITEQ	6
#define WAIT_MS		200
#define MAX_TIMEOUTS	100

static struct {
	struct ct_atc *atc;
	struct task_struct *thread;
	struct mutex lock;
	char msg[320];
	char keep[320];			/* thread_fn: the running mode's status while a new load is checked */
	char note[200];			/* the latest load refused while a mode ran on (w2_show appends it; one, the newest) */
	bool busy;
	u32 stream;			/* firmware header: playback converter | channels << 16 (0 = none) */
	u32 cap;			/* firmware header +0x1c: recording converter | channels << 16 (0 = none; channels 0 = 2) */
	u32 run_cap;			/* the recording converter the card runs (set up by the last load) */
	bool loaded;			/* a load finished */
	bool had_load;			/* this instance attempted card RAM calibration */
	bool ddr_ready;			/* calibration completed successfully in this instance */
	bool owned;			/* this instance took the chip over (freeze, GIE 0) at least once: unload undoes the DSP */
	bool want_dsp;			/* a load was asked for and no 'halt' since: every resume loads again (Codex B5) */
	bool suspended;			/* between suspend and resume: sysfs commands refused */
	u64 ram_bytes;			/* usable upper bound: strap capacity clamped to BAR4 */
	bool board_ok;
	bool board_forced;
	bool adaptive_ram;		/* replace the firmware's legacy DDR prelude */
	u8 ram_type, ram_size;
	u32 ddr_base;
	char fw_name[48];		/* the file this load takes (start_load, from w2_mode) */
	char mode[16], mode_loaded[16];
	/* milestone 2 'tone': address list + loop in one coherent buffer, mapped into the 20K2's VMEM */
	void *tone_cpu;
	dma_addr_t tone_dma;
	u32 tone_src, tone_ch;
	/* the running loop, published for the 20K2 playback device (ct_w2play.c) - under loop_lock (its hrtimer is softirq) */
	spinlock_t loop_lock;
	u32 *pub_loop, pub_sa, pub_la, pub_ch, pub_src;
	u32 *pub_cap, pub_cap_src, pub_cap_ch;	/* the recording loop (CAP_SA..CAP_LA), NULL = none - for ct_w2rec.c */
	bool resume_load;		/* the DSP ran before a suspend: load it again after the resume */
	bool settle;			/* this load follows a resume: wait w2_resume_settle_ms first */
	bool settle_was;		/* (for the register snapshot's label) */
} w2;

static u32 rd(u32 reg) { return ct20k2_reg_read(w2.atc->hw, reg); }
static u32 w2_mbox;		/* the DSP kernel's command box that comes next (4, used in turn; the load's waits tell which) */
static void wr(u32 reg, u32 val) { ct20k2_reg_write(w2.atc->hw, reg, val); }

static bool card_gone(void)
{
	u32 id = 0;

	pci_read_config_dword(w2.atc->pci, 0, &id);
	return id == 0xffffffff;
}

static void set_msg(const char *fmt, ...)
{
	va_list ap;

	mutex_lock(&w2.lock);
	va_start(ap, fmt);
	vsnprintf(w2.msg, sizeof(w2.msg), fmt, ap);
	va_end(ap);
	mutex_unlock(&w2.lock);
	dev_info(w2.atc->card->dev, "X-Fi 20K2 DSP: %s\n", w2.msg);
}

/* as ct_winmode.c wm_halt_dsp (GP registers, the same offsets on the 20K2) */
static void halt_dsp(void)
{
	static const u32 dbg[] = { 0x102E30, 0x104E30, 0x106E30, 0x100E30 };
	u32 e;

	for (u32 cb = 0x100000; cb <= 0x106000; cb += 0x2000) {
		wr(cb + 0xEE4, 0);
		wr(cb + 0xD60, 0);
		wr(cb + 0xD68, 0);
	}
	msleep(50);
	e = (rd(0x100E30) & 0xFFFF) | 0x3CF0;
	for (unsigned int i = 0; i < ARRAY_SIZE(dbg); i++) {
		wr(dbg[i], e | 1);
		usleep_range(5000, 6000);
		wr(dbg[i], e | 0x10);
		usleep_range(5000, 6000);
	}
}

/*
 * Clean slate before every load (2026-11-28; the 20K1 path's hw_srcs_off + hw_tank_scan_clear): a resume is a PCI PM reset, and the
 * chip keeps what is in its SRAM across it - converters still configured and running, the tank's (delay engine's) scan entries -
 * while our firmware never touches converters it doesn't use and enables the tank (TKSQ, op ~17k) long before it rewrites the scan
 * entries (op ~235k). After a resume the DSP's mix carried a constant -72 dB pattern (23.4 kHz, 6/12/18 kHz) through any number
 * of reloads, a cold boot is digital silence. The DSP must be halted. Converters still running are logged first (diagnosis).
 */
#define TKSCCTL2	0x114000		/* tank scan entries: CTL 0x114000-0x11403c, ADR 0x114100.., DATAX 0x114800-0x1149fc */
#define TKSCADR2	0x114100
#define TKSCDATAX2	0x114800
static bool clean_slate(void)
{
	char list[160];
	u32 run = 0, len = 0;

	list[0] = 0;
	for (u32 n = 0; n < 256; n++) {
		u32 ctl = rd(0x1A0000 + n * 0x100);

		if (ctl == 0xFFFFFFFF)
			return false;		/* the card stopped answering: nothing to clean, stop (Codex B6) */
		if (!ctl)
			continue;
		run++;
		if (len < sizeof(list) - 16)
			len += scnprintf(list + len, sizeof(list) - len, " %u:%#x", n, ctl);
		usleep_range(20, 40);
	}
	for (u32 n = 0; n < 256; n++)
		wr(0x1A0000 + n * 0x100, 0);
	udelay(100);
	for (int k = 0; k < 20; k++)		/* as Windows: 20 times, then the scan data once */
		for (u32 i = 0; i < 16; i++) {
			wr(TKSCCTL2 + 4 * i, 0);
			wr(TKSCADR2 + 4 * i, 0);
		}
	for (u32 a = TKSCDATAX2; a < TKSCDATAX2 + 0x200; a += 4)
		wr(a, 0);
	dev_info(w2.atc->card->dev, "X-Fi 20K2: clean slate before the load: %u converters were running%s%s\n",
		 run, run ? ":" : "", list);
	return true;
}

/*
 * The unused audio inputs OFF, as after a boot (2026-11-28, 'buzz after resume' ROOT CAUSE): boot vs resume differed in the audio-I/O
 * enables only - after the probe the I/O channels 1-3 (TX_CTL/RX_CTL 0x1b5440.. + 0x40 * ch) and the I2S receivers 5-7 (RX_CTL
 * 0x1b5550/5590/55d0) have bit 0 (enable) clear; the plain resume's re-init sets bit 0 on every channel and nothing clears it again.
 * Switched-on receivers with nothing connected deliver random bits that follow electrical noise (the GPU's load), the DSP firmware
 * reads them into its mix (-72 dB, through any reload: the firmware never writes these). Only bit 0 of exactly those, raw.
 *
 * The plain driver's clock trackers (RX_SRT_CTL) off too (2026-12-22, 'S/PDIF In records chopped' ROOT CAUSE, proven on the card):
 * a tracker writes the measured rate of its receiver into two converters. The plain driver's mic route (ctatc.c atc_connect_dai)
 * leaves receiver 4's at 0x11010203 = converters 2/3, the ones S/PDIF In uses (ct_w2fx.c spdif_rx_start, as Windows): two trackers
 * took turns on one pair. Receiver 0's is at converters 0/1 then, which bring the S/PDIF OUTPUT to 48 kHz at a fixed rate. In the
 * DSP modes only S/PDIF In needs a tracker and sets its own; the mic's converters (18, 24, 25) have a fixed rate. Windows has
 * none on any I2S receiver.
 *
 * And the four analog outputs ON (TX_CTL of the I2S ports 4-7 = front, center/sub, rear, side; 2026-12-23): the plain driver's
 * mixer switches decide which ones run ('Center/LFE' and 'Side' off = bit 0 clear), so in the 5.1 mode the center/sub jack was
 * silent with those saved as off (heard on the card, user) - and the plain mixer is hidden while the DSP runs. Windows has all
 * four on in every mode; what plays on them is the firmware's output map.
 */
static void io_quiet(void)
{
	static const u32 regs[] = { 0x1B5440, 0x1B5450, 0x1B5480, 0x1B5490, 0x1B54C0, 0x1B54D0, 0x1B5550, 0x1B5590, 0x1B55D0 };
	char b[160];
	u32 len = 0;

	b[0] = 0;
	for (u32 i = 0; i < ARRAY_SIZE(regs); i++) {
		u32 v = rd(regs[i]);

		if (v == 0xFFFFFFFF || !(v & 1))
			continue;
		wr(regs[i], v & ~1u);
		len += scnprintf(b + len, sizeof(b) - len, " %x", regs[i]);
	}
	if (len)
		dev_info(w2.atc->card->dev, "X-Fi 20K2: unused audio inputs switched off (as after a boot):%s\n", b);
	b[0] = 0;
	len = 0;
	for (u32 ch = 0; ch < 8; ch++) {
		u32 a = 0x1B5420 + 0x40 * ch, v = rd(a);

		if (v == 0xFFFFFFFF || !v)
			continue;
		wr(a, 0);
		len += scnprintf(b + len, sizeof(b) - len, " %u (%x)", ch, v);
	}
	if (len)
		dev_info(w2.atc->card->dev, "X-Fi 20K2: the plain driver's clock trackers switched off: receiver%s\n", b);
	b[0] = 0;
	len = 0;
	for (u32 ch = 4; ch < 8; ch++) {
		u32 a = 0x1B5400 + 0x40 * ch, v = rd(a);

		if (v == 0xFFFFFFFF || (v & 1))
			continue;
		wr(a, v | 1);
		len += scnprintf(b + len, sizeof(b) - len, " %u", ch);
	}
	if (len)
		dev_info(w2.atc->card->dev, "X-Fi 20K2: analog outputs switched on (off in the plain mixer): port%s\n", b);
}

static int run(const __le32 *p, u32 n, bool halt)
{
	struct device *dev = w2.atc->card->dev;
	unsigned int spacing_us = ct_winmode_spacing_us();
	u32 waits = 0, timeouts = 0, mb = 0, mb_to = 0;
	u64 slept = 0;
	ktime_t t0 = ktime_get();

	if (halt)
		halt_dsp();
	for (u32 i = 0; i < n; i++, p += 2) {
		u32 w0 = le32_to_cpu(p[0]), w1 = le32_to_cpu(p[1]), arg = w0 & 0x0FFFFFFF;

		switch (w0 >> 28) {
		case OP_WRITE:
			wr(arg, w1);
			break;
		case OP_DELAY:			/* only the pauses the firmware marks as needed (fw_blob keep_pauses) */
			if (arg & 1) {
				w1 = min(w1, 1000000u);
				slept += w1;
				usleep_range(w1, w1 + w1 / 8 + 1);
			}
			break;
		case OP_WAITEQ: {
			ktime_t end = ktime_add_ms(ktime_get(), WAIT_MS);

			if (arg >= 0x1458 && arg <= 0x1488 && !((arg - 0x1458) & 0xF))
				w2_mbox = ((arg - 0x1458) / 0x10 + 1) & 3;	/* the box after this one is next (ct_wm20k2_task) */
			mb++;
			while (rd(arg) != w1)
				if (ktime_after(ktime_get(), end)) {
					if (mb_to < 4)
						dev_info(dev, "X-Fi 20K2 test: mailbox timeout at op %u/%u: %#x = %#x (want %#x)\n",
							 i, n, arg, rd(arg), w1);
					mb_to++;
					break;
				}
			break;
		}
		case OP_WAITZ: {
			ktime_t end = ktime_add_ms(ktime_get(), WAIT_MS);
			bool busy = true;

			waits++;
			while (busy) {
				busy = false;
				for (u32 k = 0; k < w1 && !busy; k++)
					busy = rd(arg + 4 * k) != 0;
				if (busy && ktime_after(ktime_get(), end)) {
					if (timeouts < 4)
						dev_info(dev, "X-Fi 20K2 test: handshake timeout #%u at op %u/%u: %#x..: %#x %#x %#x %#x\n",
							 timeouts + 1, i, n, arg, rd(arg), rd(arg + 4), rd(arg + 8), rd(arg + 12));
					timeouts++;
					break;
				}
			}
			if (timeouts > MAX_TIMEOUTS) {
				set_msg("ABORTED at op %u/%u: %u of %u idle handshakes timed out (DSP not running the firmware?)",
					i, n, timeouts, waits);
				return -EAGAIN;
			}
			break;
		}
		default:
			set_msg("bad opcode %u at op %u", w0 >> 28, i);
			return -EINVAL;
		}
		if (spacing_us)
			udelay(spacing_us);
		if (!(i & 0xFFF)) {
			if (card_gone()) {
				set_msg("ABORTED at op %u/%u: the card reads all-ones (stopped answering)", i, n);
				return -EIO;
			}
			cond_resched();
			if (kthread_should_stop()) {
				set_msg("stopped at op %u/%u", i, n);
				return -EINTR;
			}
		}
	}
	set_msg("done: %u ops in %lld ms (pauses %llu ms); idle handshakes %u, timed out %u; mailbox waits %u, timed out %u; spacing %u us",
		n, ktime_ms_delta(ktime_get(), t0), slept / 1000, waits, timeouts, mb, mb_to, spacing_us);
	return 0;
}


/* ---- milestone 2: a test tone through the firmware's playback converter ----------------------------------------- */
#define SRC2_BASE(n)	(0x1A0000 + (n) * 0x100)	/* the 20K1's 0x1B0000 + n * 0x100, 0x10000 lower */
#define SRCALBA2	0x1A002C			/* converter address list base (device address), 20K1 0x1B002C */
/* per-requester VMEM refresh (0 = drop its cached translations?): Windows writes 0x1c05ec = 0 (converter 94, its playback)
 * thousands of times while playing, 0x1c0dec (converter 222) at every recording start, 0x1c110c (requester 0x110, the tank)
 * before each pool setup (Codex) - 0x1c000c + 16 * requester */
#define REQ_REFRESH(n)	(0x1C000C + 16 * (n))
#define ALIST_PAGES	4				/* the list is indexed by converter: n * 64 bytes, 8 entries each */
#define LOOP_PAGES	8				/* 8 ch x S32 x 1024 frames */
#define CAP_PAGES	2				/* the recording loop: 960 frames x 2 ch S32 = 0x1e00 bytes + padding */
#define TONE_PAGES	(ALIST_PAGES + LOOP_PAGES + CAP_PAGES)
/* the recording writer's loop: fw_20k1_to_20k2.py relocates the firmware's own CA/SA/LA writes for converter 157 here
 * (2026-11-28, Codex codex_port/REPORT.md Part B); it must be mapped and its list records filled BEFORE the load */
#define CAP_SA		(VC_VA_LIST + (ALIST_PAGES + LOOP_PAGES) * PAGE_SIZE)	/* 0x081af000 */
#define CAP_BYTES	0x1E00
#define CAP_IP		0x1A142C		/* converter interrupt-pending group of 157 (bit 29), 20K1 0x1b142c */

/*
 * ---- Windows-mode device address space (2026-11-28, from Codex's analysis: ~/xfi_project_codex/analysis/ti20k2/codex_tank) --
 * Windows (XP, 2.17) runs the 20K2's VMEM with 32-bit entries (VMEM_CTL 0x80000c0f), 64 roots of 1024 entries = 4 MB each:
 * roots 0-31 are page tables IN CARD RAM (BAR4 + 0x1000 * (i + 1)), root 0 mapping the DSP's delay-engine pools ("tank",
 * TKPB/TKBS 0x113004-0x113014) to 2 MB of card RAM, everything else of the low half to a scratch page (BAR4 + 0); roots 32-63
 * are host tables (its ARC ring at device 0x08000000, the converter address list at 0x081a3000, audio buffers).
 * The plain Linux driver uses ONE table (64-bit entries, 2 MB) in all 64 roots - the 1st tone tests put their list at device
 * 0 and their loop at 0x4000, i.e. inside our firmware's tank (0x1000-0x201000): the delay engine wrote over them.
 * Here: our 20K1 firmware keeps its tank bases (0x1000 / 0x101000, card-tested), so root 0 entries 1..512 -> card RAM, entry 0
 * scratch (Codex's 'isolating' variant). Our list + loop go to root 32 at Windows' own addresses.
 */
#define VC_BAR4_SCRATCH	0x0				/* BAR4 offsets */
#define VC_BAR4_TABLES	0x1000				/* 32 table pages */
#define VC_BAR4_TANK	0x21000				/* 2 MB of delay-engine memory */
#define VC_BAR4_END	0x221000
#define VC_TANK_FIRST	1				/* root 0 entries 1..512 = device 0x1000-0x201000 */
#define VC_TANK_PAGES	512
#define VC_VA_LIST	0x081A3000			/* root 32 = device 0x08000000-0x083fffff */
#define VC_ROOT32_VA	0x08000000
#define VMEM_PTPAL2(i)	(0x1C6300 + 16 * (i))
#define VMEM_PTPAH2(i)	(0x1C6304 + 16 * (i))
#define VMEM_CTL2	0x1C7000

/* The native HAL selects the controller base from T and S, not the PCI
 * subsystem. Only non-T=1 RAM types are admitted: Linux already set the PLL,
 * whereas Windows skips its PLL path for T=1. S=0 cannot fit our VMEM layout.
 */
static u32 w2_ddr_cold(unsigned int s)
{
	return s < 4 ? 0xFBE76520u : 0xFBE76640u;
}
static u32 w2_ddr_base(unsigned int t, unsigned int s)
{
	if (t > 3 || t == 1 || s < 1 || s > 5)
		return 0;
	return s < 4 ? 0x1DC7E520 : 0x1DC7E640;
}

/*
 * Boards that load without an opt-in: the ones whose RAM settings are known to work, each with exactly the straps (T, S) seen
 * on it - another board, revision or RAM fit needs w2_force_board. 0043 rev 03: tested here (rev 04: the same settings);
 * 0042 rev 04 with S=3: GitHub issue #10 (2026-12-22), calibrated and playing with the strap-selected settings.
 */
static bool w2_board_known(u32 vendor, u32 device, u32 revision, unsigned int t, unsigned int s)
{
	if (vendor != 0x1102 || t != 0)
		return false;
	if (device == 0x0043)
		return (revision == 3 || revision == 4) && s == 5;
	return device == 0x0042 && revision == 4 && s == 3;
}

/* the SB0880 family (as ctatc.c subsys_20k2_list): may be tried with w2_force_board. 0047 is in no Creative package. */
static bool w2_board_sb0880(u32 vendor, u32 device)
{
	return vendor == 0x1102 && ((device >= 0x0041 && device <= 0x0046) || device == 0x0048);
}

static bool w2_ram_fits(struct pci_dev *pci, u64 bytes)
{
	u64 bus = pci_bus_address(pci, 4);
	unsigned long flags = pci_resource_flags(pci, 4);

	return bytes >= VC_BAR4_END && (flags & IORESOURCE_MEM) &&
	       !(flags & IORESOURCE_UNSET) && bus <= U32_MAX - VC_BAR4_END;
}

/* Recheck the straps and reachable aperture before every takeover. */
static int w2_ram_check(void)
{
	struct pci_dev *pci = w2.atc->pci;
	u32 st = rd(0x1B70B0), sz = rd(0x1B9014);

	if (st == U32_MAX || sz == U32_MAX || card_gone())
		return -ENODEV;
	if (((st >> 4) & 3) != w2.ram_type || (sz & 7) != w2.ram_size ||
	    w2_ddr_base(w2.ram_type, w2.ram_size) != w2.ddr_base ||
	    !w2_ram_fits(pci, min_t(u64, pci_resource_len(pci, 4),
				    (2ULL << 20) << w2.ram_size)))
		return -EINVAL;
	return 0;
}

/* Read-only inventory, including on boards that will never run the DSP. */
static bool w2_ddr_read(u32 state[5])
{
	if (card_gone())
		return false;
	for (unsigned int i = 0; i < 5; i++) {
		state[i] = rd(0x1B8000 + 4 * i);
		if (state[i] == U32_MAX)
			return false;
	}
	return true;
}

/*
 * New RAM profiles only. Reuse the engine sequence from the validated
 * prelude, but use live DDR pulse values (as in the HAL's PLL-stage RMWs)
 * and the strap-specific calibration words. Do NOT change the Linux PLL.
 * The exact cold word is known only on the tested board: accepting it on an
 * opted-in board is experimental. Never run this on a warm controller.
 */
static int w2_ddr_adaptive_start(const __le32 *ops)
{
	u32 state[5], base = w2.ddr_base;
	unsigned int spacing = ct_winmode_spacing_us();

	halt_dsp();
	if (!w2_ddr_read(state))
		return -ENODEV;
	if (state[0] != w2_ddr_cold(w2.ram_size)) {
		set_msg("card RAM controller changed state (%#x) - calibration refused", state[0]);
		return -EAGAIN;
	}
	for (unsigned int i = 0; i < 19; i++) {
		u32 reg = le32_to_cpu(ops[2 * i]) & 0x0FFFFFFF;
		u32 val = le32_to_cpu(ops[2 * i + 1]);

		if (kthread_should_stop())
			return -EINTR;
		if (card_gone())
			return -ENODEV;
		switch (i) {
		case 0: val = state[0] | 0x1000; break;
		case 1:
			val = rd(reg);
			if (val == U32_MAX)
				return -ENODEV;
			val &= ~0x1000u;
			break;
		case 2:
			state[4] = rd(reg);
			if (state[4] == U32_MAX)
				return -ENODEV;
			val = state[4] | 0x02000000;
			break;
		case 3: val = state[4] & ~0x02000000u; break;
		case 4:
			state[2] = rd(reg);
			if (state[2] == U32_MAX)
				return -ENODEV;
			val = (state[2] & ~0x3F80u) | 0x100;
			break;
		case 5: val = state[2]; break;
		case 12: val = base; break;
		case 13: val = base | 0xC; break;
		case 18:
			/* Native HAL delays before starting calibration. The exact
			 * helper units are unknown; allow a bounded 4 ms pause here.
			 */
			usleep_range(4000, 5000);
			if (kthread_should_stop())
				return -EINTR;
			if (card_gone())
				return -ENODEV;
			val = base | 0x8000000D;
			break;
		}
		wr(reg, val);
		if (spacing)
			udelay(spacing);
	}
	return 0; /* caller must observe exact done word BEFORE any BAR4 access */
}

static struct {
	void __iomem *bar4;
	u32 bar4_bus;
	u32 *t32, *tall, *scr;				/* host: root 32's table, the all-scratch table, scratch page */
	dma_addr_t t32_dma, tall_dma, scr_dma;
	bool on;
} vc;

static bool dma32(dma_addr_t a)
{
	return !upper_32_bits(a);
}

/*
 * Our VMEM entries are 32 bits (Windows' format), but the plain driver gives the card a 64-bit DMA mask (cthw20k2.c
 * hw_card_start, at every start and resume). 2026-11-30: with the IOMMU off (a BIOS reset) dma_alloc_coherent handed out
 * RAM at 0x112b74000.. and the DSP start failed; with the IOMMU on it had only happened to give 32-bit addresses. So the
 * coherent mask goes to 32 bits right before each of our allocations (streaming DMA keeps its 64-bit mask).
 */
static void dma32_coherent(struct device *d)
{
	if (dma_set_coherent_mask(d, DMA_BIT_MASK(32)))
		dev_warn(d, "X-Fi 20K2 DSP: no 32-bit coherent DMA - buffers may land above 4 GB\n");
}

static void vc_free(void)
{
	struct device *d = &w2.atc->pci->dev;

	if (vc.t32)
		dma_free_coherent(d, PAGE_SIZE, vc.t32, vc.t32_dma);
	if (vc.tall)
		dma_free_coherent(d, PAGE_SIZE, vc.tall, vc.tall_dma);
	if (vc.scr)
		dma_free_coherent(d, PAGE_SIZE, vc.scr, vc.scr_dma);
	if (vc.bar4)
		pci_iounmap(w2.atc->pci, vc.bar4);
	memset(&vc, 0, sizeof(vc));
}

/* the plain driver's VMEM (cthw20k2.c hw_trn_init): its one table in all 64 roots, 64-bit entries on a 64-bit kernel */
static void vc_restore(void)
{
	u64 ptp;

	if (!vc.on)
		return;
	ptp = w2.atc->vm->get_ptp_phys(w2.atc->vm, 0);
	for (u32 i = 0; i < 64; i++) {
		wr(VMEM_PTPAL2(i), lower_32_bits(ptp));
		wr(VMEM_PTPAH2(i), upper_32_bits(ptp));
	}
	wr(VMEM_CTL2, 0x80000C0F | (sizeof(void *) == 8 ? 3 << 8 : 0));
	vc.on = false;
	vc_free();
}

static int vc_setup(void)
{
	struct pci_dev *pci = w2.atc->pci;
	struct device *d = &pci->dev;
	u64 bus = pci_bus_address(pci, 4);

	if (vc.on)
		return 0;
	if (pci_resource_len(pci, 4) < VC_BAR4_END || upper_32_bits(bus + VC_BAR4_END)) {
		set_msg("VMEM: BAR4 too small or above 4 GB (%#llx, %llu bytes)", bus, (u64)pci_resource_len(pci, 4));
		return -ENODEV;
	}
	vc.bar4 = pci_iomap_range(pci, 4, 0, VC_BAR4_END);
	dma32_coherent(d);
	vc.scr = dma_alloc_coherent(d, PAGE_SIZE, &vc.scr_dma, GFP_KERNEL);
	vc.tall = dma_alloc_coherent(d, PAGE_SIZE, &vc.tall_dma, GFP_KERNEL);
	vc.t32 = dma_alloc_coherent(d, PAGE_SIZE, &vc.t32_dma, GFP_KERNEL);
	if (!vc.bar4 || !vc.scr || !vc.tall || !vc.t32) {
		vc_free();
		set_msg("VMEM: out of memory / BAR4 not mappable");
		return -ENOMEM;
	}
	if (!dma32(vc.scr_dma) || !dma32(vc.tall_dma) || !dma32(vc.t32_dma)) {
		set_msg("VMEM: host pages above 4 GB (%pad %pad %pad) - 32-bit entries can't reach them",
			&vc.scr_dma, &vc.tall_dma, &vc.t32_dma);
		vc_free();
		return -ERANGE;
	}
	vc.bar4_bus = (u32)bus;
	/* card RAM: scratch + tank zeroed, 32 tables all -> scratch, root 0 entries 1..512 -> the tank */
	memset_io(vc.bar4, 0, VC_BAR4_END);
	for (u32 t = 0; t < 32; t++)
		for (u32 e = 0; e < 1024; e++)
			iowrite32(vc.bar4_bus + VC_BAR4_SCRATCH, vc.bar4 + VC_BAR4_TABLES + t * 0x1000 + e * 4);
	for (u32 j = 0; j < VC_TANK_PAGES; j++)
		iowrite32(vc.bar4_bus + VC_BAR4_TANK + j * 0x1000, vc.bar4 + VC_BAR4_TABLES + (VC_TANK_FIRST + j) * 4);
	(void)ioread32(vc.bar4 + VC_BAR4_TABLES);	/* the card RAM writes are done before the roots point at them */
	for (u32 e = 0; e < 1024; e++) {
		vc.tall[e] = (u32)vc.scr_dma;
		vc.t32[e] = (u32)vc.scr_dma;
	}
	wmb();
	for (u32 i = 0; i < 64; i++) {
		u32 root = i < 32 ? vc.bar4_bus + VC_BAR4_TABLES + i * 0x1000 : (u32)(i == 32 ? vc.t32_dma : vc.tall_dma);

		wr(VMEM_PTPAL2(i), root);
		wr(VMEM_PTPAH2(i), 0);
	}
	wr(VMEM_CTL2, 0x80000C0F);			/* 32-bit entries, 4 KB pages - as Windows */
	vc.on = true;
	dev_info(w2.atc->card->dev, "X-Fi 20K2 DSP: Windows-mode VMEM on (BAR4 %#x, tank device 0x1000-0x201000 -> BAR4 + %#x)\n",
		 vc.bar4_bus, VC_BAR4_TANK);
	return 0;
}

/* the recording writer off (before its loop is unmapped / the list refilled) and withdrawn from ct_w2rec.c */
static void rec_stop(void)
{
	unsigned long flags;

	spin_lock_irqsave(&w2.loop_lock, flags);
	w2.pub_cap = NULL;
	spin_unlock_irqrestore(&w2.loop_lock, flags);
	if (!w2.run_cap)
		return;
	wr(SRC2_BASE(w2.run_cap), 0);			/* CTL 0 (XP's stop: 0x1ade00 <- 0 for its writer 222) */
	if (w2.run_cap == 157)
		wr(CAP_IP, 1u << 29);			/* its pending bit acknowledged, as Windows (Codex step 6) */
	usleep_range(5000, 6000);
	w2.run_cap = 0;
}

static void tone_stop(bool release)
{
	unsigned long flags;

	spin_lock_irqsave(&w2.loop_lock, flags);	/* the playback device stops writing first */
	w2.pub_loop = NULL;
	spin_unlock_irqrestore(&w2.loop_lock, flags);
	if (w2.tone_ch && w2.tone_cpu) {
		/* silence first, for longer than one loop (1024 frames = 21 ms): a converter stopped with CTL 0 keeps sending
		 * the last thing it read - after the 2026-11-28 14:38 effects test a constant high tone stayed on the speakers */
		memset((u8 *)w2.tone_cpu + ALIST_PAGES * PAGE_SIZE, 0, LOOP_PAGES * PAGE_SIZE);
		wmb();
		msleep(40);
	}
	if (w2.tone_ch) {
		/* the stream's converters off (only them: the 'conjugate lanes' n + 64 j stopped in the 01:20 test included
		 * converter 157, the firmware's own recording converter, and the restarted stream then ran outside its loop) */
		for (u32 n = w2.tone_src; n < w2.tone_src + w2.tone_ch; n++)
			wr(SRC2_BASE(n), 0);
		msleep(50);
		w2.tone_ch = 0;
	}
	/*
	 * The buffer (list, playback loop, recording loop) stays mapped and allocated for the module's lifetime, across stops and
	 * loads (2026-11-28 01:30: freeing it and mapping a new one at the same device address left the converter with the old
	 * translation - IO_PAGE_FAULT on the freed page, the restart ran outside its loop). Released only at unload.
	 */
	if (!release)
		return;
	rec_stop();
	if (vc.t32 && w2.tone_cpu) {			/* root 32's entries back to scratch, then the cached translations */
		for (u32 k = 0; k < TONE_PAGES; k++)
			vc.t32[((VC_VA_LIST - VC_ROOT32_VA) >> 12) + k] = (u32)vc.scr_dma;
		wmb();
		for (u32 n = 0; n < 8; n++)		/* the converters that ran (tone_src), not a new firmware's stream word */
			wr(REQ_REFRESH(w2.tone_src + n), 0);
		if (w2.cap & 0xFFFF) {
			wr(REQ_REFRESH(w2.cap & 0xFFFF), 0);
			wr(REQ_REFRESH((w2.cap & 0xFFFF) + 1), 0);
		}
		msleep(20);
	}
	if (w2.tone_cpu) {
		dma_free_coherent(&w2.atc->pci->dev, TONE_PAGES * PAGE_SIZE, w2.tone_cpu, w2.tone_dma);
		w2.tone_cpu = NULL;
	}
}

/*
 * Before each load (after vc_setup): the address list, the playback loop and the recording loop mapped into root 32 and the list
 * records filled - the firmware sets SRCALBA to the list and STARTS the recording writer itself during the load (relocated by
 * fw_20k1_to_20k2.py), so its record must hold the loop before then (Codex Part B steps 1-2). Records: playback converters
 * src..src+ch-1 -> the playback loop, the writer and the next one (as ct_winmode.c fills two) -> the recording loop, 8 identical
 * SA/LA pairs each. Converters must be stopped (tone_stop(false), rec_stop()) - the list is rewritten.
 */
/*
 * Card RAM check (2026-11-28, 'buzz after resume'): after a resume (a PCI PM reset) the DSP's mix carried noise that follows
 * the GPU's load, survives reloads, and is no input or converter. Suspect: the DDR controller is reset and calibrated again,
 * the memory chips are not (cold boot: both fresh) - marginal reads, bit errors with supply noise, in the delay lines.
 * (1) the 2 MB tank area must read zero right after vc_setup cleared it (first load / after a resume only), (2) patterns on
 * an unused 64 KB at card RAM + 16 MB, read back at once and (last one) after 50 ms. Logged at every load: boot vs resume.
 */
static bool w2_ramtest;		/* off by default since the buzz was found (2026-11-28); w2_ramtest=1 to check */
module_param(w2_ramtest, bool, 0644);
MODULE_PARM_DESC(w2_ramtest, "20K2 Windows mode: check card RAM before each load (log only)");
#define RT_OFF		0x1000000
#define RT_WORDS	(0x10000 / 4)
static void cardram_test(bool zero_check)
{
	static const u32 pat[] = { 0x00000000, 0xFFFFFFFF, 0x55AA55AA, 0xA55AA55A, 0 /* address as data */ };
	void __iomem *t;
	u32 nz = 0, bad[ARRAY_SIZE(pat)] = { 0 }, ba = 0, bv = 0, bw = 0;
	bool first = true;

	if (!READ_ONCE(w2_ramtest) || !vc.bar4 || w2.ram_bytes < RT_OFF + 0x10000)
		return;
	if (zero_check)
		for (u32 a = VC_BAR4_TANK; a < VC_BAR4_END; a += 4) {
			if (ioread32(vc.bar4 + a))
				nz++;
			if (!(a & 0xFFFF))
				cond_resched();
		}
	t = pci_iomap_range(w2.atc->pci, 4, RT_OFF, 0x10000);
	if (!t)
		return;
	for (u32 p = 0; p < ARRAY_SIZE(pat); p++) {
		for (u32 i = 0; i < RT_WORDS; i++)
			iowrite32(p == 4 ? RT_OFF + 4 * i : pat[p], t + 4 * i);
		(void)ioread32(t);
		if (p == ARRAY_SIZE(pat) - 1)
			msleep(50);
		for (u32 i = 0; i < RT_WORDS; i++) {
			u32 want = p == 4 ? RT_OFF + 4 * i : pat[p], got = ioread32(t + 4 * i);

			if (got != want) {
				bad[p]++;
				if (first) {
					first = false;
					ba = RT_OFF + 4 * i;
					bv = got;
					bw = want;
				}
			}
		}
		cond_resched();
	}
	for (u32 i = 0; i < RT_WORDS; i++)	/* leave it zero */
		iowrite32(0, t + 4 * i);
	pci_iounmap(w2.atc->pci, t);
	dev_info(w2.atc->card->dev, "X-Fi 20K2: card RAM check: tank %s; patterns 0/1/55aa/a55a/addr: %u/%u/%u/%u/%u wrong of %u words%s\n",
		 zero_check ? (nz ? "NOT zero after the clear" : "zero after the clear") : "not checked (reload)",
		 bad[0], bad[1], bad[2], bad[3], bad[4], RT_WORDS, first ? "" : " - first wrong:");
	if (zero_check && nz)
		dev_info(w2.atc->card->dev, "X-Fi 20K2: card RAM check: %u of %u tank words non-zero\n", nz, (VC_BAR4_END - VC_BAR4_TANK) / 4);
	if (!first)
		dev_info(w2.atc->card->dev, "X-Fi 20K2: card RAM check: first wrong word at +%#x: %#x, want %#x\n", ba, bv, bw);
}

/*
 * State snapshot at every load (2026-11-28, 'buzz after resume': boot vs resume diff). Only registers the plain driver or
 * Windows read/write: GIP/GIE, GPIO, PLL, GCTL, the DDR controller, the I/O clocks, per audio-I/O channel TX_CTL / CSTAT /
 * RX_CTL / RX_SRT_CTL (+0x2c: Windows' SRT word), and the output map (AUDIO_IO_AIM, 128 entries). One log line per 8 words.
 */
static bool w2_regdump;		/* off by default since the buzz was found (2026-11-28) */
module_param(w2_regdump, bool, 0644);
MODULE_PARM_DESC(w2_regdump, "20K2 Windows mode: log the audio-I/O / clock registers before each load");
static void reg_line(const char *what, const u32 *a, u32 n)
{
	char b[200];
	u32 len = 0;

	for (u32 i = 0; i < n; i++)
		len += scnprintf(b + len, sizeof(b) - len, " %x=%x", a[i], rd(a[i]));
	dev_info(w2.atc->card->dev, "X-Fi 20K2 regs %s:%s\n", what, b);
}

static void reg_dump(const char *when)
{
	static const u32 chip[] = { 0x1B7010, 0x1B7014, 0x1B7020, 0x1B7024, 0x1B7080, 0x1B7084, 0x1B7088, 0x1B7090 };
	static const u32 ddr[] = { 0x1B8000, 0x1B8004, 0x1B8008, 0x1B800C, 0x1B8010, 0x1B5600, 0x1B5604, 0x1B5608 };
	u32 a[8];
	char what[40];

	if (!READ_ONCE(w2_regdump))
		return;
	snprintf(what, sizeof(what), "%s chip", when);
	reg_line(what, chip, ARRAY_SIZE(chip));
	snprintf(what, sizeof(what), "%s ddr+clk", when);
	reg_line(what, ddr, ARRAY_SIZE(ddr));
	for (u32 ch = 0; ch < 8; ch++) {
		u32 b = 0x1B5400 + 0x40 * ch;
		u32 r[] = { b, b + 0x8, b + 0xC, b + 0x10, b + 0x20, b + 0x2C };

		snprintf(what, sizeof(what), "%s io%u", when, ch);
		reg_line(what, r, ARRAY_SIZE(r));
	}
	for (u32 i = 0; i < 128; i += 8) {
		for (u32 k = 0; k < 8; k++)
			a[k] = 0x1B5000 + 4 * (i + k);
		snprintf(what, sizeof(what), "%s aim%u", when, i);
		reg_line(what, a, 8);
	}
}

static int buf_setup(void)
{
	u32 src = w2.stream & 0xFFFF, ch = w2.stream >> 16, cap = w2.cap & 0xFFFF;
	u32 psa = VC_VA_LIST + ALIST_PAGES * PAGE_SIZE;
	u32 pla = psa + (ch ? LOOP_PAGES * PAGE_SIZE / (4 * ch) * 4 * ch : LOOP_PAGES * PAGE_SIZE);	/* whole frames, as tone_start */
	u32 *al;

	if (!w2.tone_cpu) {
		dma32_coherent(&w2.atc->pci->dev);
		w2.tone_cpu = dma_alloc_coherent(&w2.atc->pci->dev, TONE_PAGES * PAGE_SIZE, &w2.tone_dma, GFP_KERNEL);
		if (!w2.tone_cpu) {
			set_msg("buffer: out of memory");
			return -ENOMEM;
		}
		if (!dma32(w2.tone_dma + TONE_PAGES * PAGE_SIZE - 1)) {
			dma_free_coherent(&w2.atc->pci->dev, TONE_PAGES * PAGE_SIZE, w2.tone_cpu, w2.tone_dma);
			w2.tone_cpu = NULL;
			set_msg("buffer above 4 GB (%pad) - 32-bit entries can't reach it", &w2.tone_dma);
			return -ERANGE;
		}
	}
	memset(w2.tone_cpu, 0, TONE_PAGES * PAGE_SIZE);	/* list + both loops (all their converters are stopped) */
	wmb();
	/* every load: after a resume vc_setup built new tables (the buffer itself stays) */
	for (u32 i = 0; i < TONE_PAGES; i++)
		vc.t32[((VC_VA_LIST - VC_ROOT32_VA) >> 12) + i] = (u32)(w2.tone_dma + i * PAGE_SIZE);
	wmb();
	al = w2.tone_cpu;
	if (src && ch && ch <= 8 && src + ch <= 256)
		for (u32 n = src; n < src + ch; n++)
			for (u32 k = 0; k < 8; k++) {
				al[(n * 64 + 8 * k) / 4] = psa;
				al[(n * 64 + 8 * k + 4) / 4] = pla;
			}
	if (cap && cap + 1 < 256)
		for (u32 n = cap; n <= cap + 1; n++)
			for (u32 k = 0; k < 8; k++) {
				al[(n * 64 + 8 * k) / 4] = CAP_SA;
				al[(n * 64 + 8 * k + 4) / 4] = CAP_SA + CAP_BYTES;
			}
	wmb();
	for (u32 n = src; src && n < src + ch && n < 256; n++)	/* fresh translations (as Windows at a start) */
		wr(REQ_REFRESH(n), 0);
	if (cap) {
		wr(REQ_REFRESH(cap), 0);
		wr(REQ_REFRESH(cap + 1), 0);
	}
	return 0;
}

/* as ct_winmode.c wm_stream_start (20K1), on the 20K2's converter block and VMEM; the list record is buf_setup's */
static int tone_start(bool tone)
{
	u32 src = w2.stream & 0xFFFF, ch = w2.stream >> 16, sa, la, base, ilsz, step, frames;
	u32 *al, *loop;

	if (!w2.loaded || !src || !ch || ch > 8 || src + ch > ALIST_PAGES * PAGE_SIZE / 64) {
		set_msg("tone: load the firmware first (stream %#x)", w2.stream);
		return -EINVAL;
	}
	if (!vc.on || !w2.tone_cpu) {
		set_msg("tone: the Windows-mode VMEM / buffer is not set up (load first)");
		return -EINVAL;
	}
	ct_w2fx_stream_stopping();	/* receiver 5 (front mic) off around EVERY converter start (Codex recheck, 2026-11-29) */
	tone_stop(false);
	w2.tone_src = src;
	w2.tone_ch = ch;
	sa = VC_VA_LIST + ALIST_PAGES * PAGE_SIZE;
	frames = LOOP_PAGES * PAGE_SIZE / (4 * ch);
	la = sa + frames * 4 * ch;		/* whole frames (6 ch: 1365 of them; 32 KB would shift the lanes at every wrap) */
	loop = (u32 *)((u8 *)w2.tone_cpu + ALIST_PAGES * PAGE_SIZE);
	memset(loop, 0, LOOP_PAGES * PAGE_SIZE);	/* 'stream': silence */
	/* 8 periods per loop (375 Hz at 48 kHz for 8 ch) on front left/right, -12 dBFS, S32 */
	for (u32 f = 0; f < frames && tone; f++) {
		s32 v = fixp_sin32_rad((f * 8) % frames, frames) >> 2;

		loop[f * ch] = v;
		loop[f * ch + 1] = v;
	}
	al = w2.tone_cpu;
	for (u32 n = src; n < src + ch; n++)
		for (u32 k = 0; k < 8; k++) {
			al[(n * 64 + 8 * k) / 4] = sa;
			al[(n * 64 + 8 * k + 4) / 4] = la;
		}
	wmb();
	for (u32 n = src; n < src + ch; n++)		/* fresh translations for the new list + loop (as Windows at a start) */
		wr(REQ_REFRESH(n), 0);
	wr(SRCALBA2, VC_VA_LIST);
	base = SRC2_BASE(src);
	ilsz = (ch - 1) << 16;
	step = 0x80 * ch;
	wr(base, 0xC0);
	wr(base, 0x1000C8 | ilsz);
	wr(base, 0x1008C8 | ilsz);
	wr(base + 0x10, sa + step);		/* CA */
	wr(base + 0x14, 0);			/* CF */
	wr(base + 0x18, sa);			/* SA */
	wr(base + 0x1C, la);			/* LA */
	wr(base + 0x04, 0x02000000 | step);	/* CCR */
	wr(base, 0x1008CE | ilsz);		/* CTL: run */
	msleep(100);
	{
		/*
		 * Is it really running (Codex B4, 2026-11-29: a reload left it at CTL 0x1708ce, CA still, and this said 'stream on')?
		 * CA sampled at uneven intervals (the loop is ~21-28 ms: one equal pair can be a full lap), each inside the loop and
		 * not all-ones; at least one step must differ. Otherwise the converter is stopped again and the start fails.
		 */
		static const unsigned int gap_ms[3] = { 7, 13, 29 };
		u32 ca[4], pos[4], ctl1, ctl2;
		int valid = 0, distinct = 0;
		bool sane;

		ctl1 = rd(base);
		ca[0] = rd(base + 0x10);
		for (int i = 0; i < 3; i++) {
			msleep(gap_ms[i]);
			ca[i + 1] = rd(base + 0x10);
		}
		ctl2 = rd(base);
		/* positions that are real loop addresses (a sample at the wrap may read LA or a small value: left out) */
		for (int i = 0; i < 4; i++) {
			u32 a = ca[i] & 0x0FFFFFFF;

			if (ca[i] == 0xFFFFFFFF || a < sa || a >= la)
				continue;
			pos[valid] = a;
			for (int j = 0; j < valid; j++)
				if (pos[j] == a)
					goto seen;
			distinct++;
seen:
			valid++;
		}
		/* running = CTL's low bit set (0x...cf; the dead ones read 0x...ce), >= 3 valid samples, >= 2 different positions */
		sane = ctl1 != 0xFFFFFFFF && ctl2 != 0xFFFFFFFF && (ctl2 & 1) && valid >= 3 && distinct >= 2;
		if (!sane) {
			for (u32 n = src; n < src + ch; n++)
				wr(SRC2_BASE(n), 0);
			set_msg("%s FAILED: converter %u does not run (CTL %#x, CA %#x %#x %#x %#x)", tone ? "tone" : "stream", src,
				ctl2, ca[0], ca[1], ca[2], ca[3]);
			return -EIO;
		}
		set_msg("%s on: converter %u x %u ch, VMEM %#x (list) loop %#x-%#x, %u frames; CA %#x %#x %#x %#x, CTL %#x",
			tone ? "tone" : "stream", src, ch, VC_VA_LIST, sa, la, frames, ca[0], ca[1], ca[2], ca[3], ctl2);
	}
	{
		unsigned long flags;

		spin_lock_irqsave(&w2.loop_lock, flags);
		w2.pub_loop = loop;
		w2.pub_sa = sa;
		w2.pub_la = la;
		w2.pub_ch = ch;
		w2.pub_src = src;
		spin_unlock_irqrestore(&w2.loop_lock, flags);
	}
	ct_w2fx_stream_started();	/* verified running: the front-mic route may come back */
	return 0;
}

/*
 * 'bypass' (2026-11-28): the output map's LINEO1 entries (AUDIO_IO_AIM 64-71 = front L/R x 4 lanes at 4x) straight to the
 * playback converter's own lanes, past the DSP - tells a wrong output path from a DSP that outputs silence. The 'next' links
 * are the firmware's own (fw_20k1_to_20k2.py AIM_MAP: 64>66>68>70>65>67>69>71>80). 'dsp' writes the firmware's slots back.
 */
#define AIM2(i)		(0x1B5000 + 4 * (i))
static const u8 aim_next[8] = { 66, 67, 68, 69, 70, 71, 65, 80 };	/* entry 64 + k -> next */
static const u16 aim_dsp[8] = { 0x529, 0x539, 0x52e, 0x53e, 0x534, 0x544, 0x536, 0x546 };	/* the firmware's slots */

static void aim_front(bool bypass)
{
	u32 src = w2.stream & 0xFFFF;

	for (u32 k = 0; k < 8; k++) {
		/* entries 64/66/68/70 = left lanes 0-3, 65/67/69/71 = right. A converter's output slot is (conj << 4) + 1
		 * (ctresource.c audio_ring_slot, SRC offset 1); at 4x its lane j is conj = (n + 64 * j) & 0xFF. Left = the
		 * stream's first converter (front left), right = the next one (front right). */
		u32 n = (src + (k & 1) + 64 * (k >> 1)) & 0xFF;
		u32 slot = bypass ? (n << 4) + 1 : aim_dsp[k];

		wr(AIM2(64 + k), (u32)aim_next[k] << 16 | slot);
	}
	set_msg("output map 64-71 -> %s", bypass ? "converter lanes directly (DSP bypassed)" : "the DSP's outputs again");
}

static int thread_fn(void *unused)
{
	const struct firmware *fw;
	const u8 *d;
	u32 n;
	bool took = false, dead = false, was_loaded;

	mutex_lock(&w2.lock);
	was_loaded = w2.loaded;
	strscpy(w2.keep, w2.msg, sizeof(w2.keep));	/* a refusal before the takeover keeps the running mode's status (out:) */
	mutex_unlock(&w2.lock);
	if (READ_ONCE(w2.settle)) {
		WRITE_ONCE(w2.settle, false);
		WRITE_ONCE(w2.settle_was, true);
		msleep(min(READ_ONCE(w2_resume_settle_ms), 10000u));
		if (kthread_should_stop()) {		/* suspended again meanwhile */
			set_msg("resume load cancelled");
			goto out;
		}
	}
	if (request_firmware(&fw, w2.fw_name, &w2.atc->pci->dev)) {
		set_msg("firmware %s not found", w2.fw_name);
		goto out;
	}
	d = fw->data;
	if (fw->size < 32 || memcmp(d, "XFIW", 4) || get_unaligned_le32(d + 4) != 2) {
		set_msg("%s: not an XFIW v2 file", w2.fw_name);
		goto rel;
	}
	n = get_unaligned_le32(d + 8);
	if (32 + (u64)n * 8 > fw->size) {
		set_msg("%s: truncated (%u ops)", w2.fw_name, n);
		goto rel;
	}
	/* the whole file checked BEFORE the chip is taken over (Codex B6: a bad file used to leave the plain driver frozen) */
	{
		const __le32 *ops = (const __le32 *)(d + 32);
		u32 k = 0;

		while (k < n && !(le32_to_cpu(ops[2 * k]) == (OP_WAITEQ << 28 | 0x1B8000)))
			k++;
		if (k >= n || k > 64) {
			set_msg("%s: no card RAM prelude at its start - convert it again (fw_20k1_to_20k2.py)", w2.fw_name);
			goto rel;
		}
		/* the card RAM prelude exactly as fw_20k1_to_20k2.py writes it - the legacy board template, also used to validate adaptive loads (Codex
		 * final B4, 2026-11-30: a different prefix = another board's settings or a damaged file) */
		static const u32 prelude[20][2] = {
			{ 0x101B8000, 0xFBE75500 }, { 0x101B8000, 0xFBE74500 }, { 0x101B8010, 0x02A00404 }, { 0x101B8010, 0x00A00404 },
			{ 0x101B8008, 0x00000131 }, { 0x101B8008, 0x00000031 }, { 0x101B7090, 0x0 }, { 0x101B7090, 0x5 },
			{ 0x101B7090, 0x4 }, { 0x101B7090, 0x5 }, { 0x1019000C, 0x1 }, { 0x101B8010, 0x02A00404 },
			{ 0x101B8000, 0x1DC7E640 }, { 0x101B8000, 0x1DC7E64C }, { 0x101B8004, 0x000005E0 }, { 0x101B8008, 0x00000021 },
			{ 0x101B800C, 0x0 }, { 0x101B8010, 0x00A00404 }, { 0x101B8000, 0x9DC7E64D }, { 0x601B8000, 0x1DC7E64D },
		};
		u64 win = pci_resource_len(w2.atc->pci, 2);	/* the chip's register window (cthw20k2.c maps BAR2) */
		u32 st = get_unaligned_le32(d + 16), cp = get_unaligned_le32(d + 28);

		if (k != 19) {
			set_msg("%s: its card RAM prelude is not the known one (%u ops) - not loaded", w2.fw_name, k + 1);
			goto rel;
		}
		for (u32 i = 0; i <= k; i++)
			if (le32_to_cpu(ops[2 * i]) != prelude[i][0] || le32_to_cpu(ops[2 * i + 1]) != prelude[i][1]) {
				set_msg("%s: its card RAM prelude differs from the known template (op %u) - not loaded", w2.fw_name, i);
				goto rel;
			}
		/* every opcode, and every register a write or wait touches inside that window, word-aligned (Codex recheck B6 / final
		 * B4: a bad op was found only while running) */
		for (u32 i = 0; i < n; i++) {
			u32 w0 = le32_to_cpu(ops[2 * i]), op = w0 >> 28, a = w0 & 0x0FFFFFFF;

			if (op != OP_WRITE && op != OP_DELAY && op != OP_WAITZ && op != OP_WAITEQ) {
				set_msg("%s: bad opcode %u at op %u - not loaded", w2.fw_name, op, i);
				goto rel;
			}
			if (i > k && op != OP_DELAY && a < 0x1B9000 &&
			    (u64)a + 4ULL * (op == OP_WAITZ ? le32_to_cpu(ops[2 * i + 1]) : 1) > 0x1B8000) {
				set_msg("%s: op %u touches the RAM controller outside its prelude - not loaded", w2.fw_name, i);
				goto rel;
			}
			if (op != OP_DELAY && ((a & 3) || a + 4 > win ||
			    (op == OP_WAITZ && (u64)a + 4ULL * le32_to_cpu(ops[2 * i + 1]) > win))) {
				set_msg("%s: op %u addresses %#x, outside the chip's registers - not loaded", w2.fw_name, i, a);
				goto rel;
			}
		}
		/* the playback and recording descriptors (header + 16 / + 28: converter | channels << 16) the loops are built from */
		if (st && ((st >> 16 != 2 && st >> 16 != 6 && st >> 16 != 8) || !(st & 0xFFFF) || (st & 0xFFFF) + (st >> 16) > 256)) {
			set_msg("%s: bad playback stream %#x (converter | channels) - not loaded", w2.fw_name, st);
			goto rel;
		}
		if ((cp & 0xFFFF) && (cp >> 16 > 2 || (cp & 0xFFFF) + 2 > 256)) {
			set_msg("%s: bad recording writer %#x - not loaded", w2.fw_name, cp);
			goto rel;
		}
		if (ct_w2fx_validate(d, fw->size, 32 + 8 * (size_t)n, get_unaligned_le32(d + 12))) {
			set_msg("%s: its control table is damaged - not loaded", w2.fw_name);
			goto rel;
		}
	}
	/*
	 * The card RAM controller's state, read BEFORE the takeover (Codex final B3, 2026-11-30): a warm card's first load is
	 * refused while the plain driver still has the chip, so the card keeps playing as a plain sound card. The status word
	 * flickers (2026-11-28 14:16, and 11-29: one read missed it): up to 10 reads; the power-on value 0xfbe76640 never reads
	 * as done. Nothing writes the controller between here and the decision below.
	 */
	bool calibrated = false, cold = false, gone = false, all_cold = true;
	u32 v0 = 0, done = w2.ddr_base | 0xD;

	int ram_err = w2_ram_check();

	if (ram_err) {
		dead = ram_err == -ENODEV;
		set_msg(dead ? "card stopped answering during RAM strap check - load abandoned" :
			"card RAM straps or aperture changed - not touching it");
		goto rel;
	}
	for (int i = 0; i < 10 && !calibrated; i++) {
		u32 v = rd(0x1B8000);

		gone = gone || v == 0xFFFFFFFF;
		calibrated = v == done;
		cold = cold || v == w2_ddr_cold(w2.ram_size);
		all_cold = all_cold && v == w2_ddr_cold(w2.ram_size);
		v0 = v;
		if (gone)
			break;
		if (!calibrated)
			udelay(100);
	}
	if (gone) {
		dead = true;			/* (out: nothing counts as running any more - Codex recheck 01ED0EB1 #1) */
		set_msg("the card stopped answering (all-ones) - the DSP FAILED, load abandoned; a reboot (power-off) brings it back");
		goto rel;			/* no more MMIO */
	}
	if (w2.adaptive_ram)
		cold = cold && all_cold; /* no mixed/ambiguous cold observations */
	if (READ_ONCE(w2_test_ddr_refuse))
		calibrated = cold = false;	/* (test: the refusal below, as for an unknown power-on word) */
	if (calibrated && !w2.ddr_ready) {
		/*
		 * Calibrated, but this module never loaded = a module reload or rebind on a card that was not power-cycled (PM and
		 * bus reset leave the 20K2's core as it was, 2026-11-29). Until 2026-11-30 a quiet + full prelude ran here, after
		 * the takeover: no proof the controller lost power, a re-setup of a live controller hung the PC before, and a warm
		 * card plays nothing through the DSP anyway (its core only resets without power).
		 */
		set_msg("card RAM is calibrated without a completed calibration by this driver - not touching it; "
			"a full power cycle is needed");
		goto rel;
	}
	if (!calibrated && (!cold || (w2.had_load && !READ_ONCE(w2.settle_was)))) {
		/*
		 * Neither the done word nor the power-on word (or not done during a running session): ambiguous - refused HERE,
		 * before the takeover (Codex recheck 0C0C71FE #1, 2026-11-30: it was refused only after it, which froze the plain
		 * driver and halted the DSP: a forced board whose power-on word differs from 0043's lost even its plain sound, and a
		 * refused mode switch silenced the running mode). Nothing of the card is touched: the plain driver keeps playing,
		 * or the running mode keeps running.
		 */
		set_msg("card RAM controller in an unexpected state (%#x)%s%s - not touching it; a reload (power cycle) restores the card",
			v0, w2.had_load && !READ_ONCE(w2.settle_was) ? " during a running session" : "",
			READ_ONCE(w2_test_ddr_refuse) ? " [w2_test_ddr_refuse]" : "");
		goto rel;
	}
	if (!calibrated && w2.adaptive_ram) {
		u32 state[5];

		if (!w2_ddr_read(state)) {
			dead = true;
			set_msg("card RAM registers read all-ones - load abandoned");
			goto rel;
		}
		if (state[0] != w2_ddr_cold(w2.ram_size)) {
			set_msg("card RAM controller changed state (%#x) - not touching it", state[0]);
			goto rel;
		}
	}
	w2.stream = get_unaligned_le32(d + 16);
	w2.cap = get_unaligned_le32(d + 28);
	ct_w2fx_offline(false);		/* milestone 4: no effect-control writes while the DSP is (re)loaded */
	/* the chip is ours from here: card interrupts off, then the normal driver's own writes frozen (ct20k2_set_freeze) -
	 * kept until unload (after a halt the Windows-mode VMEM is still installed) */
	/*
	 * The ADC on the MIC before the freeze (2026-11-28): the plain init selects LINE-IN (hw_adc_init) and only the normal
	 * driver's "Mic Capture Switch" (restored by alsactl when the card appears) switches to the mic. At boot that restore
	 * landed after the freeze and was dropped: device 7 recorded exact zeros. Same function as the normal driver (GPIO bit 14
	 * + the WM8775's input mux, +20 dB); the frozen driver can't change it afterwards.
	 */
	if (w2.atc->hw->select_adc_source)
		w2.atc->hw->select_adc_source(w2.atc->hw, ADC_MICIN);
	/*
	 * ... and the rear jack's I2S receiver ON (2026-12-02, 'rear mic dead': RX4 0x1b5510 read 0x10, enable clear). The plain
	 * mixer switches it off when it is created (line_in_unmute(0)) and only its "Mic/Line Capture Switch" turns it on again -
	 * that switch, from the plain mode's days, was saved 'off' here, so the rear mic recorded the ADC's silence (2 values,
	 * -84 dBFS DC) while the front mic (receiver 5, ours) worked. Through the plain driver's daio manager, so its register
	 * cache stays right (0x11 at 2x, Windows' 0x2011 at 4x).
	 */
	if (w2.atc->line_in_unmute)
		w2.atc->line_in_unmute(w2.atc, 1);
	wr(0x1B7014, 0);		/* GIE */
	ct20k2_set_freeze(w2.atc->hw, true);
	w2.owned = true;
	took = true;
	mutex_lock(&w2.lock);
	w2.note[0] = 0;			/* a new load replaces the running mode: no earlier refusal belongs to it */
	mutex_unlock(&w2.lock);
	w2.loaded = false;		/* nothing of the old load counts any more (Codex B6) */
	w2.mode_loaded[0] = 0;
	tone_stop(false);		/* the buffer stays (module lifetime); the converters stop before buf_setup rewrites the list */
	rec_stop();
	{
		/*
		 * The firmware starts with the 20K2 prelude (fw_20k1_to_20k2.py PRELUDE): card RAM controller setup + calibration,
		 * ending with the profile-specific done word (legacy 0x1dc7e64d). Card RAM must not be touched before that (Windows writes it only
		 * after the calibration), and the tank must be mapped before the rest (the firmware sets its pools up during the
		 * load): prelude -> vc_setup -> the rest.
		 */
		const __le32 *ops = (const __le32 *)(d + 32);
		u32 k = 0;

		while (k < n && !(le32_to_cpu(ops[2 * k]) == (OP_WAITEQ << 28 | 0x1B8000)))
			k++;
		if (k >= n || k > 64)
			goto fail;		/* (checked above) */
		if (READ_ONCE(w2_regdump))
			reg_dump("probe-state");	/* what the probe left, before any card RAM step (reload diagnosis 2026-11-29) */
		/* the status word flickers (2026-11-28 14:16, and 11-29: one read missed it, the full prelude ran on a live card): several
		 * reads; the power-on value 0xfbe76640 never reads as done */
		/*
		 * Which prelude is decided by what the controller says AND by what kind of load this is (Codex recheck, 2026-11-29):
		 * - calibrated (done word seen in up to 10 reads): a later load of this instance (mode switch) -> the shortcut; the
		 *   FIRST load of this instance on a calibrated card is REFUSED (Codex final B3, 2026-11-30): the module was reloaded
		 *   or rebound without a power cycle - no proof the controller lost power, a re-setup of a live controller hung the PC
		 *   before, and a warm card plays nothing anyway (its core only resets without power). xfi_dsp_install.sh reload
		 *   (S3) or a reboot power-cycles it
		 * - the power-on word 0xfbe76640 (cold boot, or a resume after S3): the full prelude
		 * - anything else, or a running session (loaded before, no resume in between) whose controller does NOT read done:
		 *   ambiguous - NO controller writes; all-ones = the card is gone
		 */
		/* (calibrated / cold / v0: read before the takeover, above; the ambiguous case was refused there, before it) */
		if (calibrated) {			/* (a first load on a calibrated card was refused before the takeover) */
			/*
			 * Already calibrated (a dev build reloaded without a card reset, 2026-11-28): re-running the controller
			 * setup on a live controller hung the PC at once (01:27, the first log line never reached the journal).
			 * Only the prelude's non-controller writes then (GCTL, mixer engine), and the DSP halt.
			 */
			/* and no GCTL 0 -> 5 -> 4 -> 5 either: GCTL_DPC is probably the controller's clock - only GCTL = 5 (DSP in the
			 * audio path) and the mixer engine. (A module reload without reset hung right here twice, 01:27 / 01:32:
			 * test_m1.sh no longer swaps dev builds - a new build needs a reboot.) */
			set_msg("card RAM controller already calibrated - prelude without it");
			halt_dsp();
			wr(0x1B7090, 0x5);
			wr(0x19000C, 0x1);
		} else {
			set_msg("prelude: %u ops (card RAM controller, %#x) ...", k + 1, rd(0x1B8000));
			w2.had_load = true;
			w2.ddr_ready = false;
			if (w2.adaptive_ram) {
				int err;

				set_msg("%scard RAM calibration T=%u S=%u, base %#x, expecting %#x",
					w2.board_forced ? "experimental " : "", w2.ram_type, w2.ram_size, w2.ddr_base, done);
				err = w2_ddr_adaptive_start(ops);
				if (err == -ENODEV) {
					dead = true;
					set_msg("card stopped answering during RAM setup - load abandoned");
					goto rel;
				}
				if (err) {
					if (err == -EINTR)
						set_msg("experimental RAM calibration cancelled - not touching card RAM");
					goto fail;
				}
			} else if (run(ops, k + 1, true)) {
				goto fail;
			}
		}
		{
			/* the prelude's WAITEQ saw the done value, but one read right after it can catch a flickering status bit
			 * (2026-11-28 14:16: 'did not finish (0x1b8000 = 0x1dc7e64d)') - poll up to 100 ms */
			ktime_t end = ktime_add_ms(ktime_get(), w2.adaptive_ram ? 200 : 100);
			u32 v;

			while ((v = rd(0x1B8000)) != done && v != U32_MAX &&
			       ktime_before(ktime_get(), end) && !kthread_should_stop())
				usleep_range(1000, 2000);
			if (v == U32_MAX) {
				w2.ddr_ready = false;
				dead = true;
				set_msg("card stopped answering during RAM calibration - load abandoned");
				goto rel;
			}
			if (v != done) {
				w2.ddr_ready = false;
				set_msg("card RAM calibration did not finish (0x1b8000 = %#x) - not touching card RAM", v);
				goto fail;
			}
			w2.ddr_ready = true;
			if (w2.adaptive_ram && !calibrated)
				set_msg("%scard RAM calibration complete (%#x)", w2.board_forced ? "experimental " : "", v);
		}
		halt_dsp();			/* (again: on a cold card the prelude's halt came before the controller woke) */
		reg_dump(READ_ONCE(w2.settle_was) ? "resume-before" : "load-before");
		if (!clean_slate()) {
			set_msg("the card stopped answering (all-ones) - load abandoned");
			goto rel;		/* no more MMIO */
		}
		io_quiet();
		{
			bool fresh = !vc.on;		/* vc_setup clears the tank now: check it */

			if (vc_setup() || buf_setup())
				goto fail;
			cardram_test(fresh);
		}
		w2.run_cap = w2.cap & 0xFFFF;	/* the load starts it: stopped later even if the load fails half-way */
		set_msg("loading %u ops from %s ...", n - k - 1, w2.fw_name);
		w2.loaded = !run(ops + 2 * (k + 1), n - k - 1, false);
		if (w2.loaded)
			strscpy(w2.mode_loaded, w2.mode, sizeof(w2.mode_loaded));
		else
			goto fail;
		if (w2.loaded && (w2.cap & 0xFFFF)) {	/* the firmware started its recording writer: publish its loop */
			unsigned long flags;

			spin_lock_irqsave(&w2.loop_lock, flags);
			w2.pub_cap = (u32 *)((u8 *)w2.tone_cpu + (ALIST_PAGES + LOOP_PAGES) * PAGE_SIZE);
			w2.pub_cap_src = w2.run_cap;
			w2.pub_cap_ch = (w2.cap >> 16) ? (w2.cap >> 16) : 2;
			spin_unlock_irqrestore(&w2.loop_lock, flags);
		}
		if (w2.loaded) {	/* milestone 4: the firmware's effect controls (ct_w2fx.c), after the ops */
			int e = ct_w2fx_loaded(d, fw->size, 32 + 8 * (size_t)n, get_unaligned_le32(d + 12));

			if (e) {	/* (validated before the takeover: only out of memory gets here - no 'stream on' without them) */
				set_msg("%s: the effect controls could not be set up (%d) - not started", w2.fw_name, e);
				w2.loaded = false;
				w2.mode_loaded[0] = 0;
				goto fail;
			}
		}
		if (w2.loaded)
			reg_dump(READ_ONCE(w2.settle_was) ? "resume-after" : "load-after");
		WRITE_ONCE(w2.settle_was, false);
		if (w2.loaded && READ_ONCE(w2_autostream) && w2.stream) {
			char done[sizeof(w2.msg)];
			int e;

			mutex_lock(&w2.lock);
			strscpy(done, w2.msg, sizeof(done));
			mutex_unlock(&w2.lock);
			e = tone_start(false);
			if (e) {
				char why[sizeof(w2.msg)];

				mutex_lock(&w2.lock);
				strscpy(why, w2.msg, sizeof(why));
				mutex_unlock(&w2.lock);
				dev_warn(w2.atc->card->dev, "X-Fi 20K2: the DSP loaded but %s - no sound\n", why);
				set_msg("%s; stream did NOT start: %s", done, why);
			} else {
				set_msg("%s; stream on (ALSA device 6)", done);
			}
		}
		if (w2.loaded && !(READ_ONCE(w2_autostream) && w2.stream))
			ct_w2fx_stream_started();	/* no converter start to wait for (tone_start calls it after its check) */
	}
	goto rel;
fail:
	/* after the takeover: every converter the load may have started off, the DSP halted - while the mappings are valid
	 * (Codex B6). The freeze stays: the plain driver's state is gone anyway; suspend or unload lift it. */
	if (rd(0x1A0000) != 0xFFFFFFFF) {
		rec_stop();
		tone_stop(false);
		for (u32 c = 0; c < 256; c++)	/* also what the partial load started (Codex recheck B6) */
			wr(0x1A0000 + c * 0x100, 0);
		udelay(100);
		halt_dsp();
	}
rel:
	release_firmware(fw);
out:
	if (dead) {
		w2.ddr_ready = false;
		/*
		 * The card answers all-ones: whatever ran gives no assurance it still plays - nothing counts as running (the tray
		 * reads 'FAILED', the mode helper finds no 'stream on ... (mode X)'), the effect controls stop writing. No MMIO
		 * (Codex recheck 01ED0EB1 #1: the restore below brought 'stream on' back for a card that stopped answering)
		 */
		mutex_lock(&w2.lock);
		w2.loaded = false;
		w2.mode_loaded[0] = 0;
		w2.note[0] = 0;
		mutex_unlock(&w2.lock);
		ct_w2fx_offline(true);
	} else if (!took && was_loaded && READ_ONCE(w2.loaded)) {
		/*
		 * Refused before the takeover while a mode runs - it still does: its status line stays and the refusal becomes the
		 * note (the newest only: w2.msg never holds a note, so repeated refusals don't pile up - Codex recheck 01ED0EB1 #2).
		 * The tray and the mode helper read 'done: ... stream on ... (mode X)' as running (2026-11-30: the w2_test_ddr_refuse
		 * test greyed the tray out although ent51 played on - the status was only the refusal)
		 */
		mutex_lock(&w2.lock);
		strscpy(w2.note, w2.msg, sizeof(w2.note));
		strscpy(w2.msg, w2.keep, sizeof(w2.msg));
		mutex_unlock(&w2.lock);
	}
	if (!kthread_should_stop())		/* (stopped by another sleep: that one's load brings it back) */
		ct_w2fx_spdif_settle();
	WRITE_ONCE(w2.settle_was, false);	/* the resume permission was for this attempt only (Codex final B3) */
	mutex_lock(&w2.lock);
	w2.busy = false;
	w2.thread = NULL;
	mutex_unlock(&w2.lock);
	return 0;
}

/* mode NULL: the w2_mode parameter's; else a validated name, taken over in the same locked reservation (Codex B10) */
static int start_load(const char *mode)
{
	struct task_struct *t;

	if (!w2.board_ok)
		return -ENODEV;			/* the prelude's RAM values are for another board (ct_wm20k2_init) */
	mutex_lock(&w2.lock);
	if (w2.busy || w2.suspended) {
		mutex_unlock(&w2.lock);
		return -EBUSY;
	}
	if (mode)
		strscpy(w2_mode, mode, sizeof(w2_mode));	/* the next resume / plain 'load' takes it too */
	strscpy(w2.mode, w2_mode, sizeof(w2.mode));
	w2.mode[strcspn(w2.mode, " \t\n")] = 0;	/* 'echo hp > .../w2_mode' leaves a newline (2026-11-29: 'xfi20k2-dsp-hp\n.bin' not found) */
	if (!w2.mode[0])
		strscpy(w2.mode, "hp", sizeof(w2.mode));
	snprintf(w2.fw_name, sizeof(w2.fw_name), "ctxfi/xfi20k2-dsp-%s.bin", w2.mode);	/* hp too (was -test.bin in the dev stage) */
	/* (the applied mode stays shown until this load takes the chip over - a missing file changes nothing) */
	t = kthread_create(thread_fn, NULL, "xfi-wm20k2");
	if (IS_ERR(t)) {
		mutex_unlock(&w2.lock);
		return PTR_ERR(t);
	}
	w2.busy = true;
	w2.want_dsp = true;
	w2.thread = t;			/* stored before it runs: thread_fn clears it under the lock when it ends */
	/* woken while still locked (Codex final B2): a stopper only gets the task after this, never between publication and
	 * wake-up - else it could stop it, drop the last reference, and this wake-up would touch a freed task */
	wake_up_process(t);
	mutex_unlock(&w2.lock);
	return 0;
}

static ssize_t w2_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	ssize_t r;
	bool note;

	mutex_lock(&w2.lock);
	note = w2.note[0] && w2.loaded;		/* a refusal note only beside the mode it left running */
	r = sysfs_emit(buf, "%s%s%s%s%s%s%s%s\n", w2.busy ? "[running] " : "", w2.msg[0] ? w2.msg : "idle",
		       note ? " [the last load was refused: " : "", note ? w2.note : "", note ? "]" : "",
		       w2.mode_loaded[0] ? " (mode " : "", w2.mode_loaded, w2.mode_loaded[0] ? ")" : "");
	mutex_unlock(&w2.lock);
	return r;
}

/* one command at a time, never while suspended; hardware commands only on a supported board this instance owns (Codex
 * recheck B1/B5: halt wrote DSP registers before any takeover, bypass/dsp ran without a reservation) */
static int w2_reserve(bool hardware)
{
	int e = 0;

	mutex_lock(&w2.lock);
	if (!w2.board_ok)
		e = -ENODEV;
	else if (hardware && !w2.owned)
		e = -ENODATA;			/* nothing loaded on this card yet */
	else if (w2.busy || w2.suspended)
		e = -EBUSY;
	else
		w2.busy = true;
	mutex_unlock(&w2.lock);
	return e;
}

static void w2_release(void)
{
	mutex_lock(&w2.lock);
	w2.busy = false;
	mutex_unlock(&w2.lock);
}

static ssize_t w2_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t count)
{
	int e;

	if (sysfs_streq(buf, "halt")) {
		e = w2_reserve(true);
		if (e)
			return e;
		mutex_lock(&w2.lock);
		w2.want_dsp = false;		/* an explicit stop: no reload at the next resume */
		mutex_unlock(&w2.lock);
		ct_w2fx_offline(false);
		halt_dsp();
		set_msg("DSP halted");
		w2_release();
		return count;
	}
	if (sysfs_streq(buf, "bypass") || sysfs_streq(buf, "dsp")) {
		e = w2_reserve(true);
		if (e)
			return e;
		if (w2.tone_ch)
			aim_front(sysfs_streq(buf, "bypass"));
		else
			e = -EINVAL;
		w2_release();
		return e ? e : count;
	}
	if (sysfs_streq(buf, "tone") || sysfs_streq(buf, "stream") || sysfs_streq(buf, "stop")) {
		e = w2_reserve(true);
		if (e)
			return e;
		if (sysfs_streq(buf, "tone") || sysfs_streq(buf, "stream"))
			e = tone_start(sysfs_streq(buf, "tone"));
		else {
			tone_stop(false);
			set_msg("tone stopped");
		}
		w2_release();
		return e ? e : count;
	}
	if (!strncmp(buf, "mode ", 5)) {
		char m[16];
		size_t l = strcspn(buf + 5, " \n");

		if (!l || l >= sizeof(m))
			return -EINVAL;
		memcpy(m, buf + 5, l);
		m[l] = 0;
		for (size_t i = 0; i < l; i++)
			if (!isalnum(m[i]) || isupper(m[i]))
				return -EINVAL;		/* the name goes into a firmware path */
		e = start_load(m);
		return e ? e : count;
	}
	if (!sysfs_streq(buf, "load"))
		return -EINVAL;
	e = start_load(NULL);
	return e ? e : count;
}


/* ---- for the 20K2 playback device (ct_w2play.c) ------------------------------------------------------------------ */
/* the loaded firmware's playback width (0 = no DSP loaded): ct_w2play.c offers stereo and this one */
u32 ct_wm20k2_play_channels(void)
{
	return READ_ONCE(w2.loaded) ? READ_ONCE(w2.stream) >> 16 : 0;
}

/* Copies up to n frames under the loop lock: get(ctx, frame, dst) fills one frame of ch words. Returns the loop's
 * description through *li (loop NULL when no stream runs). Kept in here so the loop can never be freed mid-copy. */
int ct_wm20k2_loop_access(int (*fn)(void *ctx, const struct ct_wm20k2_loop *li), void *ctx)
{
	struct ct_wm20k2_loop li = { 0 };
	unsigned long flags;
	int r;

	spin_lock_irqsave(&w2.loop_lock, flags);
	if (w2.atc && w2.pub_loop) {
		li.loop = w2.pub_loop;
		li.sa = w2.pub_sa;
		li.la = w2.pub_la;
		li.ch = w2.pub_ch;
		li.ca = ct20k2_reg_read(w2.atc->hw, 0x1A0010 + w2.pub_src * 0x100);	/* the converter's read address */
	}
	r = fn(ctx, &li);
	spin_unlock_irqrestore(&w2.loop_lock, flags);
	return r;
}

/*
 * A command to the DSP kernel (ct_winmode.c wm_task, the same X-memory boxes on the 20K2: 0x144c + 0x10 * box, +0 PC/argument,
 * +4 command, +8 0, +12 status: 1 = submit, 2 = done): add (3) / remove (5) a task, swap (0xa, new PC << 16 | old PC) - for the
 * voice effects and CMSS-3D Type (ct_w2fx.c). Only after a load (the boxes are the loaded kernel's).
 */
int ct_wm20k2_task(u32 pc, u32 cmd)
{
	u32 b, s = 0;

	if (!w2.atc || !w2.loaded)
		return -ENODEV;
	b = 0x144C + 0x10 * w2_mbox;
	w2_mbox = (w2_mbox + 1) & 3;
	wr(b, pc);
	wr(b + 4, cmd);
	wr(b + 8, 0);
	wr(b + 12, 1);
	for (int i = 0; i < 400; i++) {
		usleep_range(400, 800);
		s = rd(b + 12);
		if (s == 2 || s == 0xFFFFFFFF)
			break;
	}
	wr(b + 12, 0);
	if (s == 2)
		return 0;
	dev_warn(w2.atc->card->dev, "X-Fi 20K2: the DSP did not answer task command %u for %#x (%#x)\n", cmd, pc, s);
	return -ETIMEDOUT;
}

/* the same for the recording writer's loop (ct_w2rec.c): li->loop NULL = no recording path; ca = the writer's write address */
int ct_wm20k2_rec_access(int (*fn)(void *ctx, const struct ct_wm20k2_loop *li), void *ctx)
{
	struct ct_wm20k2_loop li = { 0 };
	unsigned long flags;
	int r;

	spin_lock_irqsave(&w2.loop_lock, flags);
	if (w2.atc && w2.pub_cap) {
		li.loop = w2.pub_cap;
		li.sa = CAP_SA;
		li.la = CAP_SA + CAP_BYTES;
		li.ch = w2.pub_cap_ch;
		li.ca = ct20k2_reg_read(w2.atc->hw, SRC2_BASE(w2.pub_cap_src) + 0x10);
	}
	r = fn(ctx, &li);
	spin_unlock_irqrestore(&w2.loop_lock, flags);
	return r;
}

static struct kobj_attribute w2_attr = __ATTR(winmode20k2, 0644, w2_show, w2_store);

/*
 * Sleep (2026-11-28, ctatc.c atc_suspend / atc_resume, as ct_winmode_suspend/resume on the 20K1): stop a running load, our
 * converters, the DSP and the Windows-mode VMEM, and lift the freeze - the normal suspend and the resume's re-init must
 * write. After the resume the DSP is loaded again (card RAM lost its contents: the full calibration runs, new tables); the
 * controls keep their values and are written after the load, the buffer stays allocated.
 */
static void stop_thread(void)
{
	struct task_struct *t;

	mutex_lock(&w2.lock);
	t = w2.thread;
	if (t)
		get_task_struct(t);
	mutex_unlock(&w2.lock);
	if (t) {
		if (kthread_stop(t) == -EINTR) {	/* stopped before thread_fn ran (Codex B5): its cleanup is ours */
			mutex_lock(&w2.lock);
			if (w2.thread == t) {
				w2.thread = NULL;
				w2.busy = false;
			}
			mutex_unlock(&w2.lock);
		}
		put_task_struct(t);
	}
}

int ct_wm20k2_suspend(struct ct_atc *atc)
{
	bool busy = false;

	if (!w2.atc || atc != w2.atc)
		return 0;		/* another card (Codex B2): not ours */
	/* no new work from here, then wait for ALL of it - the load thread and a running sysfs command (Codex B5) */
	mutex_lock(&w2.lock);
	w2.suspended = true;
	mutex_unlock(&w2.lock);
	stop_thread();
	for (int i = 0; i < 1000; i++) {
		mutex_lock(&w2.lock);
		busy = w2.busy;
		mutex_unlock(&w2.lock);
		if (!busy)
			break;
		msleep(10);
	}
	if (busy) {
		/* never tear down under a running command (Codex final B2: it went on after 10 s): this suspend is refused, the
		 * system stays awake and can try again */
		mutex_lock(&w2.lock);
		w2.suspended = false;
		mutex_unlock(&w2.lock);
		dev_warn(w2.atc->card->dev, "X-Fi 20K2: a command still runs after 10 s - suspend refused\n");
		return -EBUSY;
	}
	/* the wish survives: a second suspend during the resume's settle delay keeps it (it was recomputed from 'loaded' and lost) */
	w2.resume_load = w2.want_dsp;
	if (!w2.owned)
		return 0;		/* never took the chip over: the plain driver suspends on its own */
	ct_w2fx_suspend();
	tone_stop(false);
	rec_stop();
	halt_dsp();
	vc_restore();			/* the plain driver's table back (its suspend/resume use it) */
	w2.loaded = false;
	ct20k2_set_freeze(w2.atc->hw, false);	/* always once owned - also after a failed load (Codex B6) */
	set_msg(w2.resume_load ? "suspended (the DSP is loaded again after the resume)" : "suspended");
	return 0;
}

void ct_wm20k2_resume(struct ct_atc *atc)
{
	if (!w2.atc || atc != w2.atc)
		return;
	mutex_lock(&w2.lock);
	w2.suspended = false;
	mutex_unlock(&w2.lock);
	if (!w2.resume_load)
		return;
	w2.resume_load = false;
	w2.settle = true;
	if (start_load(NULL)) {
		set_msg("resume: the DSP load did not start");
		ct_w2fx_spdif_settle();
	}
}

/* ct_dsp_fx.c (the SVM measurement's reg_access): this firmware is loaded and running now */
bool ct_wm20k2_loaded_mode(const char *mode)
{
	bool r;

	mutex_lock(&w2.lock);
	r = w2.loaded && !w2.busy && !w2.suspended && !strcmp(w2.mode_loaded, mode);
	mutex_unlock(&w2.lock);
	return r;
}

/*
 * ct_dsp_fx.c reg_access on a Titanium (measurement only): one word of the hp load's SVM block (0x10115c..0x101184), read or
 * written while that load runs. The check and the access under w2.lock: a load, a suspend and a halt mark busy / suspended
 * under it first, so none starts in between (Codex recheck CA749EBF #1: the check released the lock before the access).
 */
int ct_wm20k2_svm_word(u32 reg, u32 *val, bool write)
{
	int e = 0;

	if ((reg & 3) || reg < 0x10115C || reg > 0x101184)
		return -EPERM;
	if (!READ_ONCE(w2.atc))
		return -ENODEV;
	mutex_lock(&w2.lock);
	if (!w2.atc || !w2.loaded || w2.busy || w2.suspended || strcmp(w2.mode_loaded, "hp"))
		e = -EBUSY;
	else if (write)
		wr(reg, *val);
	else
		*val = rd(reg);
	mutex_unlock(&w2.lock);
	return e;
}

/* ct_dsp_fx.c: the DSP's PCMs only on a qualified board (Codex final B5, 2026-11-30: on a refused board devices 6/7 played
 * into nothing while PipeWire preferred their 'X-Fi DSP' profile - silence instead of the promised plain card) */
bool ct_wm20k2_board_ok(void)
{
	return w2.board_ok;
}

/* Passive samples only. w2.lock excludes load/stop/PM reservations. PCM copies
 * continue while reading the coherent loops. Only summarize signal presence. */
static bool loop_nonzero(const u32 *p, unsigned int words)
{
	for (unsigned int i = 0; i < words; i++)
		if (READ_ONCE(p[i]))
			return true;
	return false;
}

static ssize_t silent_diag_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	static const struct { const char *name; u32 reg; } probe[] = {
		{ "gctl", 0x1b7090 }, { "pc0", 0x100e2c }, { "debug0", 0x100e30 },
		{ "pc1", 0x102e2c }, { "pc2", 0x104e2c }, { "pc3", 0x106e2c },
		{ "aim_fl", 0x1b5100 }, { "aim_fr", 0x1b5104 },
		{ "play_ctl", 0x1adc00 }, { "play_ca", 0x1adc10 },
		{ "rec_ctl", 0x1a9d00 }, { "rec_ca", 0x1a9d10 },
		{ "vmem_ctl", 0x1c7000 }, { "sub_current", 0x14005c },
	};
	ssize_t len = 0;

	mutex_lock(&w2.lock);
	if (!w2.atc || !w2.loaded || w2.busy || w2.suspended ||
	    (w2.atc->pci->subsystem_device != 0x0043 && w2.atc->pci->subsystem_device != 0x0042) || !vc.on ||
	    !w2.pub_loop || !w2.pub_cap || w2.pub_src != 220 || w2.pub_cap_src != 157 ||
	    (strcmp(w2.mode_loaded, "hp") && strcmp(w2.mode_loaded, "ent51"))) {
		len = -EBUSY;
		goto out;
	}
	len = sysfs_emit(buf, "mode=%s\n", w2.mode_loaded);
	{
		static const u32 sent[] = {
			0x144038, 0x14403c, 0x140038, 0x14003c, 0x1012d8, 0x133900, 0x133b00,
		};

		for (unsigned int i = 0; i < ARRAY_SIZE(sent); i++)
			len += sysfs_emit_at(buf, len, "sent_%x=0x%08x\n", sent[i],
					     ct20k2_diag_last_write(w2.atc->hw, sent[i]));
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(probe); i++) {
		u32 v = rd(probe[i].reg);

		len += sysfs_emit_at(buf, len, "%s=0x%08x\n", probe[i].name, v);
		if (v == U32_MAX)
			goto out;
		msleep(50);
	}
	/* XP trace 23:06, BAR4 reads at lines 1462643 and 1463154.
	 * Compare to this allocator's layout, independent of the XP values. */
	for (unsigned int i = 0; i < 2; i++) {
		u32 j = i ? VC_TANK_PAGES - 1 : 0;
		u32 v = ioread32(vc.bar4 + VC_BAR4_TABLES + 4 * (VC_TANK_FIRST + j));
		u32 expected = vc.bar4_bus + VC_BAR4_TANK + j * 0x1000;

		len += sysfs_emit_at(buf, len, "tank_pte%u_ok=%u\n", i, v == expected);
		if (v == U32_MAX)
			goto out;
		msleep(50);
	}
	dma_rmb();
	len += sysfs_emit_at(buf, len, "play_nonzero=%u\nrec_nonzero=%u\n",
			     loop_nonzero(w2.pub_loop, (w2.pub_la - w2.pub_sa) / 4),
			     loop_nonzero(w2.pub_cap, CAP_BYTES / 4));
out:
	mutex_unlock(&w2.lock);
	return len;
}

static struct kobj_attribute silent_attr = __ATTR(silent20k2, 0444, silent_diag_show, NULL);

int ct_wm20k2_init(struct ct_atc *atc, struct kobject *kobj)
{
	w2.atc = atc;
	mutex_init(&w2.lock);
	spin_lock_init(&w2.loop_lock);
	w2.msg[0] = 0;
	w2.note[0] = 0;
	/* a rebind with the module loaded (Codex B3): nothing of the last card's state counts */
	w2.owned = w2.had_load = w2.ddr_ready = w2.want_dsp = w2.loaded = w2.suspended = w2.resume_load = false;
	w2.busy = false;
	w2.thread = NULL;
	w2.mode_loaded[0] = 0;
	{
		struct pci_dev *pci = atc->pci;
		u32 st = rd(0x1B70B0), sz = rd(0x1B9014);
		unsigned int t = (st >> 4) & 3, sc = sz & 7;
		u64 bar_bytes = pci_resource_len(pci, 4);
		bool valid = st != U32_MAX && sz != U32_MAX && sc < 6;

		bool sb0880 = w2_board_sb0880(pci->subsystem_vendor, pci->subsystem_device);

		bool ram, legacy, qualified;
		u32 state[5];

		w2.ram_type = t;
		w2.ram_size = sc;
		w2.ddr_base = valid ? w2_ddr_base(t, sc) : 0;
		w2.ram_bytes = valid ? min_t(u64, bar_bytes, (2ULL << 20) << sc) : 0;
		ram = w2.ddr_base && w2_ram_fits(pci, w2.ram_bytes);
		legacy = ram && t == 0 && sc == 5;
		qualified = ram && w2_board_known(pci->subsystem_vendor, pci->subsystem_device, pci->revision, t, sc);
		w2.board_forced = !qualified && w2_force_board && sb0880 && ram &&
				  (legacy || w2_adaptive_ram);
		w2.board_ok = qualified || w2.board_forced;
		w2.adaptive_ram = w2.board_ok && !legacy;	/* the straps' settings, not the firmware file's (S=5) ones */
		dev_info(&pci->dev,
			 "X-Fi 20K2: board %04x:%04x rev %02x, straps %#x/%#x T=%u S=%u, BAR4 %#llx usable <= %#llx, DSP %s\n",
			 pci->subsystem_vendor, pci->subsystem_device, pci->revision,
			 st, sz, t, sc, bar_bytes, w2.ram_bytes, !w2.board_ok ? "refused" :
			 w2.board_forced && w2.adaptive_ram ? "available - EXPERIMENTAL DDR (untested, at your own risk)" :
			 w2.board_forced ? "available - FORCED (w2_force_board=1: not a qualified board, untested, at your own risk)" :
			 "available");
		if (st != U32_MAX && sz != U32_MAX && w2_ddr_read(state))
			dev_info(&pci->dev,
				 "X-Fi 20K2: RAM state 1b8000..10: %08x %08x %08x %08x %08x; PLL 1b7080..88: %08x %08x %08x\n",
				 state[0], state[1], state[2], state[3], state[4],
				 rd(0x1B7080), rd(0x1B7084), rd(0x1B7088));
		if (!w2.board_ok) {
			if (w2_any_board && valid)
				dev_info(&pci->dev,
					 "DDR candidate only: nominal done %#x, timing %#x; cold state and board wiring require qualification\n",
					 t == 1 || sc < 4 ? 0x1dc7e52d : 0x1dc7e64d, t == 1 ? 0x168 : 0x5e0);
			if (w2_force_board && sb0880 && !ram)
				set_msg("DSP mode not qualified: unsupported RAM type/size or aperture");
			else if (sb0880)
				set_msg("DSP mode not qualified for this board (installer: XFI_ANY_BOARD=1 enables experimental SB0880 profiles)");
			else
				set_msg("DSP mode not qualified for this board or RAM aperture");
		}
	}
	ct_w2fx_init(atc);
	{
		int err = sysfs_create_file(kobj, &w2_attr.attr);

		if (err)
			return err;
		err = sysfs_create_file(kobj, &silent_attr.attr);
		if (err)
			dev_warn(atc->card->dev, "X-Fi: silent20k2 unavailable (%d)\n", err);
		return 0;
	}
}

void ct_wm20k2_free(struct kobject *kobj)
{
	if (!w2.atc)
		return;
	sysfs_remove_file(kobj, &silent_attr.attr);
	sysfs_remove_file(kobj, &w2_attr.attr);
	stop_thread();
	ct_w2fx_free();			/* no more effect-control writes */
	if (!w2.owned) {		/* never took the chip over (Codex B1): nothing of ours to undo */
		w2.atc = NULL;
		return;
	}
	halt_dsp();			/* the DSP's delay engine uses the tank: stop it before the address space goes */
	/* every DMA user off BEFORE tone_stop(true) frees the loop buffer (2026-11-29: the recording writer 157 kept writing into
	 * it - suspend stopped it, unload did not), then the firmware's own converters, as clean_slate does before a load */
	rec_stop();
	if (rd(0x1A0000) != 0xFFFFFFFF) {
		for (u32 n = 0; n < 256; n++)
			wr(0x1A0000 + n * 0x100, 0);
		udelay(100);
	}
	tone_stop(true);		/* the playback converters (already off) and the buffer */
	vc_restore();
	ct20k2_set_freeze(w2.atc->hw, false);	/* the card goes (unload): the normal driver's teardown writes again */
	w2.atc = NULL;
}
