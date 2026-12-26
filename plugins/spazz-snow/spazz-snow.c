/******************************************************************************
    SPAZZbs - SPAZZ Snow: a snowfall overlay that piles up along the bottom
    Copyright (C) 2026 SPAZZbs contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

/* Snow also piles up on the things in the scene below this source. Each
 * frame they're drawn small into one map of the screen (LCOLS x LROWS);
 * the Surface pass finds, per column, the first solid surface from the top
 * (a PNGtuber's head, a window's top edge), and the State pass moves each
 * column's snow: it rests and builds up on that surface, gets nudged up
 * when the surface rises a little (a bounce), and falls, breaking into
 * clumps, when what held it moves away, changes or disappears. The state
 * lives on the GPU in two 1-pixel-tall float textures that take turns.
 *
 * The flakes are drawn entirely in the shader. The pile is a row of
 * PILE_N column heights that grows a little every frame: each column
 * fills at its own rate (from a smooth random "drift shape", tilted by the
 * wind) up to its own cap, and neighbouring columns settle into each other
 * so the surface stays soft. The heights go to the shader as a 1-pixel-tall
 * texture. */

#include <obs-module.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/dstr.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <util/threading.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("spazz-snow", "en-US")

#define T_(s) obs_module_text(s)

#define PILE_N 512
#define SHAPE_WAVES 5
#define LEDGE_MAX 16
#define LEDGE_RES 256
#define LCOLS 480
#define LROWS 270
#define ITEMS_MAX 64
#define TRIG_MAX 4

/* what a chat phrase does */
enum chat_effect {
	FX_NONE,
	FX_BLIZZARD,
	FX_FLUFFY,
	FX_GUST,
	FX_SPARKLE,
	FX_MELT,
	FX_STOP,
	FX_COUNT,
};

struct chat_trigger {
	char phrase[96]; /* already simplified (lower case, letters and digits) */
	int effect;
	uint64_t last_ns;
};

/* snow on one thing in the scene */
struct ledge {
	int64_t id;
	bool active;
	obs_source_t *src;
	struct matrix4 uv2px, px2uv;
	struct obs_sceneitem_crop crop;
	uint32_t cx, cy;
	float x0, y0, x1, y1; /* its box in output pixels */
	gs_texrender_t *tr;
};

struct spazz_snow {
	obs_source_t *source;

	gs_effect_t *effect;
	gs_eparam_t *p_pile, *p_size, *p_t, *p_amount, *p_flake, *p_fall, *p_wind, *p_sway, *p_soft, *p_sparkle,
		*p_opacity, *p_pile_max, *p_pile_on, *p_snow_col, *p_shade_col;
	gs_eparam_t *p_cmap, *p_surf, *p_state, *p_ledges_on, *p_ledge_px, *p_stick, *p_dt, *p_gravity, *p_fill,
		*p_reset, *p_lseed, *p_fallpos, *p_windpos, *p_melt;
	gs_texture_t *pile_tex;

	/* settings */
	float amount, flake_size, fall, wind, sway, softness, sparkle, opacity;
	float pile_height, pile_speed, pile_bumpy;
	bool pile_on, keep_pile;
	struct vec3 snow_col, shade_col;
	bool ledges_on;
	float ledge_height, ledge_speed, ledge_stick;

	/* state */
	double t;
	uint32_t width, height;
	float h[PILE_N];     /* 0..1 of the pile's max height */
	float shape[PILE_N]; /* the drift shape, 0..1 */
	uint16_t up[PILE_N];
	bool dirty;
	volatile long clear_req;
	uint32_t seed;

	/* the scene this snow is in (found every half second) */
	pthread_mutex_t scene_mutex;
	obs_weak_source_t *scene_weak;
	float scan_timer;
	struct ledge ledges[LEDGE_MAX];
	gs_texrender_t *cmap, *surf, *state[2];
	int cur;
	bool state_reset;
	float frame_dt;
	bool step_due, step_ok; /* the snow moves once per frame, however often it's drawn */
	float lseed;

	/* chat: phrases and what they set off */
	pthread_mutex_t chat_mutex;
	bool chat_on;
	struct chat_trigger trig[TRIG_MAX];
	float chat_secs, chat_cooldown;
	uint64_t fx_until[FX_COUNT]; /* when each effect wears off (ns) */
	float fx[FX_COUNT];          /* how strong each is right now, 0..1 */
	float gust_dir;
	/* what's actually drawn, with chat effects mixed in */
	float e_amount, e_fall, e_wind, e_flake, e_sparkle;
	double fallpos, windpos;
};

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t next_rand(uint32_t *s)
{
	/* xorshift32 */
	uint32_t x = *s ? *s : 0x9e3779b9u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static float rand01(uint32_t *s)
{
	return (float)(next_rand(s) & 0xffffff) / (float)0x1000000;
}

/* a new smooth, random drift shape, and an empty pile */
static void new_pile(struct spazz_snow *s)
{
	float freq[SHAPE_WAVES], phase[SHAPE_WAVES], amp[SHAPE_WAVES];
	s->seed = next_rand(&s->seed) ^ (uint32_t)os_gettime_ns();
	for (int k = 0; k < SHAPE_WAVES; k++) {
		freq[k] = 1.2f + 2.2f * (float)k + 1.5f * rand01(&s->seed);
		phase[k] = 6.2831853f * rand01(&s->seed);
		amp[k] = 1.0f / (1.0f + 0.7f * (float)k);
	}
	float lo = 1e9f, hi = -1e9f;
	for (int i = 0; i < PILE_N; i++) {
		const float x = (float)i / (float)(PILE_N - 1);
		float v = 0.0f;
		for (int k = 0; k < SHAPE_WAVES; k++) {
			v += amp[k] * sinf(6.2831853f * freq[k] * x + phase[k]);
		}
		/* a little lumpiness */
		v += 0.25f * (rand01(&s->seed) - 0.5f);
		s->shape[i] = v;
		lo = fminf(lo, v);
		hi = fmaxf(hi, v);
	}
	const float span = fmaxf(hi - lo, 0.0001f);
	for (int i = 0; i < PILE_N; i++) {
		s->shape[i] = (s->shape[i] - lo) / span;
		s->h[i] = 0.0f;
	}
	s->dirty = true;
}

static void grow_pile(struct spazz_snow *s, float dt)
{
	if (!s->pile_on) {
		return;
	}
	/* chat's "melt": the pile shrinks away */
	const float melt = s->fx[FX_MELT];
	if (melt > 0.0f) {
		for (int i = 0; i < PILE_N; i++) {
			s->h[i] = fmaxf(0.0f, s->h[i] - dt * 0.25f * melt);
		}
		s->dirty = true;
		return;
	}
	if (s->e_amount <= 0.0f) {
		return;
	}
	/* at speed 1 and amount 1 it takes about two and a half minutes to
	 * build up fully */
	const float fill = dt * s->e_amount * s->pile_speed / 150.0f;
	const float bumpy = s->pile_bumpy;
	const float wind = clampf(s->wind, -2.0f, 2.0f);

	for (int i = 0; i < PILE_N; i++) {
		const float x = (float)i / (float)(PILE_N - 1) * 2.0f - 1.0f;
		const float sh = s->shape[i];
		/* the wind heaps it up on the downwind side */
		const float tilt = 1.0f + 0.12f * wind * x;
		const float cap = clampf((1.0f - bumpy * 0.8f * (1.0f - sh)) * tilt, 0.05f, 1.0f);
		const float rate = (1.0f + bumpy * 1.2f * (sh - 0.5f)) * (1.0f + 0.25f * wind * x);
		float v = s->h[i];
		if (v < cap) {
			/* slows down as it gets close to full */
			const float room = 1.0f - powf(v / cap, 3.0f);
			v = fminf(cap, v + fill * fmaxf(rate, 0.1f) * fmaxf(room, 0.05f));
		}
		s->h[i] = v;
	}

	/* settle: neighbours even out a little so it stays soft */
	const float k = clampf(0.1f * dt * 60.0f, 0.0f, 0.4f);
	float prev = s->h[0];
	for (int i = 0; i < PILE_N; i++) {
		const float left = prev;
		const float right = s->h[i < PILE_N - 1 ? i + 1 : i];
		prev = s->h[i];
		s->h[i] += k * 0.5f * (left + right - 2.0f * s->h[i]);
	}
	s->dirty = true;
}

/* ---- the scene this snow is in ---- */

struct find_scene_ctx {
	obs_source_t *me;
	obs_source_t *best;
	int rank;
};

static bool has_me_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct find_scene_ctx *ctx = param;
	if (obs_sceneitem_get_source(item) == ctx->me) {
		ctx->rank = 1;
		return false;
	}
	return true;
}

static bool find_scene_cb(void *param, obs_source_t *scene_src)
{
	struct find_scene_ctx *ctx = param;
	obs_scene_t *scene = obs_scene_from_source(scene_src);
	if (!scene) {
		return true;
	}
	struct find_scene_ctx probe = {ctx->me, NULL, 0};
	obs_scene_enum_items(scene, has_me_cb, &probe);
	if (!probe.rank) {
		return true;
	}
	/* prefer the scene that's live, then one that's showing */
	const int rank = obs_source_active(scene_src) ? 3 : (obs_source_showing(scene_src) ? 2 : 1);
	if (rank > ctx->rank) {
		ctx->rank = rank;
		ctx->best = scene_src;
	}
	return true;
}

static void find_scene(struct spazz_snow *s)
{
	struct find_scene_ctx ctx = {s->source, NULL, 0};
	obs_enum_scenes(find_scene_cb, &ctx);
	obs_weak_source_t *w = ctx.best ? obs_source_get_weak_source(ctx.best) : NULL;
	pthread_mutex_lock(&s->scene_mutex);
	obs_weak_source_release(s->scene_weak);
	s->scene_weak = w;
	pthread_mutex_unlock(&s->scene_mutex);
}

static obs_source_t *get_scene(struct spazz_snow *s)
{
	pthread_mutex_lock(&s->scene_mutex);
	obs_source_t *src = s->scene_weak ? obs_weak_source_get_source(s->scene_weak) : NULL;
	pthread_mutex_unlock(&s->scene_mutex);
	return src;
}

struct items_ctx {
	obs_sceneitem_t *items[ITEMS_MAX];
	size_t count;
};

static bool collect_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct items_ctx *ctx = param;
	if (ctx->count < ITEMS_MAX) {
		obs_sceneitem_addref(item);
		ctx->items[ctx->count++] = item;
	}
	return true;
}

/* the items under this snow, bottom first; returns this snow's own item
 * (or NULL). Release with release_items. */
static obs_sceneitem_t *items_below(struct spazz_snow *s, obs_scene_t *scene, struct items_ctx *ctx)
{
	ctx->count = 0;
	obs_scene_enum_items(scene, collect_cb, ctx);
	for (size_t i = 0; i < ctx->count; i++) {
		if (obs_sceneitem_get_source(ctx->items[i]) == s->source) {
			/* drop this item and everything above it */
			obs_sceneitem_t *me = ctx->items[i];
			for (size_t j = i + 1; j < ctx->count; j++) {
				obs_sceneitem_release(ctx->items[j]);
			}
			ctx->count = i;
			return me;
		}
	}
	for (size_t j = 0; j < ctx->count; j++) {
		obs_sceneitem_release(ctx->items[j]);
	}
	ctx->count = 0;
	return NULL;
}

static void release_items(struct items_ctx *ctx, obs_sceneitem_t *me)
{
	for (size_t j = 0; j < ctx->count; j++) {
		obs_sceneitem_release(ctx->items[j]);
	}
	ctx->count = 0;
	obs_sceneitem_release(me);
}

static bool item_can_hold_snow(struct spazz_snow *s, obs_sceneitem_t *item)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!src || src == s->source) {
		return false;
	}
	if (!(obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO)) {
		return false;
	}
	if (strcmp(obs_source_get_unversioned_id(src), "spazz_snow") == 0) {
		return false;
	}
	/* a nested scene or group that holds this snow would draw itself */
	obs_scene_t *sub = obs_group_or_scene_from_source(src);
	if (sub && obs_scene_find_source_recursive(sub, obs_source_get_name(s->source))) {
		return false;
	}
	return obs_source_get_width(src) > 0 && obs_source_get_height(src) > 0;
}

/* on unless it covers most of the canvas (a background would otherwise
 * collect snow along the top of the screen) */
static bool item_default_on(obs_sceneitem_t *item)
{
	struct obs_video_info ovi;
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height) {
		return true;
	}
	struct matrix4 box;
	obs_sceneitem_get_box_transform(item, &box);
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	for (int c = 0; c < 4; c++) {
		struct vec3 p, o;
		vec3_set(&p, (float)(c & 1), (float)(c >> 1), 0.0f);
		vec3_transform(&o, &p, &box);
		x0 = fminf(x0, o.x);
		y0 = fminf(y0, o.y);
		x1 = fmaxf(x1, o.x);
		y1 = fmaxf(y1, o.y);
	}
	const float cw = (float)ovi.base_width, ch = (float)ovi.base_height;
	const float w = fmaxf(0.0f, fminf(x1, cw) - fmaxf(x0, 0.0f));
	const float h = fmaxf(0.0f, fminf(y1, ch) - fmaxf(y0, 0.0f));
	return w * h < 0.8f * cw * ch;
}

static void ledge_key(struct dstr *key, obs_source_t *src)
{
	dstr_printf(key, "ledge.%s", obs_source_get_name(src));
}

static bool item_wanted(obs_data_t *settings, obs_sceneitem_t *item)
{
	struct dstr key = {0};
	ledge_key(&key, obs_sceneitem_get_source(item));
	const bool on = obs_data_has_user_value(settings, key.array) ? obs_data_get_bool(settings, key.array)
								      : item_default_on(item);
	dstr_free(&key);
	return on;
}

static struct ledge *ledge_for(struct spazz_snow *s, int64_t id)
{
	for (int n = 0; n < LEDGE_MAX; n++) {
		if (s->ledges[n].active && s->ledges[n].id == id) {
			return &s->ledges[n];
		}
	}
	for (int n = 0; n < LEDGE_MAX; n++) {
		struct ledge *l = &s->ledges[n];
		if (!l->active && !l->src) {
			l->id = id;
			l->active = true;
			return l;
		}
	}
	return NULL;
}

/* match the ledges to the items under this snow, and where they are */
static void scan_items(struct spazz_snow *s)
{
	bool seen[LEDGE_MAX] = {0};
	obs_source_t *scene_src = s->ledges_on ? get_scene(s) : NULL;
	obs_scene_t *scene = scene_src ? obs_scene_from_source(scene_src) : NULL;
	struct items_ctx ctx;
	obs_sceneitem_t *me = scene ? items_below(s, scene, &ctx) : NULL;

	if (me && ctx.count) {
		struct matrix4 mine, mine_inv;
		obs_sceneitem_get_draw_transform(me, &mine);
		if (matrix4_inv(&mine_inv, &mine)) {
			obs_data_t *settings = obs_source_get_settings(s->source);
			for (size_t i = 0; i < ctx.count; i++) {
				obs_sceneitem_t *item = ctx.items[i];
				if (!obs_sceneitem_visible(item) || !item_can_hold_snow(s, item) ||
				    !item_wanted(settings, item)) {
					continue;
				}
				obs_source_t *src = obs_sceneitem_get_source(item);
				struct obs_sceneitem_crop crop;
				obs_sceneitem_get_crop(item, &crop);
				const uint32_t cx = obs_source_get_width(src), cy = obs_source_get_height(src);
				const int cw = (int)cx - crop.left - crop.right, ch = (int)cy - crop.top - crop.bottom;
				if (cw <= 0 || ch <= 0) {
					continue;
				}
				struct ledge *l = ledge_for(s, obs_sceneitem_get_id(item));
				if (!l) {
					continue;
				}
				seen[l - s->ledges] = true;
				if (l->src != src) {
					obs_source_release(l->src);
					l->src = obs_source_get_ref(src);
				}
				l->crop = crop;
				l->cx = cx;
				l->cy = cy;

				/* item uv -> its pixels -> the scene -> this snow's pixels */
				struct matrix4 scale, draw, uv2scene;
				matrix4_identity(&scale);
				scale.x.x = (float)cw;
				scale.y.y = (float)ch;
				obs_sceneitem_get_draw_transform(item, &draw);
				matrix4_mul(&uv2scene, &scale, &draw);
				matrix4_mul(&l->uv2px, &uv2scene, &mine_inv);
				if (!matrix4_inv(&l->px2uv, &l->uv2px)) {
					seen[l - s->ledges] = false;
					continue;
				}
				l->x0 = l->y0 = 1e9f;
				l->x1 = l->y1 = -1e9f;
				for (int c = 0; c < 4; c++) {
					struct vec3 p, o;
					vec3_set(&p, (float)(c & 1), (float)(c >> 1), 0.0f);
					vec3_transform(&o, &p, &l->uv2px);
					l->x0 = fminf(l->x0, o.x);
					l->y0 = fminf(l->y0, o.y);
					l->x1 = fmaxf(l->x1, o.x);
					l->y1 = fmaxf(l->y1, o.y);
				}
			}
			obs_data_release(settings);
		}
	}
	if (me) {
		release_items(&ctx, me);
	}
	obs_source_release(scene_src);

	/* things that are gone, hidden or switched off lose their snow */
	for (int n = 0; n < LEDGE_MAX; n++) {
		struct ledge *l = &s->ledges[n];
		if (!seen[n]) {
			l->active = false;
			obs_source_release(l->src);
			l->src = NULL;
		}
	}
}

/* lower case, letters and digits only, single spaces: "Let it SNOW!!" and
 * "let it snow" match */
static void simplify(const char *in, char *out, size_t size)
{
	size_t n = 0;
	bool space = true;
	for (const unsigned char *c = (const unsigned char *)in; c && *c && n + 1 < size; c++) {
		unsigned char ch = *c;
		if (ch >= 'A' && ch <= 'Z') {
			ch = (unsigned char)(ch - 'A' + 'a');
		}
		const bool word = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch >= 0x80;
		if (word) {
			out[n++] = (char)ch;
			space = false;
		} else if (!space) {
			out[n++] = ' ';
			space = true;
		}
	}
	while (n && out[n - 1] == ' ') {
		n--;
	}
	out[n] = 0;
}

/* a chat message: if it has one of the phrases, set off that effect */
static void chat_message(void *data, calldata_t *cd)
{
	struct spazz_snow *s = data;
	const char *text = calldata_string(cd, "text");
	if (!text || !*text) {
		return;
	}
	char msg[1024];
	/* pad with spaces so phrases match whole words at the ends too */
	msg[0] = ' ';
	simplify(text, msg + 1, sizeof(msg) - 2);
	strcat(msg, " ");

	const uint64_t now = os_gettime_ns();
	pthread_mutex_lock(&s->chat_mutex);
	if (s->chat_on) {
		for (int i = 0; i < TRIG_MAX; i++) {
			struct chat_trigger *tr = &s->trig[i];
			if (!tr->phrase[0] || tr->effect <= FX_NONE || tr->effect >= FX_COUNT) {
				continue;
			}
			char want[100];
			snprintf(want, sizeof(want), " %s ", tr->phrase);
			if (!strstr(msg, want)) {
				continue;
			}
			const uint64_t cool = (uint64_t)(s->chat_cooldown * 1e9);
			if (tr->last_ns && now - tr->last_ns < cool) {
				continue;
			}
			tr->last_ns = now;
			s->fx_until[tr->effect] = now + (uint64_t)(s->chat_secs * 1e9);
			if (tr->effect == FX_GUST || tr->effect == FX_BLIZZARD) {
				s->gust_dir = (next_rand(&s->seed) & 1) ? 1.0f : -1.0f;
			}
			blog(LOG_INFO, "[spazz-snow] chat set off effect %d (\"%s\")", tr->effect, tr->phrase);
		}
	}
	pthread_mutex_unlock(&s->chat_mutex);
}

/* eases each chat effect in and out, and mixes them into what's drawn */
static void mix_effects(struct spazz_snow *s, float dt)
{
	const uint64_t now = os_gettime_ns();
	pthread_mutex_lock(&s->chat_mutex);
	for (int k = 1; k < FX_COUNT; k++) {
		const float target = (s->fx_until[k] > now) ? 1.0f : 0.0f;
		const float step = dt / 1.5f;
		s->fx[k] = target > s->fx[k] ? fminf(target, s->fx[k] + step) : fmaxf(target, s->fx[k] - step);
	}
	const float gdir = s->gust_dir ? s->gust_dir : 1.0f;
	pthread_mutex_unlock(&s->chat_mutex);

	const float *fx = s->fx;
	const float bliz = fx[FX_BLIZZARD];
	s->e_amount = (s->amount + (fmaxf(s->amount * 4.0f, 1.8f) - s->amount) * bliz) * (1.0f - fx[FX_STOP]);
	s->e_fall = s->fall * (1.0f + 0.8f * bliz) * (1.0f - 0.25f * fx[FX_FLUFFY]);
	s->e_wind = s->wind + gdir * (1.0f * bliz + 2.2f * fx[FX_GUST]);
	s->e_flake = s->flake_size * (1.0f + 1.3f * fx[FX_FLUFFY]);
	s->e_sparkle = fminf(1.0f, s->sparkle + fx[FX_SPARKLE]);
}

static const char *snow_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("SpazzSnow");
}

static struct vec3 color_from(long long c)
{
	struct vec3 v;
	vec3_set(&v, (float)(c & 0xff) / 255.0f, (float)((c >> 8) & 0xff) / 255.0f,
		 (float)((c >> 16) & 0xff) / 255.0f);
	return v;
}

static void snow_update(void *data, obs_data_t *settings)
{
	struct spazz_snow *s = data;
	s->amount = (float)obs_data_get_double(settings, "amount");
	s->flake_size = (float)obs_data_get_double(settings, "flake_size");
	s->fall = (float)obs_data_get_double(settings, "fall_speed");
	s->wind = (float)obs_data_get_double(settings, "wind");
	s->sway = (float)obs_data_get_double(settings, "sway");
	s->softness = (float)obs_data_get_double(settings, "softness");
	s->sparkle = (float)obs_data_get_double(settings, "sparkle");
	s->opacity = (float)obs_data_get_int(settings, "opacity") / 100.0f;
	s->snow_col = color_from(obs_data_get_int(settings, "snow_color"));
	s->shade_col = color_from(obs_data_get_int(settings, "shade_color"));
	s->pile_on = obs_data_get_bool(settings, "pile_on");
	s->pile_height = (float)obs_data_get_double(settings, "pile_height") / 100.0f;
	s->pile_speed = (float)obs_data_get_double(settings, "pile_speed");
	const float bumpy = (float)obs_data_get_double(settings, "pile_bumpy");
	s->keep_pile = obs_data_get_bool(settings, "keep_pile");
	s->pile_bumpy = bumpy;
	s->ledges_on = obs_data_get_bool(settings, "ledges_on");
	s->ledge_height = (float)obs_data_get_double(settings, "ledge_height") / 100.0f;
	s->ledge_speed = (float)obs_data_get_double(settings, "ledge_speed");
	s->ledge_stick = (float)obs_data_get_double(settings, "ledge_stick");

	pthread_mutex_lock(&s->chat_mutex);
	s->chat_on = obs_data_get_bool(settings, "chat_on");
	s->chat_secs = (float)obs_data_get_int(settings, "chat_secs");
	s->chat_cooldown = (float)obs_data_get_int(settings, "chat_cooldown");
	for (int i = 0; i < TRIG_MAX; i++) {
		char key[32];
		snprintf(key, sizeof(key), "trig%d_text", i + 1);
		char phrase[96];
		simplify(obs_data_get_string(settings, key), phrase, sizeof(phrase));
		if (strcmp(phrase, s->trig[i].phrase) != 0) {
			s->trig[i].last_ns = 0;
		}
		snprintf(s->trig[i].phrase, sizeof(s->trig[i].phrase), "%s", phrase);
		snprintf(key, sizeof(key), "trig%d_effect", i + 1);
		s->trig[i].effect = (int)obs_data_get_int(settings, key);
	}
	pthread_mutex_unlock(&s->chat_mutex);
}

static void snow_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "amount", 1.0);
	obs_data_set_default_double(settings, "flake_size", 1.0);
	obs_data_set_default_double(settings, "fall_speed", 1.0);
	obs_data_set_default_double(settings, "wind", 0.3);
	obs_data_set_default_double(settings, "sway", 1.0);
	obs_data_set_default_double(settings, "softness", 0.5);
	obs_data_set_default_double(settings, "sparkle", 0.4);
	obs_data_set_default_int(settings, "opacity", 95);
	/* OBS colours are 0xAABBGGRR */
	obs_data_set_default_int(settings, "snow_color", 0xFFFFF8F2);
	obs_data_set_default_int(settings, "shade_color", 0xFFE6CDB8);
	obs_data_set_default_bool(settings, "pile_on", true);
	obs_data_set_default_double(settings, "pile_height", 12.0);
	obs_data_set_default_double(settings, "pile_speed", 1.0);
	obs_data_set_default_double(settings, "pile_bumpy", 0.5);
	obs_data_set_default_bool(settings, "keep_pile", false);
	obs_data_set_default_bool(settings, "ledges_on", true);
	obs_data_set_default_double(settings, "ledge_height", 2.5);
	obs_data_set_default_double(settings, "ledge_speed", 1.0);
	obs_data_set_default_double(settings, "ledge_stick", 0.5);

	obs_data_set_default_bool(settings, "chat_on", true);
	obs_data_set_default_int(settings, "chat_secs", 20);
	obs_data_set_default_int(settings, "chat_cooldown", 30);
	obs_data_set_default_string(settings, "trig1_text", "let it snow");
	obs_data_set_default_int(settings, "trig1_effect", FX_BLIZZARD);
	obs_data_set_default_string(settings, "trig2_text", "fluffy");
	obs_data_set_default_int(settings, "trig2_effect", FX_FLUFFY);
	obs_data_set_default_string(settings, "trig3_text", "brrr");
	obs_data_set_default_int(settings, "trig3_effect", FX_GUST);
	obs_data_set_default_string(settings, "trig4_text", "melt");
	obs_data_set_default_int(settings, "trig4_effect", FX_MELT);
}

static bool clear_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct spazz_snow *s = data;
	if (s) {
		os_atomic_set_long(&s->clear_req, 1);
	}
	return false;
}

static obs_properties_t *snow_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *fall = obs_properties_create();
	p = obs_properties_add_float_slider(fall, "amount", T_("Amount"), 0.0, 3.0, 0.05);
	obs_property_set_long_description(p, T_("Amount.Tip"));
	obs_properties_add_float_slider(fall, "flake_size", T_("FlakeSize"), 0.3, 3.0, 0.05);
	obs_properties_add_float_slider(fall, "fall_speed", T_("FallSpeed"), 0.1, 3.0, 0.05);
	p = obs_properties_add_float_slider(fall, "wind", T_("Wind"), -2.0, 2.0, 0.05);
	obs_property_set_long_description(p, T_("Wind.Tip"));
	p = obs_properties_add_float_slider(fall, "sway", T_("Sway"), 0.0, 2.0, 0.05);
	obs_property_set_long_description(p, T_("Sway.Tip"));
	p = obs_properties_add_float_slider(fall, "softness", T_("Softness"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, T_("Softness.Tip"));
	p = obs_properties_add_float_slider(fall, "sparkle", T_("Sparkle"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, T_("Sparkle.Tip"));
	obs_properties_add_int_slider(fall, "opacity", T_("Opacity"), 0, 100, 1);
	obs_properties_add_color(fall, "snow_color", T_("SnowColor"));
	obs_properties_add_group(props, "fall_group", T_("FallGroup"), OBS_GROUP_NORMAL, fall);

	obs_properties_t *pile = obs_properties_create();
	p = obs_properties_add_float_slider(pile, "pile_height", T_("PileHeight"), 1.0, 40.0, 0.5);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("PileHeight.Tip"));
	p = obs_properties_add_float_slider(pile, "pile_speed", T_("PileSpeed"), 0.1, 10.0, 0.1);
	obs_property_float_set_suffix(p, "x");
	obs_property_set_long_description(p, T_("PileSpeed.Tip"));
	p = obs_properties_add_float_slider(pile, "pile_bumpy", T_("PileBumpy"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, T_("PileBumpy.Tip"));
	p = obs_properties_add_color(pile, "shade_color", T_("ShadeColor"));
	obs_property_set_long_description(p, T_("ShadeColor.Tip"));
	p = obs_properties_add_bool(pile, "keep_pile", T_("KeepPile"));
	obs_property_set_long_description(p, T_("KeepPile.Tip"));
	obs_properties_add_button2(pile, "clear_pile", T_("ClearPile"), clear_clicked, data);
	obs_properties_add_group(props, "pile_on", T_("PileGroup"), OBS_GROUP_CHECKABLE, pile);

	obs_properties_t *led = obs_properties_create();
	p = obs_properties_add_float_slider(led, "ledge_height", T_("LedgeHeight"), 0.5, 8.0, 0.1);
	obs_property_float_set_suffix(p, "%");
	obs_property_set_long_description(p, T_("LedgeHeight.Tip"));
	p = obs_properties_add_float_slider(led, "ledge_speed", T_("LedgeSpeed"), 0.1, 10.0, 0.1);
	obs_property_float_set_suffix(p, "x");
	p = obs_properties_add_float_slider(led, "ledge_stick", T_("LedgeStick"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, T_("LedgeStick.Tip"));
	obs_properties_add_text(led, "ledge_which", T_("LedgeWhich"), OBS_TEXT_INFO);

	/* a checkbox for each thing under the snow in its scene */
	struct spazz_snow *s = data;
	size_t added = 0;
	obs_source_t *scene_src = s ? get_scene(s) : NULL;
	obs_scene_t *scene = scene_src ? obs_scene_from_source(scene_src) : NULL;
	if (scene) {
		struct items_ctx ctx;
		obs_sceneitem_t *me = items_below(s, scene, &ctx);
		if (me) {
			obs_data_t *settings = obs_source_get_settings(s->source);
			struct dstr key = {0};
			for (size_t i = ctx.count; i-- > 0;) {
				obs_sceneitem_t *item = ctx.items[i];
				if (!item_can_hold_snow(s, item)) {
					continue;
				}
				obs_source_t *src = obs_sceneitem_get_source(item);
				ledge_key(&key, src);
				obs_data_set_default_bool(settings, key.array, item_default_on(item));
				obs_properties_add_bool(led, key.array, obs_source_get_name(src));
				added++;
			}
			dstr_free(&key);
			obs_data_release(settings);
			release_items(&ctx, me);
		}
	}
	obs_source_release(scene_src);
	if (!added) {
		obs_properties_add_text(led, "ledge_none", T_("LedgeNone"), OBS_TEXT_INFO);
	}
	obs_properties_add_group(props, "ledges_on", T_("LedgeGroup"), OBS_GROUP_CHECKABLE, led);

	obs_properties_t *chat = obs_properties_create();
	obs_properties_add_text(chat, "chat_info", T_("ChatInfo"), OBS_TEXT_INFO);
	for (int i = 0; i < TRIG_MAX; i++) {
		char key[32], label[64];
		snprintf(key, sizeof(key), "trig%d_text", i + 1);
		snprintf(label, sizeof(label), T_("ChatPhrase"), i + 1);
		obs_properties_add_text(chat, key, label, OBS_TEXT_DEFAULT);
		snprintf(key, sizeof(key), "trig%d_effect", i + 1);
		obs_property_t *list =
			obs_properties_add_list(chat, key, T_("ChatEffect"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(list, T_("Fx.None"), FX_NONE);
		obs_property_list_add_int(list, T_("Fx.Blizzard"), FX_BLIZZARD);
		obs_property_list_add_int(list, T_("Fx.Fluffy"), FX_FLUFFY);
		obs_property_list_add_int(list, T_("Fx.Gust"), FX_GUST);
		obs_property_list_add_int(list, T_("Fx.Sparkle"), FX_SPARKLE);
		obs_property_list_add_int(list, T_("Fx.Melt"), FX_MELT);
		obs_property_list_add_int(list, T_("Fx.Stop"), FX_STOP);
	}
	p = obs_properties_add_int_slider(chat, "chat_secs", T_("ChatSecs"), 3, 120, 1);
	obs_property_int_set_suffix(p, " s");
	p = obs_properties_add_int_slider(chat, "chat_cooldown", T_("ChatCooldown"), 0, 300, 1);
	obs_property_int_set_suffix(p, " s");
	obs_property_set_long_description(p, T_("ChatCooldown.Tip"));
	obs_properties_add_group(props, "chat_on", T_("ChatGroup"), OBS_GROUP_CHECKABLE, chat);

	return props;
}

static void *snow_create(obs_data_t *settings, obs_source_t *source)
{
	struct spazz_snow *s = bzalloc(sizeof(*s));
	s->source = source;
	s->seed = (uint32_t)(uintptr_t)s ^ (uint32_t)os_gettime_ns();

	char *path = obs_module_file("spazz-snow.effect");
	obs_enter_graphics();
	if (path) {
		char *errors = NULL;
		s->effect = gs_effect_create_from_file(path, &errors);
		if (!s->effect) {
			blog(LOG_WARNING, "[spazz-snow] couldn't load the effect: %s", errors ? errors : "(no details)");
		}
		bfree(errors);
	}
	s->pile_tex = gs_texture_create(PILE_N, 1, GS_R16, 1, NULL, GS_DYNAMIC);
	obs_leave_graphics();
	bfree(path);

	if (s->effect) {
		s->p_pile = gs_effect_get_param_by_name(s->effect, "pile_tex");
		s->p_size = gs_effect_get_param_by_name(s->effect, "size");
		s->p_t = gs_effect_get_param_by_name(s->effect, "t");
		s->p_amount = gs_effect_get_param_by_name(s->effect, "amount");
		s->p_flake = gs_effect_get_param_by_name(s->effect, "flake_size");
		s->p_fall = gs_effect_get_param_by_name(s->effect, "fall");
		s->p_wind = gs_effect_get_param_by_name(s->effect, "wind");
		s->p_sway = gs_effect_get_param_by_name(s->effect, "sway");
		s->p_soft = gs_effect_get_param_by_name(s->effect, "softness");
		s->p_sparkle = gs_effect_get_param_by_name(s->effect, "sparkle");
		s->p_opacity = gs_effect_get_param_by_name(s->effect, "opacity");
		s->p_pile_max = gs_effect_get_param_by_name(s->effect, "pile_max");
		s->p_pile_on = gs_effect_get_param_by_name(s->effect, "pile_on");
		s->p_snow_col = gs_effect_get_param_by_name(s->effect, "snow_col");
		s->p_shade_col = gs_effect_get_param_by_name(s->effect, "shade_col");
		s->p_cmap = gs_effect_get_param_by_name(s->effect, "cmap_tex");
		s->p_surf = gs_effect_get_param_by_name(s->effect, "surf_tex");
		s->p_state = gs_effect_get_param_by_name(s->effect, "state_tex");
		s->p_ledges_on = gs_effect_get_param_by_name(s->effect, "ledges_on");
		s->p_ledge_px = gs_effect_get_param_by_name(s->effect, "ledge_px");
		s->p_stick = gs_effect_get_param_by_name(s->effect, "stick");
		s->p_dt = gs_effect_get_param_by_name(s->effect, "dt");
		s->p_gravity = gs_effect_get_param_by_name(s->effect, "gravity");
		s->p_fill = gs_effect_get_param_by_name(s->effect, "fill");
		s->p_reset = gs_effect_get_param_by_name(s->effect, "reset");
		s->p_lseed = gs_effect_get_param_by_name(s->effect, "lseed");
		s->p_fallpos = gs_effect_get_param_by_name(s->effect, "fallpos");
		s->p_windpos = gs_effect_get_param_by_name(s->effect, "windpos");
		s->p_melt = gs_effect_get_param_by_name(s->effect, "melt");
	}
	pthread_mutex_init(&s->scene_mutex, NULL);
	pthread_mutex_init(&s->chat_mutex, NULL);
	s->state_reset = true;
	s->lseed = (float)(next_rand(&s->seed) % 997);

	snow_update(s, settings);
	mix_effects(s, 0.0f);
	new_pile(s);
	signal_handler_connect(obs_get_signal_handler(), "spazz_chat_message", chat_message, s);
	return s;
}

static void snow_destroy(void *data)
{
	struct spazz_snow *s = data;
	signal_handler_disconnect(obs_get_signal_handler(), "spazz_chat_message", chat_message, s);
	obs_enter_graphics();
	gs_effect_destroy(s->effect);
	gs_texture_destroy(s->pile_tex);
	for (int n = 0; n < LEDGE_MAX; n++) {
		gs_texrender_destroy(s->ledges[n].tr);
	}
	gs_texrender_destroy(s->cmap);
	gs_texrender_destroy(s->surf);
	gs_texrender_destroy(s->state[0]);
	gs_texrender_destroy(s->state[1]);
	obs_leave_graphics();
	for (int n = 0; n < LEDGE_MAX; n++) {
		obs_source_release(s->ledges[n].src);
	}
	obs_weak_source_release(s->scene_weak);
	pthread_mutex_destroy(&s->scene_mutex);
	pthread_mutex_destroy(&s->chat_mutex);
	bfree(s);
}

/* turned on (eye icon, or its scene shown): a fresh, empty pile unless
 * the pile should be kept */
static void snow_show(void *data)
{
	struct spazz_snow *s = data;
	if (!s->keep_pile) {
		os_atomic_set_long(&s->clear_req, 1);
	}
}

static void snow_tick(void *data, float seconds)
{
	struct spazz_snow *s = data;

	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi)) {
		s->width = ovi.base_width;
		s->height = ovi.base_height;
	}

	if (os_atomic_set_long(&s->clear_req, 0)) {
		new_pile(s);
		s->state_reset = true;
	}

	/* nothing to do while it isn't being shown anywhere */
	if (!obs_source_showing(s->source)) {
		return;
	}
	const float dt = clampf(seconds, 0.0f, 0.1f);
	s->t += dt;
	mix_effects(s, dt);
	s->fallpos += dt * s->e_fall;
	s->windpos += dt * s->e_fall * s->e_wind;
	/* keep the float precision healthy on very long streams */
	if (s->t > 3600.0 * 6.0) {
		s->t -= 3600.0 * 6.0;
		s->fallpos = fmod(s->fallpos, 1000.0);
		s->windpos = fmod(s->windpos, 1000.0);
	}
	grow_pile(s, dt);

	s->scan_timer -= dt;
	if (s->scan_timer <= 0.0f) {
		s->scan_timer = 0.5f;
		find_scene(s);
	}
	scan_items(s);
	s->frame_dt += dt;
	s->step_due = true;
}

/* draws an item into its 256x256 texture (crop applied) */
static void ledge_capture(struct ledge *l)
{
	if (!l->tr) {
		l->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (!l->tr) {
			return;
		}
	}
	struct vec4 clear;
	vec4_zero(&clear);
	gs_texrender_reset(l->tr);
	if (gs_texrender_begin(l->tr, LEDGE_RES, LEDGE_RES)) {
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho((float)l->crop.left, (float)((int)l->cx - l->crop.right), (float)l->crop.top,
			 (float)((int)l->cy - l->crop.bottom), -100.0f, 100.0f);
		gs_blend_state_push();
		gs_reset_blend_state();
		obs_source_video_render(l->src);
		gs_blend_state_pop();
		gs_texrender_end(l->tr);
	}
}

static void set_ledge_params(struct spazz_snow *s, float dt, bool reset)
{
	struct vec2 size;
	vec2_set(&size, (float)s->width, (float)s->height);
	gs_effect_set_vec2(s->p_size, &size);
	gs_effect_set_float(s->p_ledge_px, s->ledge_height * (float)s->height);
	gs_effect_set_float(s->p_stick, s->ledge_stick);
	gs_effect_set_float(s->p_dt, dt);
	/* a little over two screen heights per second squared */
	gs_effect_set_float(s->p_gravity, 2.2f * (float)s->height);
	/* a full cap in about a minute and a half at 1x */
	gs_effect_set_float(s->p_fill, dt * s->e_amount * s->ledge_speed / 90.0f);
	gs_effect_set_float(s->p_melt, s->fx[FX_MELT]);
	gs_effect_set_float(s->p_reset, reset ? 1.0f : 0.0f);
	gs_effect_set_float(s->p_lseed, s->lseed);
}

/* merges everything that collects snow into one small map of the screen,
 * finds the surfaces, and moves the snow on them one step */
static bool ledges_step(struct spazz_snow *s)
{
	if (!s->cmap) {
		s->cmap = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		s->surf = gs_texrender_create(GS_R32F, GS_ZS_NONE);
		s->state[0] = gs_texrender_create(GS_RGBA32F, GS_ZS_NONE);
		s->state[1] = gs_texrender_create(GS_RGBA32F, GS_ZS_NONE);
	}
	if (!s->cmap || !s->surf || !s->state[0] || !s->state[1]) {
		return false;
	}

	for (int n = 0; n < LEDGE_MAX; n++) {
		if (s->ledges[n].active && s->ledges[n].src) {
			ledge_capture(&s->ledges[n]);
		}
	}

	struct vec4 clear;
	vec4_zero(&clear);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(def, "image");
	gs_texrender_reset(s->cmap);
	if (gs_texrender_begin(s->cmap, LCOLS, LROWS)) {
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)s->width, 0.0f, (float)s->height, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_reset_blend_state();
		for (int n = 0; n < LEDGE_MAX; n++) {
			struct ledge *l = &s->ledges[n];
			if (!l->active || !l->src || !l->tr) {
				continue;
			}
			gs_texture_t *tex = gs_texrender_get_texture(l->tr);
			if (!tex) {
				continue;
			}
			gs_matrix_push();
			gs_matrix_mul(&l->uv2px);
			gs_effect_set_texture(image, tex);
			while (gs_effect_loop(def, "Draw")) {
				gs_draw_sprite(tex, 0, 1, 1);
			}
			gs_matrix_pop();
		}
		gs_blend_state_pop();
		gs_texrender_end(s->cmap);
	}

	const float dt = clampf(s->frame_dt, 0.0f, 0.1f);
	s->frame_dt = 0.0f;
	const bool reset = s->state_reset;
	s->state_reset = false;

	gs_blend_state_push();
	gs_enable_blending(false);

	gs_texrender_reset(s->surf);
	if (gs_texrender_begin(s->surf, LCOLS, 1)) {
		gs_ortho(0.0f, (float)LCOLS, 0.0f, 1.0f, -100.0f, 100.0f);
		set_ledge_params(s, dt, reset);
		gs_effect_set_texture(s->p_cmap, gs_texrender_get_texture(s->cmap));
		while (gs_effect_loop(s->effect, "Surface")) {
			gs_draw_sprite(NULL, 0, LCOLS, 1);
		}
		gs_texrender_end(s->surf);
	}

	const int next = s->cur ^ 1;
	gs_texrender_reset(s->state[next]);
	if (gs_texrender_begin(s->state[next], LCOLS, 1)) {
		gs_ortho(0.0f, (float)LCOLS, 0.0f, 1.0f, -100.0f, 100.0f);
		gs_texture_t *prev = gs_texrender_get_texture(s->state[s->cur]);
		set_ledge_params(s, dt, reset || !prev);
		gs_effect_set_texture(s->p_surf, gs_texrender_get_texture(s->surf));
		gs_effect_set_texture(s->p_state, prev);
		while (gs_effect_loop(s->effect, "State")) {
			gs_draw_sprite(NULL, 0, LCOLS, 1);
		}
		gs_texrender_end(s->state[next]);
		s->cur = next;
	}

	gs_blend_state_pop();
	return gs_texrender_get_texture(s->state[s->cur]) != NULL;
}

static void snow_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct spazz_snow *s = data;
	if (!s->effect || !s->pile_tex || !s->width || !s->height) {
		return;
	}

	if (s->dirty) {
		for (int i = 0; i < PILE_N; i++) {
			s->up[i] = (uint16_t)lrintf(clampf(s->h[i], 0.0f, 1.0f) * 65535.0f);
		}
		gs_texture_set_image(s->pile_tex, (const uint8_t *)s->up, PILE_N * sizeof(uint16_t), false);
		s->dirty = false;
	}

	/* snow on things: where it sits and how it moves this frame */
	bool ledges = false;
	if (s->ledges_on) {
		if (s->step_due) {
			s->step_due = false;
			s->step_ok = ledges_step(s);
		}
		/* drawn again this frame (preview, projector, transition):
		 * nothing has moved, so use what's there */
		ledges = s->step_ok && gs_texrender_get_texture(s->state[s->cur]) != NULL;
	}

	struct vec2 size;
	vec2_set(&size, (float)s->width, (float)s->height);

	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	/* normal blending that keeps the scene's own alpha intact */
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	/* every value is set right before the draw: libobs clears them when a
	 * technique ends */
	gs_effect_set_texture(s->p_pile, s->pile_tex);
	gs_effect_set_vec2(s->p_size, &size);
	gs_effect_set_float(s->p_t, (float)s->t);
	gs_effect_set_float(s->p_amount, s->e_amount);
	gs_effect_set_float(s->p_flake, s->e_flake);
	gs_effect_set_float(s->p_fall, s->e_fall);
	gs_effect_set_float(s->p_wind, s->e_wind);
	gs_effect_set_float(s->p_fallpos, (float)s->fallpos);
	gs_effect_set_float(s->p_windpos, (float)s->windpos);
	gs_effect_set_float(s->p_sway, s->sway);
	gs_effect_set_float(s->p_soft, s->softness);
	gs_effect_set_float(s->p_sparkle, s->e_sparkle);
	gs_effect_set_float(s->p_opacity, s->opacity);
	gs_effect_set_float(s->p_pile_max, s->pile_height);
	gs_effect_set_float(s->p_pile_on, s->pile_on ? 1.0f : 0.0f);
	gs_effect_set_vec3(s->p_snow_col, &s->snow_col);
	gs_effect_set_vec3(s->p_shade_col, &s->shade_col);
	gs_effect_set_float(s->p_ledges_on, ledges ? 1.0f : 0.0f);
	gs_effect_set_texture(s->p_state, ledges ? gs_texrender_get_texture(s->state[s->cur]) : NULL);
	set_ledge_params(s, 0.0f, false);

	while (gs_effect_loop(s->effect, "Draw")) {
		gs_draw_sprite(NULL, 0, s->width, s->height);
	}

	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prev_srgb);
}

static uint32_t snow_width(void *data)
{
	struct spazz_snow *s = data;
	return s->width;
}

static uint32_t snow_height(void *data)
{
	struct spazz_snow *s = data;
	return s->height;
}

static struct obs_source_info spazz_snow_info = {
	.id = "spazz_snow",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.get_name = snow_get_name,
	.create = snow_create,
	.destroy = snow_destroy,
	.update = snow_update,
	.get_defaults = snow_defaults,
	.get_properties = snow_properties,
	.show = snow_show,
	.video_tick = snow_tick,
	.video_render = snow_render,
	.get_width = snow_width,
	.get_height = snow_height,
	.icon_type = OBS_ICON_TYPE_CUSTOM,
};

bool obs_module_load(void)
{
	/* the chat dock sends every chat message here */
	signal_handler_add(obs_get_signal_handler(),
			   "void spazz_chat_message(string text, string user, string platform)");
	obs_register_source(&spazz_snow_info);
	return true;
}
