/* SPAZZ Voice: the signal path.
 *
 *   mic (mono) -> rumble cut -> pitch -> tone -> squash -> grit (2x)
 *     -> crush -> + extras -> broadcast band -> auto level = the voice
 *   voice -> doubler, echo, reverb (stereo)
 *   out = original voice -> styled voice by "amount", then a soft limit
 *
 * The auto level keeps every style about as loud as your normal voice, so
 * switching styles on air doesn't jump in volume. */

#include "voice-dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define TWO_PI 6.28318530717958647692f
#define DENORM 1e-18f

static inline float clampf(float x, float a, float b)
{
	return x < a ? a : (x > b ? b : x);
}

static inline float db2lin(float db)
{
	return powf(10.0f, db / 20.0f);
}

/* one-pole smoothing coefficient for a time constant */
static inline float tc(float ms, float fs)
{
	if (ms <= 0.0f)
		return 0.0f;
	return expf(-1.0f / (0.001f * ms * fs));
}

/* ------------------------------------------------------------------ */
/* biquads (RBJ cookbook), transposed direct form II                   */

struct bq {
	float b0, b1, b2, a1, a2;
	float z1, z2;
};

static inline float bq_run(struct bq *f, float x)
{
	float y = f->b0 * x + f->z1;
	f->z1 = f->b1 * x - f->a1 * y + f->z2;
	f->z2 = f->b2 * x - f->a2 * y;
	return y;
}

static void bq_pass(struct bq *f)
{
	f->b0 = 1.0f;
	f->b1 = f->b2 = f->a1 = f->a2 = 0.0f;
}

static void bq_set(struct bq *f, double b0, double b1, double b2, double a0, double a1, double a2)
{
	f->b0 = (float)(b0 / a0);
	f->b1 = (float)(b1 / a0);
	f->b2 = (float)(b2 / a0);
	f->a1 = (float)(a1 / a0);
	f->a2 = (float)(a2 / a0);
}

static void bq_lp(struct bq *f, double hz, double q, double fs)
{
	if (hz <= 0.0 || hz >= fs * 0.49) {
		bq_pass(f);
		return;
	}
	double w = 2.0 * M_PI * hz / fs, c = cos(w), a = sin(w) / (2.0 * q);
	bq_set(f, (1.0 - c) / 2.0, 1.0 - c, (1.0 - c) / 2.0, 1.0 + a, -2.0 * c, 1.0 - a);
}

static void bq_hp(struct bq *f, double hz, double q, double fs)
{
	if (hz <= 0.0 || hz >= fs * 0.49) {
		bq_pass(f);
		return;
	}
	double w = 2.0 * M_PI * hz / fs, c = cos(w), a = sin(w) / (2.0 * q);
	bq_set(f, (1.0 + c) / 2.0, -(1.0 + c), (1.0 + c) / 2.0, 1.0 + a, -2.0 * c, 1.0 - a);
}

static void bq_peak(struct bq *f, double hz, double db, double q, double fs)
{
	if (hz <= 0.0 || db == 0.0 || hz >= fs * 0.49) {
		bq_pass(f);
		return;
	}
	double A = pow(10.0, db / 40.0), w = 2.0 * M_PI * hz / fs, c = cos(w), a = sin(w) / (2.0 * q);
	bq_set(f, 1.0 + a * A, -2.0 * c, 1.0 - a * A, 1.0 + a / A, -2.0 * c, 1.0 - a / A);
}

static void bq_shelf(struct bq *f, double hz, double db, double fs, int high)
{
	if (hz <= 0.0 || db == 0.0 || hz >= fs * 0.49) {
		bq_pass(f);
		return;
	}
	double A = pow(10.0, db / 40.0), w = 2.0 * M_PI * hz / fs, c = cos(w), s = sin(w);
	double a = s / 2.0 * sqrt(2.0); /* shelf slope 1 */
	double sq = 2.0 * sqrt(A) * a;
	if (!high)
		bq_set(f, A * ((A + 1) - (A - 1) * c + sq), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sq),
		       (A + 1) + (A - 1) * c + sq, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sq);
	else
		bq_set(f, A * ((A + 1) + (A - 1) * c + sq), -2 * A * ((A - 1) + (A + 1) * c),
		       A * ((A + 1) + (A - 1) * c - sq), (A + 1) - (A - 1) * c + sq, 2 * ((A - 1) - (A + 1) * c),
		       (A + 1) - (A - 1) * c - sq);
}

/* 4th-order Butterworth = two biquads */
struct bw4 {
	struct bq s[2];
};

static void bw4_lp(struct bw4 *f, double hz, double fs)
{
	bq_lp(&f->s[0], hz, 0.54119610, fs);
	bq_lp(&f->s[1], hz, 1.30656296, fs);
}

static void bw4_hp(struct bw4 *f, double hz, double fs)
{
	bq_hp(&f->s[0], hz, 0.54119610, fs);
	bq_hp(&f->s[1], hz, 1.30656296, fs);
}

static inline float bw4_run(struct bw4 *f, float x)
{
	return bq_run(&f->s[1], bq_run(&f->s[0], x));
}

/* one-pole lowpass */
static inline float op_lp(float *z, float a, float x)
{
	*z = x + a * (*z - x);
	return *z;
}

static float op_coef(float hz, float fs)
{
	if (hz <= 0.0f)
		return 0.0f;
	return expf(-TWO_PI * hz / fs);
}

/* ------------------------------------------------------------------ */
/* fast noise                                                          */

static inline uint32_t xr(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static inline float rnd(uint32_t *s) /* -1..1 */
{
	return (float)(xr(s) >> 8) * (2.0f / 16777216.0f) - 1.0f;
}

static inline float rnd01(uint32_t *s)
{
	return (float)(xr(s) >> 8) * (1.0f / 16777216.0f);
}

/* ------------------------------------------------------------------ */
/* delay lines (power-of-two)                                          */

struct dline {
	float *buf;
	uint32_t mask, w;
};

static int dl_init(struct dline *d, uint32_t min_len)
{
	uint32_t n = 1;
	while (n < min_len)
		n <<= 1;
	d->buf = calloc(n, sizeof(float));
	d->mask = n - 1;
	d->w = 0;
	return d->buf != NULL;
}

static void dl_free(struct dline *d)
{
	free(d->buf);
	d->buf = NULL;
}

static void dl_clear(struct dline *d)
{
	if (d->buf)
		memset(d->buf, 0, (d->mask + 1) * sizeof(float));
}

static inline void dl_push(struct dline *d, float x)
{
	d->buf[d->w] = x;
	d->w = (d->w + 1) & d->mask;
}

/* the sample written `delay` samples ago (1 = the last one), linear */
static inline float dl_lin(const struct dline *d, float delay)
{
	float fl = floorf(delay);
	uint32_t i = (uint32_t)fl;
	float f = delay - fl;
	float a = d->buf[(d->w - i) & d->mask];
	float b = d->buf[(d->w - i - 1) & d->mask];
	return a + (b - a) * f;
}

/* cubic (Catmull-Rom), for the pitch shifter */
static inline float dl_cubic(const struct dline *d, float delay)
{
	float fl = floorf(delay);
	uint32_t i = (uint32_t)fl;
	float f = delay - fl;
	float y0 = d->buf[(d->w - i + 1) & d->mask];
	float y1 = d->buf[(d->w - i) & d->mask];
	float y2 = d->buf[(d->w - i - 1) & d->mask];
	float y3 = d->buf[(d->w - i - 2) & d->mask];
	float c1 = 0.5f * (y2 - y0);
	float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
	float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
	return ((c3 * f + c2) * f + c1) * f + y1;
}

/* ------------------------------------------------------------------ */
/* 2x oversampler for the grit                                         */

#define OS_TAPS 47
static float os_h[OS_TAPS];
static int os_ready;

static void os_design(void)
{
	if (os_ready)
		return;
	const int mid = OS_TAPS / 2;
	double sum = 0.0;
	for (int n = 0; n < OS_TAPS; n++) {
		double k = n - mid;
		double sinc = k == 0 ? 0.5 : sin(M_PI * 0.5 * k) / (M_PI * k);
		/* Kaiser-ish: Blackman-Harris */
		double x = 2.0 * M_PI * n / (OS_TAPS - 1);
		double w = 0.35875 - 0.48829 * cos(x) + 0.14128 * cos(2 * x) - 0.01168 * cos(3 * x);
		os_h[n] = (float)(sinc * w);
		sum += os_h[n];
	}
	for (int n = 0; n < OS_TAPS; n++)
		os_h[n] = (float)(os_h[n] / sum);
	os_ready = 1;
}

/* Half-band filter: apart from the middle tap, every second tap is zero, and
 * so is every second sample going up. Only the 24 that count are worked out,
 * two at a time (the filter is symmetric). */
#define HB 24
struct os2 {
	float x[HB * 2], a[HB * 2], b[HB * 2]; /* each written twice, so reads never wrap */
	int i;
};

static inline float hb(const float *newest)
{
	float acc = 0.0f;
	for (int m = 0; m < HB / 2; m++)
		acc += os_h[2 * m] * (newest[-m] + newest[m - (HB - 1)]);
	return acc;
}

/* ------------------------------------------------------------------ */
/* the reverb: 8-line feedback delay network                           */

#define FDN 8
static const float fdn_ms[FDN] = {29.7f, 37.1f, 41.1f, 43.7f, 53.1f, 59.9f, 67.7f, 73.3f};
static const float ap_ms[4] = {4.77f, 3.59f, 12.73f, 9.31f};
static const float er_ms[6] = {7.1f, 11.3f, 17.9f, 23.3f, 31.7f, 41.9f};
static const float er_gain[6] = {0.80f, -0.68f, 0.56f, -0.47f, 0.38f, -0.30f};

struct reverb {
	struct dline pre;
	struct dline ap[4];
	struct dline line[FDN];
	float len[FDN], g[FDN], damp_z[FDN], lfo[FDN], lfo_rate[FDN];
	float mod[FDN], mod_step[FDN]; /* the wobble, worked out every 32 samples */
	int mod_n;
	float ap_len[4];
	float damp_a, lowcut_z, lowcut_a;
	float pre_len, er_len[6], er_level, out_gain;
};

/* ------------------------------------------------------------------ */

/* A gain worked out every CTL samples and slid to in between: logs and
 * powers are the slow part, and nobody hears a gain change in 0.17 ms. */
#define CTL 8
struct ramp {
	float g, step;
};

static inline void ramp_to(struct ramp *r, float target)
{
	r->step = (target - r->g) * (1.0f / CTL);
}

struct voice {
	float fs;
	int ctl;
	struct ramp r_comp, r_pre, r_level;
	/* time constants, worked out once */
	float k_talk_rel, k_talk_on, k_talk_off, k_fast, k_slow, k_amount, crush_q;
	int style;
	struct voice_style p;
	struct voice_knobs k;

	struct bq dc;
	struct dline pitch;
	float pitch_phase, pitch_ratio, pitch_win;
	int pitch_on;

	struct bw4 hpf, lpf, post_hpf, post_lpf;
	struct bq low, high, pk[4], post_pk;

	float comp_env, comp_gain_db, comp_att, comp_rel, comp_det;

	struct os2 os;
	float drive, drive_post;

	float crush_phase, crush_held;

	/* talk detection, for extras */
	float talk_env, talk_hold, talk_smooth;
	int talking;
	float tx_hold; /* a "transmission" lasts until a real pause */
	int tx;
	float squelch_t, quindar_t, quindar_hz;
	float crackle_z, hiss_z, hum_phase;
	uint32_t rng;

	/* input leveler (styles behave the same at any mic gain) and the auto
	 * level that brings the result back to your normal loudness */
	float raw_ms, pre_db;
	float in_ms, out_ms, level_db, ms_a;
	float warm; /* seconds of talking since the style changed */
	float hum_wave[513];

	/* space */
	struct dline dbl;
	float dbl_phase;
	struct dline echo[2];
	float echo_z[2];
	struct reverb rv;

	float amount_s; /* smoothed knobs */
};

/* ------------------------------------------------------------------ */
/* styles                                                              */


const struct voice_style voice_styles[] = {
	{
		.id = "newscaster50",
		.name = "1950s Newscaster",
		.about = "Warm tube radio, tight and punchy, with a whisper of vinyl crackle.",
		.hpf_hz = 170, .lpf_hz = 7000,
		.pk_hz = {420, 1900, 3200, 0}, .pk_db = {2.0f, 4.5f, -1.5f, 0}, .pk_q = {1.0f, 0.9f, 1.4f, 1},
		.comp_thr_db = -24, .comp_ratio = 4, .comp_att_ms = 6, .comp_rel_ms = 120,
		.drive_db = 10, .sat = 1,
		.post_hpf_hz = 210, .post_lpf_hz = 5200, .post_pk_hz = 2600, .post_pk_db = 2.0f, .post_pk_q = 1.1f,
		.crackle = 0.30f, .hiss = 0.18f, .hum = 0.10f, .hum_hz = 60, .hum_buzz = 1.6f,
		.rev_mix = 0.075f, .rev_rt60 = 0.45f, .rev_pre_ms = 6, .rev_size = 0.40f, .rev_damp_hz = 4200,
		.rev_er = 0.6f, .rev_lowcut_hz = 300,
	},
	{
		.id = "radio30s",
		.name = "1930s Radio Serial",
		.about = "Narrow, crunchy AM broadcast from grandpa's cabinet radio: crackle, hiss and hum.",
		.hpf_hz = 300, .lpf_hz = 4200,
		.pk_hz = {900, 1600, 0, 0}, .pk_db = {2.0f, 5.0f, 0, 0}, .pk_q = {1.0f, 0.8f, 1, 1},
		.comp_thr_db = -28, .comp_ratio = 6, .comp_att_ms = 4, .comp_rel_ms = 100,
		.drive_db = 16, .sat = 1,
		.post_hpf_hz = 350, .post_lpf_hz = 3200, .post_pk_hz = 1200, .post_pk_db = 2.5f, .post_pk_q = 0.9f,
		.crackle = 0.85f, .hiss = 0.45f, .hum = 0.30f, .hum_hz = 60, .hum_buzz = 1.2f,
		.rev_mix = 0.055f, .rev_rt60 = 0.35f, .rev_pre_ms = 4, .rev_size = 0.35f, .rev_damp_hz = 3000,
		.rev_er = 0.7f, .rev_lowcut_hz = 400,
	},
	{
		.id = "church",
		.name = "Church Echo",
		.about = "Your voice in a stone cathedral: a long, soft tail that blooms after every word.",
		.hpf_hz = 85, .high_hz = 9000, .high_db = -2.0f,
		.pk_hz = {250, 3000, 0, 0}, .pk_db = {-1.5f, 1.5f, 0, 0}, .pk_q = {0.8f, 0.7f, 1, 1},
		.comp_thr_db = -24, .comp_ratio = 2.5f, .comp_att_ms = 12, .comp_rel_ms = 200,
		.rev_mix = 0.55f, .rev_rt60 = 4.8f, .rev_pre_ms = 45, .rev_size = 2.0f, .rev_damp_hz = 5200,
		.rev_er = 0.55f, .rev_lowcut_hz = 180,
	},
	{
		.id = "fmdj",
		.name = "Late-Night FM DJ",
		.about = "Silky, close and bassy, like a quiet storm host at 2 AM. Smooth as butter.",
		.hpf_hz = 55, .low_hz = 140, .low_db = 5.0f, .high_hz = 11000, .high_db = 4.0f,
		.pk_hz = {350, 3500, 7200, 0}, .pk_db = {-2.5f, 1.5f, -2.0f, 0}, .pk_q = {1.0f, 0.9f, 3.0f, 1},
		.comp_thr_db = -30, .comp_ratio = 5, .comp_att_ms = 4, .comp_rel_ms = 180,
		.drive_db = 4, .sat = 3,
		.rev_mix = 0.07f, .rev_rt60 = 1.1f, .rev_pre_ms = 22, .rev_size = 0.7f, .rev_damp_hz = 9000,
		.rev_er = 0.15f, .rev_lowcut_hz = 450,
	},
	{
		.id = "stadium",
		.name = "Stadium Announcer",
		.about = "LADIES AND GENTLEMEN! A big PA voice bouncing around a packed arena.",
		.hpf_hz = 140, .high_hz = 8000, .high_db = -2.0f,
		.pk_hz = {250, 2800, 0, 0}, .pk_db = {-3.0f, 4.0f, 0, 0}, .pk_q = {1.0f, 0.8f, 1, 1},
		.comp_thr_db = -26, .comp_ratio = 4, .comp_att_ms = 3, .comp_rel_ms = 120,
		.drive_db = 5, .sat = 1,
		.post_lpf_hz = 9000,
		.echo_ms = 310, .echo_fb = 0.38f, .echo_lpf_hz = 2500, .echo_mix = 0.26f, .echo_pingpong = 1,
		.rev_mix = 0.32f, .rev_rt60 = 2.6f, .rev_pre_ms = 60, .rev_size = 1.8f, .rev_damp_hz = 3500,
		.rev_er = 0.7f, .rev_lowcut_hz = 250,
	},
	{
		.id = "walkie",
		.name = "Walkie-Talkie",
		.about = "Crunchy two-way radio, with the kssht of squelch when you let go. Over.",
		.hpf_hz = 450, .lpf_hz = 3400,
		.pk_hz = {1800, 0, 0, 0}, .pk_db = {6.0f, 0, 0, 0}, .pk_q = {1.2f, 1, 1, 1},
		.comp_thr_db = -32, .comp_ratio = 10, .comp_att_ms = 1, .comp_rel_ms = 60,
		.drive_db = 22, .sat = 2, .crush_hz = 8000, .crush_bits = 8,
		.post_hpf_hz = 500, .post_lpf_hz = 2900,
		.hiss = 0.40f, .squelch = 1.0f,
	},
	{
		.id = "phone",
		.name = "Phone Call-In",
		.about = "Caller on line two, you're on the air! Thin, boxy landline sound.",
		.hpf_hz = 320, .lpf_hz = 3400,
		.pk_hz = {1200, 2500, 0, 0}, .pk_db = {3.0f, 1.5f, 0, 0}, .pk_q = {1.0f, 1.2f, 1, 1},
		.comp_thr_db = -28, .comp_ratio = 4, .comp_att_ms = 5, .comp_rel_ms = 100,
		.drive_db = 8, .sat = 3, .crush_bits = 12,
		.post_hpf_hz = 300, .post_lpf_hz = 3400,
		.hiss = 0.06f,
	},
	{
		.id = "trailer",
		.name = "Movie Trailer Voice",
		.about = "In a world... where every sentence is deeper, bigger and way more dramatic.",
		.pitch_st = -3.5f,
		.hpf_hz = 45, .low_hz = 110, .low_db = 6.0f,
		.pk_hz = {300, 4000, 0, 0}, .pk_db = {-2.0f, 2.0f, 0, 0}, .pk_q = {1.2f, 0.8f, 1, 1},
		.comp_thr_db = -28, .comp_ratio = 6, .comp_att_ms = 2, .comp_rel_ms = 150,
		.drive_db = 6, .sat = 1,
		.rev_mix = 0.18f, .rev_rt60 = 2.2f, .rev_pre_ms = 35, .rev_size = 1.6f, .rev_damp_hz = 4000,
		.rev_er = 0.3f, .rev_lowcut_hz = 220,
	},
	{
		.id = "airport",
		.name = "Airport PA",
		.about = "Now boarding... a horn speaker echoing through a huge terminal.",
		.hpf_hz = 300, .lpf_hz = 5500,
		.pk_hz = {1100, 2400, 0, 0}, .pk_db = {5.0f, 4.0f, 0, 0}, .pk_q = {2.5f, 3.0f, 1, 1},
		.comp_thr_db = -26, .comp_ratio = 5, .comp_att_ms = 4, .comp_rel_ms = 120,
		.drive_db = 7, .sat = 1,
		.post_lpf_hz = 5000,
		.echo_ms = 140, .echo_fb = 0.20f, .echo_lpf_hz = 2000, .echo_mix = 0.12f,
		.rev_mix = 0.40f, .rev_rt60 = 3.2f, .rev_pre_ms = 30, .rev_size = 1.9f, .rev_damp_hz = 3000,
		.rev_er = 0.8f, .rev_lowcut_hz = 300,
	},
	{
		.id = "documentary",
		.name = "Nature Documentary",
		.about = "Hushed, warm and close. Here we see the streamer, in her natural habitat.",
		.hpf_hz = 70, .low_hz = 180, .low_db = 2.0f, .high_hz = 10000, .high_db = 1.5f,
		.pk_hz = {2500, 0, 0, 0}, .pk_db = {1.0f, 0, 0, 0}, .pk_q = {0.7f, 1, 1, 1},
		.comp_thr_db = -32, .comp_ratio = 3, .comp_att_ms = 10, .comp_rel_ms = 200,
		.drive_db = 2, .sat = 3,
		.rev_mix = 0.06f, .rev_rt60 = 0.6f, .rev_pre_ms = 10, .rev_size = 0.5f, .rev_damp_hz = 6000,
		.rev_er = 0.4f, .rev_lowcut_hz = 300,
	},
	{
		.id = "megaphone",
		.name = "Megaphone",
		.about = "Bullhorn crunch, for very important announcements outdoors.",
		.hpf_hz = 600, .lpf_hz = 4200,
		.pk_hz = {1500, 0, 0, 0}, .pk_db = {8.0f, 0, 0, 0}, .pk_q = {1.5f, 1, 1, 1},
		.comp_thr_db = -26, .comp_ratio = 8, .comp_att_ms = 2, .comp_rel_ms = 80,
		.drive_db = 24, .sat = 2,
		.post_hpf_hz = 650, .post_lpf_hz = 3800, .post_pk_hz = 2200, .post_pk_db = 4.0f, .post_pk_q = 2.0f,
		.echo_ms = 90, .echo_fb = 0.10f, .echo_lpf_hz = 2500, .echo_mix = 0.15f,
		.rev_mix = 0.08f, .rev_rt60 = 0.9f, .rev_pre_ms = 20, .rev_size = 1.2f, .rev_damp_hz = 3000,
		.rev_er = 0.3f, .rev_lowcut_hz = 500,
	},
	{
		.id = "mission",
		.name = "Mission Control",
		.about = "Apollo-era space radio, with the famous beep at the start and end of every line.",
		.hpf_hz = 350, .lpf_hz = 3200,
		.pk_hz = {1600, 0, 0, 0}, .pk_db = {4.0f, 0, 0, 0}, .pk_q = {1.0f, 1, 1, 1},
		.comp_thr_db = -30, .comp_ratio = 8, .comp_att_ms = 2, .comp_rel_ms = 80,
		.drive_db = 14, .sat = 1, .crush_bits = 10,
		.post_hpf_hz = 400, .post_lpf_hz = 3000,
		.hiss = 0.35f, .quindar = 1.0f,
	},
	{
		.id = "gameshow",
		.name = "Game Show Host",
		.about = "Bright, shiny and a little doubled. Come on down!",
		.hpf_hz = 90, .low_hz = 150, .low_db = 2.0f, .high_hz = 9500, .high_db = 5.0f,
		.pk_hz = {3200, 0, 0, 0}, .pk_db = {3.0f, 0, 0, 0}, .pk_q = {0.8f, 1, 1, 1},
		.comp_thr_db = -28, .comp_ratio = 5, .comp_att_ms = 3, .comp_rel_ms = 120,
		.drive_db = 3, .sat = 3,
		.dbl = 0.35f,
		.rev_mix = 0.12f, .rev_rt60 = 1.4f, .rev_pre_ms = 25, .rev_size = 0.9f, .rev_damp_hz = 10000,
		.rev_er = 0.2f, .rev_lowcut_hz = 500,
	},
	{
		.id = "cave",
		.name = "Cave Echo",
		.about = "Hello... hello... hello... Deep, dark echoes off wet stone.",
		.hpf_hz = 80, .lpf_hz = 7000, .high_hz = 5000, .high_db = -4.0f,
		.comp_thr_db = -24, .comp_ratio = 2, .comp_att_ms = 10, .comp_rel_ms = 200,
		.echo_ms = 420, .echo_fb = 0.45f, .echo_lpf_hz = 1600, .echo_mix = 0.35f, .echo_pingpong = 1,
		.rev_mix = 0.38f, .rev_rt60 = 3.5f, .rev_pre_ms = 25, .rev_size = 1.7f, .rev_damp_hz = 1800,
		.rev_er = 0.9f, .rev_lowcut_hz = 120,
	},
	{
		.id = "drivethru",
		.name = "Drive-Thru Speaker",
		.about = "Welcome to SPAZZ Burger, can I take your order? Buzzy, blown-out little speaker.",
		.hpf_hz = 500, .lpf_hz = 3000,
		.pk_hz = {1300, 0, 0, 0}, .pk_db = {7.0f, 0, 0, 0}, .pk_q = {2.0f, 1, 1, 1},
		.comp_thr_db = -32, .comp_ratio = 10, .comp_att_ms = 1, .comp_rel_ms = 60,
		.drive_db = 20, .sat = 2, .crush_hz = 9000, .crush_bits = 7,
		.post_hpf_hz = 550, .post_lpf_hz = 2600,
		.hiss = 0.20f, .hum = 0.55f, .hum_hz = 120, .hum_buzz = 0.6f,
	},
};

const int voice_style_count = (int)(sizeof(voice_styles) / sizeof(voice_styles[0]));

int voice_style_find(const char *id)
{
	if (!id)
		return 0;
	for (int i = 0; i < voice_style_count; i++)
		if (strcmp(voice_styles[i].id, id) == 0)
			return i;
	return 0;
}

/* ------------------------------------------------------------------ */
/* setup                                                               */

static void rv_setup(struct reverb *r, const struct voice_style *p, float fs)
{
	const float size = clampf(p->rev_size > 0.0f ? p->rev_size : 1.0f, 0.2f, 2.5f);
	const float rt = clampf(p->rev_rt60 > 0.0f ? p->rev_rt60 : 1.0f, 0.1f, 12.0f);
	for (int i = 0; i < FDN; i++) {
		r->len[i] = fdn_ms[i] * size * 0.001f * fs;
		r->g[i] = powf(10.0f, -3.0f * r->len[i] / (rt * fs));
		r->lfo_rate[i] = TWO_PI * (0.11f + 0.047f * (float)i) / fs;
	}
	const float apsz = size < 1.0f ? size : 1.0f;
	for (int i = 0; i < 4; i++)
		r->ap_len[i] = ap_ms[i] * apsz * 0.001f * fs;
	r->damp_a = op_coef(p->rev_damp_hz > 0.0f ? p->rev_damp_hz : 8000.0f, fs);
	r->lowcut_a = op_coef(p->rev_lowcut_hz > 0.0f ? p->rev_lowcut_hz : 100.0f, fs);
	r->pre_len = clampf(p->rev_pre_ms, 0.0f, 200.0f) * 0.001f * fs + 1.0f;
	for (int i = 0; i < 6; i++)
		r->er_len[i] = r->pre_len + er_ms[i] * size * 0.001f * fs;
	r->er_level = p->rev_er;
	/* roughly level the tail across room sizes */
	r->out_gain = 1.8f / sqrtf(1.0f + rt);
}

void voice_set(struct voice *v, int style, const struct voice_knobs *k)
{
	if (style < 0 || style >= voice_style_count)
		style = 0;
	const int changed = style != v->style;
	v->style = style;
	v->p = voice_styles[style];
	v->k = *k;
	const struct voice_style *p = &v->p;
	const float fs = v->fs;

	v->pitch_on = p->pitch_st != 0.0f;
	v->pitch_ratio = powf(2.0f, p->pitch_st / 12.0f);
	v->pitch_win = 0.045f * fs;

	bw4_hp(&v->hpf, p->hpf_hz, fs);
	bw4_lp(&v->lpf, p->lpf_hz, fs);
	bq_shelf(&v->low, p->low_hz, p->low_db, fs, 0);
	bq_shelf(&v->high, p->high_hz, p->high_db, fs, 1);
	for (int i = 0; i < 4; i++)
		bq_peak(&v->pk[i], p->pk_hz[i], p->pk_db[i], p->pk_q[i] > 0 ? p->pk_q[i] : 1.0f, fs);
	bw4_hp(&v->post_hpf, p->post_hpf_hz, fs);
	bw4_lp(&v->post_lpf, p->post_lpf_hz, fs);
	bq_peak(&v->post_pk, p->post_pk_hz, p->post_pk_db, p->post_pk_q > 0 ? p->post_pk_q : 1.0f, fs);

	/* stepped every CTL samples */
	v->comp_att = tc(p->comp_att_ms > 0 ? p->comp_att_ms : 5.0f, fs / CTL);
	v->comp_rel = tc(p->comp_rel_ms > 0 ? p->comp_rel_ms : 120.0f, fs / CTL);
	v->crush_q = p->crush_bits > 0.0f ? powf(2.0f, p->crush_bits - 1.0f) : 0.0f;
	v->comp_det = tc(8.0f, fs);

	v->drive = db2lin(p->drive_db);
	/* small signals keep their level; loud ones get squashed */
	v->drive_post = p->sat == 0 ? 1.0f : 1.0f / v->drive;

	rv_setup(&v->rv, p, fs);
	for (int i = 0; p->hum > 0.0f && i <= 512; i++) {
		float h = 0.0f;
		for (int n = 1; n <= 8; n++)
			h += sinf(TWO_PI * (float)(i * n) / 512.0f) / powf((float)n, p->hum_buzz > 0 ? p->hum_buzz : 1.5f);
		v->hum_wave[i] = h;
	}

	if (changed) {
		/* a new style finds its level again quickly */
		v->warm = 0.0f;
		v->comp_gain_db = 0.0f;
	}
}

static void voice_free_all(struct voice *v)
{
	dl_free(&v->pitch);
	dl_free(&v->dbl);
	dl_free(&v->echo[0]);
	dl_free(&v->echo[1]);
	dl_free(&v->rv.pre);
	for (int i = 0; i < 4; i++)
		dl_free(&v->rv.ap[i]);
	for (int i = 0; i < FDN; i++)
		dl_free(&v->rv.line[i]);
}

struct voice *voice_create(uint32_t sample_rate)
{
	os_design();
	struct voice *v = calloc(1, sizeof(*v));
	if (!v)
		return NULL;
	v->fs = (float)(sample_rate ? sample_rate : 48000);
	const float fs = v->fs;
	int ok = 1;
	ok &= dl_init(&v->pitch, (uint32_t)(0.1f * fs) + 8);
	ok &= dl_init(&v->dbl, (uint32_t)(0.05f * fs) + 8);
	ok &= dl_init(&v->echo[0], (uint32_t)(1.6f * fs));
	ok &= dl_init(&v->echo[1], (uint32_t)(1.6f * fs));
	ok &= dl_init(&v->rv.pre, (uint32_t)(0.32f * fs));
	for (int i = 0; i < 4; i++)
		ok &= dl_init(&v->rv.ap[i], (uint32_t)(0.02f * fs) + 8);
	for (int i = 0; i < FDN; i++)
		ok &= dl_init(&v->rv.line[i], (uint32_t)(0.2f * fs) + 64);
	if (!ok) {
		voice_free_all(v);
		free(v);
		return NULL;
	}

	bq_hp(&v->dc, 40.0, 0.7071, fs);
	v->rng = 0x9E3779B9u;
	v->ms_a = tc(300.0f, fs);
	v->k_talk_rel = tc(80.0f, fs);
	v->k_talk_on = tc(25.0f, fs);
	v->k_talk_off = tc(300.0f, fs);
	v->k_fast = tc(250.0f, fs / CTL);
	v->k_slow = tc(2000.0f, fs / CTL);
	v->k_amount = tc(30.0f, fs);
	v->r_comp.g = v->r_pre.g = v->r_level.g = 1.0f;
	v->style = -1;
	struct voice_knobs k = {1.0f, 1.0f, 1.0f, 0.0f};
	voice_set(v, 0, &k);
	v->amount_s = k.amount;
	return v;
}

void voice_destroy(struct voice *v)
{
	if (!v)
		return;
	voice_free_all(v);
	free(v);
}

void voice_reset(struct voice *v)
{
	dl_clear(&v->pitch);
	dl_clear(&v->dbl);
	dl_clear(&v->echo[0]);
	dl_clear(&v->echo[1]);
	dl_clear(&v->rv.pre);
	for (int i = 0; i < 4; i++)
		dl_clear(&v->rv.ap[i]);
	for (int i = 0; i < FDN; i++) {
		dl_clear(&v->rv.line[i]);
		v->rv.damp_z[i] = 0.0f;
	}
	memset(&v->os, 0, sizeof(v->os));
	v->echo_z[0] = v->echo_z[1] = 0.0f;
	v->comp_env = 0.0f;
	v->comp_gain_db = 0.0f;
	v->level_db = 0.0f;
	v->pre_db = 0.0f;
	v->warm = 0.0f;
}

/* ------------------------------------------------------------------ */
/* per sample                                                          */

static inline float saturate(int type, float x)
{
	switch (type) {
	case 1: { /* tube: asymmetric, even harmonics */
		const float b = 0.18f;
		return tanhf(x + b) - 0.17808087f; /* tanh(b) */
	}
	case 2: { /* hard, with a rounded knee */
		float a = fabsf(x);
		const float a2 = a * a;
		float y = a / sqrtf(cbrtf(1.0f + a2 * a2 * a2));
		return x < 0 ? -y : y;
	}
	case 3: /* tape: gentle */
		return x / sqrtf(1.0f + x * x);
	default:
		return x;
	}
}

static inline float grit(struct voice *v, float x)
{
	if (v->p.sat == 0 || v->drive <= 1.0001f)
		return x;
	struct os2 *o = &v->os;
	const int i = o->i;
	o->i = i + 1 == HB ? 0 : i + 1;
	/* up: one of the two new samples is just the input, a little later */
	o->x[i] = o->x[i + HB] = 2.0f * x;
	const float *xn = &o->x[i + HB];
	const float mid = os_h[OS_TAPS / 2];
	const float y0 = hb(xn), y1 = mid * xn[-(OS_TAPS / 2 / 2)];
	o->a[i] = o->a[i + HB] = saturate(v->p.sat, y0 * v->drive);
	o->b[i] = o->b[i + HB] = saturate(v->p.sat, y1 * v->drive);
	/* and down again */
	return (hb(&o->b[i + HB]) + mid * o->a[i + HB - OS_TAPS / 2 / 2]) * v->drive_post;
}

static inline float pitch_shift(struct voice *v, float x)
{
	dl_push(&v->pitch, x);
	if (!v->pitch_on)
		return x;
	const float W = v->pitch_win;
	v->pitch_phase += (1.0f - v->pitch_ratio) / W;
	v->pitch_phase -= floorf(v->pitch_phase);
	float out = 0.0f;
	for (int i = 0; i < 2; i++) {
		float ph = v->pitch_phase + 0.5f * (float)i;
		ph -= floorf(ph);
		float s = sinf((float)M_PI * ph);
		out += dl_cubic(&v->pitch, 3.0f + ph * W) * s * s;
	}
	return out;
}

static inline float compress(struct voice *v, float x)
{
	if (v->p.comp_ratio <= 1.0f)
		return x;
	v->comp_env = v->comp_det * v->comp_env + (1.0f - v->comp_det) * x * x;
	if (v->ctl == 0) {
		const float lvl = 10.0f * log10f(v->comp_env + 1e-12f);
		const float knee = 6.0f, over = lvl - v->p.comp_thr_db, slope = 1.0f / v->p.comp_ratio - 1.0f;
		float g;
		if (over <= -knee * 0.5f)
			g = 0.0f;
		else if (over < knee * 0.5f)
			g = slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
		else
			g = slope * over;
		const float a = g < v->comp_gain_db ? v->comp_att : v->comp_rel;
		v->comp_gain_db = a * v->comp_gain_db + (1.0f - a) * g;
		ramp_to(&v->r_comp, db2lin(v->comp_gain_db));
	}
	v->r_comp.g += v->r_comp.step;
	return x * v->r_comp.g;
}

static inline float crush(struct voice *v, float x)
{
	if (v->p.crush_hz > 0.0f) {
		v->crush_phase += v->p.crush_hz / v->fs;
		if (v->crush_phase >= 1.0f) {
			v->crush_phase -= 1.0f;
			v->crush_held = x;
		}
		x = v->crush_held;
	}
	if (v->p.crush_bits > 0.0f) {
		const float q = v->crush_q;
		/* a little dither keeps the low bits from buzzing */
		x = floorf(x * q + 0.5f + 0.5f * rnd(&v->rng) * 0.5f) / q;
	}
	return x;
}

/* talk detection: drives the extras so they only play while you talk */
static inline void talk_track(struct voice *v, float x)
{
	const float fs = v->fs;
	const float a = fabsf(x);
	const float att = 0.995f, rel = v->k_talk_rel;
	v->talk_env = a > v->talk_env ? att * v->talk_env + (1 - att) * a : rel * v->talk_env + (1 - rel) * a;
	const int was = v->talking;
	if (v->talk_env > 0.008f) { /* about -42 dBFS */
		v->talking = 1;
		v->talk_hold = 0.16f * fs;
	} else if (v->talk_hold > 0.0f) {
		v->talk_hold -= 1.0f;
	} else {
		v->talking = 0;
	}
	const float s = v->talking ? v->k_talk_on : v->k_talk_off;
	v->talk_smooth = s * v->talk_smooth + (1 - s) * (v->talking ? 1.0f : 0.0f);

	(void)was;
	/* a transmission: from the first word until about 0.7 s of quiet,
	 * like letting go of the talk button */
	const int was_tx = v->tx;
	if (v->talking) {
		v->tx = 1;
		v->tx_hold = 0.7f * fs;
	} else if (v->tx_hold > 0.0f) {
		v->tx_hold -= 1.0f;
	} else {
		v->tx = 0;
	}
	if (!was_tx && v->tx) {
		if (v->p.quindar > 0.0f) {
			v->quindar_t = 0.25f * fs;
			v->quindar_hz = 2525.0f;
		}
	} else if (was_tx && !v->tx) {
		if (v->p.squelch > 0.0f)
			v->squelch_t = 0.20f * fs;
		if (v->p.quindar > 0.0f) {
			v->quindar_t = 0.25f * fs;
			v->quindar_hz = 2475.0f;
		}
	}
}

/* crackle, hiss, hum and squelch: go through the broadcast band */
static inline float extras_inband(struct voice *v)
{
	const float e = v->k.extras;
	if (e <= 0.0f)
		return 0.0f;
	const struct voice_style *p = &v->p;
	const float fs = v->fs;
	const float on = v->talk_smooth;
	float y = 0.0f;

	if (p->crackle > 0.0f) {
		/* sparse dust clicks plus the odd bigger pop */
		float c = 0.0f;
		const float r = rnd01(&v->rng);
		if (r < 18.0f / fs) {
			const float amp = rnd01(&v->rng);
			c = (rnd(&v->rng) < 0 ? -1.0f : 1.0f) * amp * amp * 0.5f;
		} else if (r > 1.0f - 1.2f / fs) {
			c = (rnd(&v->rng) < 0 ? -1.0f : 1.0f) * 0.8f;
		}
		/* clicks are bright: take the low end out */
		v->crackle_z = 0.75f * v->crackle_z + 0.25f * c;
		y += (c - v->crackle_z) * p->crackle * 0.35f * (0.35f + 0.65f * on);
	}
	if (p->hiss > 0.0f) {
		const float n = rnd(&v->rng);
		v->hiss_z = 0.6f * v->hiss_z + 0.4f * n;
		y += v->hiss_z * p->hiss * 0.012f * (0.15f + 0.85f * on);
	}
	if (p->hum > 0.0f) {
		v->hum_phase += (p->hum_hz > 0 ? p->hum_hz : 60.0f) / fs;
		v->hum_phase -= floorf(v->hum_phase);
		const float at = v->hum_phase * 512.0f;
		const int hi = (int)at & 511;
		const float h = v->hum_wave[hi] + (v->hum_wave[hi + 1] - v->hum_wave[hi]) * (at - floorf(at));
		y += h * p->hum * 0.004f * (0.3f + 0.7f * on);
	}
	if (v->squelch_t > 0.0f) {
		const float t = 1.0f - v->squelch_t / (0.20f * fs);
		const float env = (t < 0.04f ? t / 0.04f : 1.0f) * (1.0f - t) * (1.0f - t);
		y += rnd(&v->rng) * env * p->squelch * 0.07f;
		v->squelch_t -= 1.0f;
	}
	return y * e;
}

/* the Apollo beep: a clean tone, after the broadcast band */
static inline float quindar(struct voice *v)
{
	if (v->quindar_t <= 0.0f || v->k.extras <= 0.0f)
		return 0.0f;
	const float fs = v->fs, total = 0.25f * fs;
	const float n = total - v->quindar_t;
	const float fade = 0.006f * fs;
	float env = 1.0f;
	if (n < fade)
		env = n / fade;
	else if (v->quindar_t < fade)
		env = v->quindar_t / fade;
	v->quindar_t -= 1.0f;
	return sinf(TWO_PI * v->quindar_hz * n / fs) * env * 0.075f * v->p.quindar * v->k.extras;
}

static inline void reverb_run(struct reverb *r, float in, float *outL, float *outR)
{
	/* low cut on the way in keeps the tail from getting muddy */
	r->lowcut_z = r->lowcut_a * r->lowcut_z + (1.0f - r->lowcut_a) * in;
	dl_push(&r->pre, in - r->lowcut_z + DENORM);

	float x = dl_lin(&r->pre, r->pre_len);

	/* early reflections, alternating sides */
	float erL = 0.0f, erR = 0.0f;
	for (int i = 0; i < 6; i++) {
		const float s = dl_lin(&r->pre, r->er_len[i]) * er_gain[i];
		if (i & 1)
			erR += s;
		else
			erL += s;
	}

	/* diffusion */
	for (int i = 0; i < 4; i++) {
		const float d = dl_lin(&r->ap[i], r->ap_len[i]);
		const float u = x + 0.62f * d;
		dl_push(&r->ap[i], u);
		x = d - 0.62f * u;
	}

	/* the network */
	float o[FDN], sum = 0.0f;
	if (r->mod_n-- <= 0) {
		r->mod_n = 31;
		for (int i = 0; i < FDN; i++) {
			r->lfo[i] += r->lfo_rate[i] * 32.0f;
			if (r->lfo[i] > TWO_PI)
				r->lfo[i] -= TWO_PI;
			r->mod_step[i] = (6.0f * sinf(r->lfo[i]) - r->mod[i]) / 32.0f;
		}
	}
	for (int i = 0; i < FDN; i++) {
		r->mod[i] += r->mod_step[i];
		const float d = r->len[i] + r->mod[i] + 8.0f;
		float s = dl_lin(&r->line[i], d);
		r->damp_z[i] = r->damp_a * r->damp_z[i] + (1.0f - r->damp_a) * s;
		o[i] = r->damp_z[i] * r->g[i];
		sum += o[i];
	}
	const float hh = sum * (2.0f / FDN);
	for (int i = 0; i < FDN; i++)
		dl_push(&r->line[i], o[i] - hh + x * 0.5f);

	const float L = o[0] - o[2] + o[4] - o[6] + 0.5f * (o[1] - o[5]);
	const float R = o[1] - o[3] + o[5] - o[7] + 0.5f * (o[2] - o[6]);
	*outL = L * r->out_gain + erL * r->er_level * 0.3f;
	*outR = R * r->out_gain + erR * r->er_level * 0.3f;
}

static inline float soft_limit(float x)
{
	const float a = fabsf(x);
	if (a <= 0.9f)
		return x;
	const float y = 0.9f + 0.1f * tanhf((a - 0.9f) * 10.0f);
	return x < 0 ? -y : y;
}

void voice_process(struct voice *v, float **planes, size_t channels, size_t frames)
{
	if (!v || !channels || !planes[0])
		return;
	const struct voice_style *p = &v->p;
	const float fs = v->fs;
	const float space = v->k.space;
	const float echo_mix = p->echo_mix * space, rev_mix = p->rev_mix * space;
	const float trim = db2lin(p->trim_db + v->k.out_db);
	const float am_a = v->k_amount;
	const float echo_len = p->echo_ms * 0.001f * fs;
	const float echo_a = op_coef(p->echo_lpf_hz > 0 ? p->echo_lpf_hz : 3000.0f, fs);

	for (size_t n = 0; n < frames; n++) {
		/* mono in */
		float in = 0.0f;
		for (size_t c = 0; c < channels; c++)
			in += planes[c] ? planes[c][n] : 0.0f;
		in /= (float)channels;

		float x = bq_run(&v->dc, in);
		talk_track(v, x);

		/* level the mic to about -20 dBFS while talking */
		const float adapt = v->warm < 1.5f ? v->k_fast : v->k_slow;
		v->raw_ms = v->ms_a * v->raw_ms + (1 - v->ms_a) * x * x;
		if (v->talking)
			v->warm += 1.0f / fs;
		if (v->ctl == 0) {
			if (v->talking && v->raw_ms > 1e-9f) {
				const float want = clampf(-20.0f - 10.0f * log10f(v->raw_ms), -12.0f, 30.0f);
				v->pre_db = adapt * v->pre_db + (1 - adapt) * want;
			}
			ramp_to(&v->r_pre, db2lin(v->pre_db));
		}
		v->r_pre.g += v->r_pre.step;
		x *= v->r_pre.g;

		/* the voice */
		x = pitch_shift(v, x);
		x = bw4_run(&v->hpf, x);
		x = bw4_run(&v->lpf, x);
		x = bq_run(&v->low, x);
		x = bq_run(&v->high, x);
		for (int i = 0; i < 4; i++)
			x = bq_run(&v->pk[i], x);
		x = compress(v, x);
		x = grit(v, x);
		x = crush(v, x);
		x += extras_inband(v);
		x = bw4_run(&v->post_hpf, x);
		x = bw4_run(&v->post_lpf, x);
		x = bq_run(&v->post_pk, x);

		/* auto level: match your normal loudness while you talk */
		v->in_ms = v->ms_a * v->in_ms + (1 - v->ms_a) * in * in;
		v->out_ms = v->ms_a * v->out_ms + (1 - v->ms_a) * x * x;
		if (v->ctl == 0) {
			if (v->talking && v->in_ms > 1e-7f && v->out_ms > 1e-9f) {
				const float want = clampf(10.0f * log10f(v->in_ms / v->out_ms), -36.0f, 18.0f);
				v->level_db = adapt * v->level_db + (1 - adapt) * want;
			}
			ramp_to(&v->r_level, db2lin(v->level_db));
		}
		v->r_level.g += v->r_level.step;
		/* the Apollo beeps sit at the normalized level too */
		x += quindar(v);
		x *= v->r_level.g;
		v->ctl = v->ctl + 1 == CTL ? 0 : v->ctl + 1;

		/* space */
		float L = x, R = x;
		if (p->dbl > 0.0f) {
			dl_push(&v->dbl, x);
			v->dbl_phase += TWO_PI * 0.27f / fs;
			if (v->dbl_phase > TWO_PI)
				v->dbl_phase -= TWO_PI;
			const float d1 = (0.013f + 0.0015f * sinf(v->dbl_phase)) * fs;
			const float d2 = (0.021f + 0.0020f * sinf(v->dbl_phase * 0.83f + 1.7f)) * fs;
			L += dl_lin(&v->dbl, d1) * p->dbl;
			R += dl_lin(&v->dbl, d2) * p->dbl;
		}
		float eL = 0.0f, eR = 0.0f;
		if (echo_mix > 0.0f && echo_len > 1.0f) {
			eL = dl_lin(&v->echo[0], echo_len);
			eR = dl_lin(&v->echo[1], echo_len * (p->echo_pingpong ? 1.0f : 1.07f));
			const float fL = op_lp(&v->echo_z[0], echo_a, eL);
			const float fR = op_lp(&v->echo_z[1], echo_a, eR);
			if (p->echo_pingpong) {
				dl_push(&v->echo[0], x + fR * p->echo_fb + DENORM);
				dl_push(&v->echo[1], fL * p->echo_fb + DENORM);
			} else {
				dl_push(&v->echo[0], x + fL * p->echo_fb + DENORM);
				dl_push(&v->echo[1], x + fR * p->echo_fb + DENORM);
			}
			L += eL * echo_mix;
			R += eR * echo_mix;
		}
		if (rev_mix > 0.0f) {
			float rL, rR;
			reverb_run(&v->rv, x + 0.3f * (eL + eR) * echo_mix, &rL, &rR);
			L += rL * rev_mix;
			R += rR * rev_mix;
		}

		/* original -> styled */
		v->amount_s = am_a * v->amount_s + (1 - am_a) * v->k.amount;
		const float a = v->amount_s;
		for (size_t c = 0; c < channels; c++) {
			if (!planes[c])
				continue;
			const float dry = planes[c][n];
			const float wet = (c & 1) ? R : L;
			planes[c][n] = soft_limit((dry + (wet - dry) * a) * trim);
		}
	}
}
