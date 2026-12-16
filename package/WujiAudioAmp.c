/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji audio (wuji-f 0x4): the two Awinic AW882xx smart amplifiers of the speakers.
 *
 * Android's wuji.dts, on i2c@a90000 (WujiAudioI2c.c): aw882xx_smartpa@34 (sound-channel 0, reset-gpio <&tlmm 0x72 0> = GPIO 114) and
 * aw882xx_smartpa@37 (sound-channel 1, reset-gpio <&tlmm 0x45 0> = GPIO 69); both pa-vddio-supply L1G_E0 (pmh0110_g_l1: min = max =
 * init 1.2 V, wuji.dts:8630-8633) and pa-dvdd-supply L12B_E0 (pmh0101_l12, 1.2-1.8 V, 1.8 V init, proxy-consumer-enable,
 * wuji.dts:8195-8199), aw-cali-mode "none", sync-load 1. The speakers' audio comes
 * from the primary MI2S of LPASS (canoe_snd qcom,pri-mi2s-gpios, mi2s master; pins GPIO 122 SCK, 123 DATA0, 124 DATA1, 125 WS).
 * Android's driver runs both as chip 2418 (dmesg "[Awinic][4-0034]" and "[4-0037] aw_pid_2418_get_voltage_offset", captures apfs-34 to
 * apfs-111): Awinic names its per-chip code after the id register's value, so register 0x00 should read 0x2418.
 *
 * No reference port drives an AW882xx (sheng and pandora have Cirrus CS35L43s; UniXNU's rodin and tb365fc only list theirs). What is
 * used: the device's register map facts common to the family (16-bit big-endian registers behind an 8-bit address: 0x00 ID, 0x01
 * SYSST with PLLS at bit 0, 0x02 SYSINT, 0x03 SYSINTM, 0x04 SYSCTRL with PWDN bit 0 and AMPPD bit 1, 0x05 SYSCTRL2 (mute)), the
 * reset as Awinic's driver does it (low, 1 ms, high, 2 ms), and - instead of parsing Awinic's proprietary aw882xx_acf.bin - the
 * register state Android's own driver produced, replayed: pandora's lesson (docs/AUDIO_SPEAKER.md 5.4: the amplifier settings were
 * taken from the chip as Android left it, with regmap cache bypass, because driver dumps of write-only registers lie).
 *
 * Scripts (pulled by the lead, never in the repository): /private/var/ngpu/firmware/audio/aw882xx-34.txt and aw882xx-37.txt, each the
 * output of Android's `cat /sys/bus/i2c/devices/<bus>-00<addr>/reg` (lines "reg:0xNN=0xVVVV") taken while music plays, then a line
 * "[idle]" and the same dump taken 5 s after it stopped. Any line with two hex numbers counts, so i2cget-made lists work too.
 * Only registers 0x04-0x3f are replayed: 0x00-0x03 are id, status and interrupt state, and 0x40 up hold the DSP memory window of the
 * DSP variants, test, trim and efuse registers, which a replay of a read-back value can break.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "WujiLog.h"
#include "WujiAudio.h"

#define AW_ID        0x00u
#define AW_SYSST     0x01u
#define AW_SYSCTRL   0x04u
#define AW_SYSCTRL2  0x05u
#define AW_PWDN      (1u << 0)
#define AW_AMPPD     (1u << 1)
#define AW_PLLS      (1u << 0)
#define AW_MAX_REGS  128u

static const uint8_t wa_addr[WUJI_AUDIO_AMPS] __attribute__((section("__DATA_CONST,__const"))) = {0x34, 0x37};
static const uint8_t wa_reset[WUJI_AUDIO_AMPS] __attribute__((section("__DATA_CONST,__const"))) = {114, 69};
#define WA_STR(id, text) static const char id[] __attribute__((section("__DATA_CONST,__const"))) = text
WA_STR(kAudioDir, "audio");
WA_STR(kBootArg, "wuji-f");
WA_STR(kScriptFmt, "aw882xx-%02x.txt");
WA_STR(kIdle, "[idle]");
WA_STR(kVddio, "L1G_E0");
WA_STR(kDvdd, "L12B_E0");
WA_STR(kOut, "output");
WA_STR(kIn, "input");
WA_STR(kHigh, "high");
WA_STR(kLow, "low");

typedef struct {
	uint16_t n_play, n_idle;
	uint8_t play_reg[AW_MAX_REGS], idle_reg[AW_MAX_REGS];
	uint16_t play_val[AW_MAX_REGS], idle_val[AW_MAX_REGS];
} AwScript;

static AwScript *wa_script[WUJI_AUDIO_AMPS];   /* IOMallocZeroData at load: no big static arrays in the kernel's __DATA */
static unsigned wa_present;

static int
aw_read(unsigned amp, uint8_t reg, uint16_t *value)
{
	uint8_t b[2] = {0, 0};
	int e = wuji_audio_i2c(wa_addr[amp], &reg, 1, b, 2);
	*value = (uint16_t)((b[0] << 8) | b[1]);
	return e;
}

static int
aw_write(unsigned amp, uint8_t reg, uint16_t value)
{
	const uint8_t b[3] = {reg, (uint8_t)(value >> 8), (uint8_t)value};
	return wuji_audio_i2c(wa_addr[amp], b, 3, NULL, 0);
}

/* The reset pins (DT reset-gpio <&tlmm 0x72 0> and <&tlmm 0x45 0>: flags 0, and Awinic's aw882xx_hw_reset drives the raw value low to
 * reset and high to run). Each pin read and logged before anything drives it, one "next:" line and 1.2 s pause per pin (the console
 * file flushes about once a second), so a hang names the pin. GPIO 114 and 69 are not in the DT's qcom,gpios-reserved list. */
static void
reset_pins_read(uint32_t ctl[WUJI_AUDIO_AMPS], uint32_t io[WUJI_AUDIO_AMPS])
{
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		WUJI_LOG("audio amp %#x: next: TLMM reset pin GPIO %u (read)\n", wa_addr[i], wa_reset[i]);
		IOSleep(1200);
		io[i] = 0;
		ctl[i] = wuji_audio_gpio_read(wa_reset[i], &io[i]);
		native_audio_amps[i][1] = ctl[i] << 8 | (io[i] & 0xffu);
		WUJI_LOG("audio amp %#x: reset GPIO %u control %#x io %#x (function %u, %s, %s)\n", wa_addr[i], wa_reset[i], ctl[i], io[i],
		    (ctl[i] >> 2) & 0xfu, (ctl[i] & (1u << 9)) ? kOut : kIn, (io[i] & ((ctl[i] & (1u << 9)) ? 2u : 1u)) ? kHigh : kLow);
	}
}

unsigned
wuji_audio_amp_probe(void)
{
	uint32_t flags = 0;
	PE_parse_boot_argn(kBootArg, &flags, sizeof(flags));
	const bool look = (flags & WUJI_F_AUDIO_LOOK) != 0;
	uint32_t ctl[WUJI_AUDIO_AMPS], io[WUJI_AUDIO_AMPS];
	/* apfs-109's freeze at this step was ml_io_unmap of a permanent ml_io_map window (WujiAudioI2c.c header; fixed there), not the pins. */
	reset_pins_read(ctl, io);
	/* b5 amp stage 1, both modes (look still writes no amplifier register): a clean power-on as aw882xx_hw_reset after the supplies.
	 * Resets held low (io 0 before the output enable: no high glitch into an unpowered part), skipping a pin muxed to another function
	 * or unreadable; DVDD L12B_E0 1.8 V (DT max; the panel's VDDIO) then VDDIO L1G_E0 1.2 V (a fixed rail; the UFS ref-clk pad), both
	 * mode 7 = HPM through the one RPMh owner, on only: never voted off or lower (the panel and UFS share them); 5 ms; resets high
	 * (low >= 5 ms, Awinic 1 ms); 5 ms (Awinic 2 ms). */
	bool mine[WUJI_AUDIO_AMPS];
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		mine[i] = ctl[i] != 0xffffffffu && ((ctl[i] >> 2) & 0xfu) == 0;
		if (mine[i]) {
			wuji_audio_gpio(wa_reset[i], 0, 0, 2, 0);
		} else {
			WUJI_LOG("audio amp %#x: reset GPIO %u not a GPIO (or not read): left alone\n", wa_addr[i], wa_reset[i]);
		}
	}
	(void)wuji_audio_vrm_on(kDvdd, 1800);
	(void)wuji_audio_vrm_on(kVddio, 1200);
	IOSleep(5);
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		if (mine[i]) wuji_audio_gpio(wa_reset[i], 0, 0, 2, 1);
	}
	IOSleep(5);
	int err = wuji_audio_i2c_open();
	native_audio_stats[10] = err;
	if (err) {
		WUJI_LOG("audio amp: bus not open: %d\n", err);
		return 0;
	}
	/* The id ladder (b5 amp critic), stopping at the first rung where an amplifier answers: A the bus as opened (pads 0x7, the boot
	 * loader's timing; GPIO 37's pad sampled through the first transfer), B SE4 I/O init, C the I2C pull bit, D 100 kHz. A rung with
	 * nothing to change is not retried. Reads only: register 0x00, both addresses. */
	uint16_t id[WUJI_AUDIO_AMPS] = {0, 0};
	int e[WUJI_AUDIO_AMPS] = {ENXIO, ENXIO};
	unsigned rung = 0;
	wa_present = 0;
	wuji_audio_i2c_sample_scl();
	for (unsigned r = 0; r < 4 && !wa_present; r++) {
		if (r && wuji_audio_i2c_rung(r)) continue;
		rung = r;
		for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
			e[i] = aw_read(i, AW_ID, &id[i]);
			if (!e[i]) wa_present |= 1u << i;
		}
		WUJI_LOG("audio amp: rung %c: %#x id %#06x (%d), %#x id %#06x (%d)\n", 'A' + (int)r, wa_addr[0], id[0], e[0], wa_addr[1], id[1],
		    e[1]);
	}
	/* Status reads on the amplifiers that answered: SYSST, SYSCTRL (reset default PWDN | AMPPD | HMUTE), SYSCTRL2. No write. */
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		uint16_t st = 0, sc = 0, sc2 = 0;
		if (!e[i]) {
			(void)aw_read(i, AW_SYSST, &st);
			(void)aw_read(i, AW_SYSCTRL, &sc);
			(void)aw_read(i, AW_SYSCTRL2, &sc2);
		}
		native_audio_amps[i][0] = (uint32_t)wa_addr[i] << 16 | id[i];
		native_audio_amps[i][2] = st;
		WUJI_LOG("audio amp %#x: id %#06x (Android: aw_pid_2418) sysst %#06x sysctrl %#06x sysctrl2 %#06x, rung %c (%d)\n", wa_addr[i],
		    id[i], st, sc, sc2, wa_present ? 'A' + (int)rung : '-', e[i]);
		if (e[i]) native_audio_stats[13] = native_audio_stats[13] + 1;
	}
	native_audio_stats[6] = (int32_t)wa_present;
	/* The look mode is done with the bus: SE4 unmapped and our clock votes taken back (the speaker path keeps it open for
	 * wuji_audio_amp_power). The reset pins stay released and the rails stay on (the amplifiers idle in reset-default power-down). */
	if (look) wuji_audio_i2c_close();
	return wa_present;
}

/* The next hex number at *p ("0x" prefix optional only after "0x" was seen once on the line: plain decimal is not taken). */
static bool
hex_next(const char **p, const char *end, uint32_t *out)
{
	const char *s = *p;
	while (s + 1 < end && !(s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))) {
		if (*s == '\n') return false;
		s++;
	}
	if (s + 1 >= end) return false;
	s += 2;
	uint32_t v = 0;
	unsigned digits = 0;
	for (; s < end && digits < 8; s++, digits++) {
		const char c = *s;
		const uint32_t d = (c >= '0' && c <= '9') ? (uint32_t)(c - '0') : (c >= 'a' && c <= 'f') ? (uint32_t)(c - 'a' + 10) :
		    (c >= 'A' && c <= 'F') ? (uint32_t)(c - 'A' + 10) : 16u;
		if (d == 16u) break;
		v = v << 4 | d;
	}
	if (!digits) return false;
	*p = s;
	*out = v;
	return true;
}

static void
parse(AwScript *s, const char *text, size_t size)
{
	const char *p = text, *end = text + size;
	bool idle = false;
	while (p < end) {
		const char *line = p, *eol = p;
		while (eol < end && *eol != '\n') eol++;
		if ((size_t)(eol - line) >= sizeof(kIdle) - 1 && !memcmp(line, kIdle, sizeof(kIdle) - 1)) {
			idle = true;
		} else {
			const char *q = line;
			uint32_t reg = 0, val = 0;
			if (hex_next(&q, eol, &reg) && hex_next(&q, eol, &val) && reg < 0x100 && val < 0x10000 &&
			    reg > 0x03 && reg < 0x40) {
				uint16_t *n = idle ? &s->n_idle : &s->n_play;
				if (*n < AW_MAX_REGS) {
					(idle ? s->idle_reg : s->play_reg)[*n] = (uint8_t)reg;
					(idle ? s->idle_val : s->play_val)[*n] = (uint16_t)val;
					(*n)++;
				}
			}
		}
		p = eol + 1;
	}
}

unsigned
wuji_audio_amp_load(void)
{
	unsigned loaded = 0;
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		char name[24];
		snprintf(name, sizeof(name), kScriptFmt, wa_addr[i]);
		uint8_t *data = NULL;
		size_t size = 0;
		int err = wuji_audio_file(kAudioDir, name, &data, &size);
		if (!err && !wa_script[i]) {
			wa_script[i] = IOMallocZeroData(sizeof(AwScript));
			if (!wa_script[i]) err = ENOMEM;
		}
		if (!err) {
			bzero(wa_script[i], sizeof(AwScript));
			parse(wa_script[i], (const char *)data, size);
			if (wa_script[i]->n_play) loaded |= 1u << i;
		}
		wuji_audio_file_free(data, size);
		native_audio_amps[i][3] = wa_script[i] ? (uint32_t)wa_script[i]->n_play << 16 | wa_script[i]->n_idle : 0;
		WUJI_LOG("audio amp %#x: script %s: %d, %u play / %u idle registers\n", wa_addr[i], name, err,
		    wa_script[i] ? wa_script[i]->n_play : 0, wa_script[i] ? wa_script[i]->n_idle : 0);
	}
	return loaded;
}

static bool
find(const uint8_t *regs, const uint16_t *vals, unsigned n, uint8_t reg, uint16_t *val)
{
	for (unsigned k = n; k-- > 0;) {
		if (regs[k] == reg) {
			*val = vals[k];
			return true;
		}
	}
	return false;
}

/* aw88261_dev_start's order: configuration, power on (PWDN off) with the amplifier still off, PLL lock, amplifier on, unmute. */
static bool
power_up(unsigned i)
{
	const AwScript *s = wa_script[i];
	uint16_t ctrl = 0, ctrl2 = 0, st = 0;
	if (!s || !find(s->play_reg, s->play_val, s->n_play, AW_SYSCTRL, &ctrl)) return false;
	const bool has2 = find(s->play_reg, s->play_val, s->n_play, AW_SYSCTRL2, &ctrl2);
	int e = aw_write(i, AW_SYSCTRL, (uint16_t)(ctrl | AW_PWDN | AW_AMPPD));
	for (unsigned k = 0; k < s->n_play && !e; k++) {
		if (s->play_reg[k] != AW_SYSCTRL && s->play_reg[k] != AW_SYSCTRL2) e = aw_write(i, s->play_reg[k], s->play_val[k]);
	}
	if (!e) e = aw_write(i, AW_SYSCTRL, (uint16_t)((ctrl | AW_AMPPD) & ~AW_PWDN));
	for (unsigned t = 0; t < 25 && !e; t++) {
		e = aw_read(i, AW_SYSST, &st);
		if (st & AW_PLLS) break;
		delay(2000);
	}
	native_audio_amps[i][2] = st;
	if (!e && (st & AW_PLLS)) native_audio_stats[7] |= 1 << i;
	if (!e) e = aw_write(i, AW_SYSCTRL, ctrl);
	if (!e && has2) e = aw_write(i, AW_SYSCTRL2, ctrl2);
	WUJI_LOG("audio amp %#x: up: sysctrl %#06x sysctrl2 %#06x sysst %#06x (%d)\n", wa_addr[i], ctrl, ctrl2, st, e);
	if (e) native_audio_stats[13] = native_audio_stats[13] + 1;
	return !e && (st & AW_PLLS);
}

static bool
power_down(unsigned i)
{
	const AwScript *s = wa_script[i];
	uint16_t ctrl = 0, ctrl2 = 0;
	int e = 0;
	if (s && find(s->idle_reg, s->idle_val, s->n_idle, AW_SYSCTRL, &ctrl)) {
		if (find(s->idle_reg, s->idle_val, s->n_idle, AW_SYSCTRL2, &ctrl2)) e = aw_write(i, AW_SYSCTRL2, ctrl2);
		if (!e) e = aw_write(i, AW_SYSCTRL, ctrl);
	} else {
		e = aw_read(i, AW_SYSCTRL, &ctrl);
		if (!e) e = aw_write(i, AW_SYSCTRL, (uint16_t)(ctrl | AW_PWDN | AW_AMPPD));
	}
	WUJI_LOG("audio amp %#x: down: sysctrl %#06x (%d)\n", wa_addr[i], ctrl, e);
	return !e;
}

unsigned
wuji_audio_amp_power(int on)
{
	unsigned done = 0;
	for (unsigned i = 0; i < WUJI_AUDIO_AMPS; i++) {
		if (!(wa_present & (1u << i)) || !wa_script[i]) continue;
		if (on ? power_up(i) : power_down(i)) done |= 1u << i;
	}
	return done;
}
