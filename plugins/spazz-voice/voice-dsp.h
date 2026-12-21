/* SPAZZ Voice: broadcaster voice styles. Plain C, no OBS, so it can be
 * tested on its own (see tools/voice-test.c). */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* one style. 0 switches a stage off (filters, ratio 1, etc). */
struct voice_style {
	const char *id;
	const char *name;
	const char *about;

	float pitch_st; /* semitones */

	/* tone, before the squash */
	float hpf_hz, lpf_hz; /* 4th-order Butterworth */
	float low_hz, low_db, high_hz, high_db; /* shelves */
	float pk_hz[4], pk_db[4], pk_q[4]; /* bells */

	/* squash */
	float comp_thr_db, comp_ratio, comp_att_ms, comp_rel_ms;

	/* grit (2x oversampled) */
	float drive_db;
	int sat; /* 0 none, 1 tube, 2 hard, 3 tape */
	float crush_hz, crush_bits;

	/* the "broadcast" after the grit: band limit and a resonance */
	float post_hpf_hz, post_lpf_hz;
	float post_pk_hz, post_pk_db, post_pk_q;

	/* extras, while you talk */
	float crackle, hiss, hum, hum_hz, hum_buzz;
	float squelch; /* walkie burst when you stop */
	float quindar; /* Apollo beeps at the start and end of each line */

	/* space */
	float dbl; /* doubler, also widens */
	float echo_ms, echo_fb, echo_lpf_hz, echo_mix;
	int echo_pingpong;
	float rev_mix, rev_rt60, rev_pre_ms, rev_size, rev_damp_hz, rev_er, rev_lowcut_hz;

	float trim_db;
};

extern const struct voice_style voice_styles[];
extern const int voice_style_count;
int voice_style_find(const char *id);

/* knobs on top of the style */
struct voice_knobs {
	float amount; /* 0..1, the original voice -> the style */
	float space;  /* 0..2, scales echo and reverb */
	float extras; /* 0..2, scales crackle, hiss, hum, squelch, beeps */
	float out_db;
};

struct voice;

struct voice *voice_create(uint32_t sample_rate);
void voice_destroy(struct voice *v);
void voice_set(struct voice *v, int style, const struct voice_knobs *k);
void voice_reset(struct voice *v);

/* in-place, planar float, any channel count (the voice is processed in
 * mono; echo and reverb come out in stereo) */
void voice_process(struct voice *v, float **planes, size_t channels, size_t frames);

#ifdef __cplusplus
}
#endif
