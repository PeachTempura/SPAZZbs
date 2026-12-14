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

/* The flakes are drawn entirely in the shader. The pile is a row of
 * PILE_N column heights that grows a little every frame: each column
 * fills at its own rate (from a smooth random "drift shape", tilted by the
 * wind) up to its own cap, and neighbouring columns settle into each other
 * so the surface stays soft. The heights go to the shader as a 1-pixel-tall
 * texture. */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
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

struct spazz_snow {
	obs_source_t *source;

	gs_effect_t *effect;
	gs_eparam_t *p_pile, *p_size, *p_t, *p_amount, *p_flake, *p_fall, *p_wind, *p_sway, *p_soft, *p_sparkle,
		*p_opacity, *p_pile_max, *p_pile_on, *p_snow_col, *p_shade_col;
	gs_texture_t *pile_tex;

	/* settings */
	float amount, flake_size, fall, wind, sway, softness, sparkle, opacity;
	float pile_height, pile_speed, pile_bumpy;
	bool pile_on, keep_pile;
	struct vec3 snow_col, shade_col;

	/* state */
	double t;
	uint32_t width, height;
	float h[PILE_N];     /* 0..1 of the pile's max height */
	float shape[PILE_N]; /* the drift shape, 0..1 */
	uint16_t up[PILE_N];
	bool dirty;
	volatile long clear_req;
	uint32_t seed;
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
	if (!s->pile_on || s->amount <= 0.0f) {
		return;
	}
	/* at speed 1 and amount 1 it takes about two and a half minutes to
	 * build up fully */
	const float fill = dt * s->amount * s->pile_speed / 150.0f;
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
}

static bool clear_clicked(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct spazz_snow *s = data;
	os_atomic_set_long(&s->clear_req, 1);
	return false;
}

static obs_properties_t *snow_properties(void *data)
{
	UNUSED_PARAMETER(data);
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
	obs_properties_add_button(pile, "clear_pile", T_("ClearPile"), clear_clicked);
	obs_properties_add_group(props, "pile_on", T_("PileGroup"), OBS_GROUP_CHECKABLE, pile);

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
	}

	snow_update(s, settings);
	new_pile(s);
	return s;
}

static void snow_destroy(void *data)
{
	struct spazz_snow *s = data;
	obs_enter_graphics();
	gs_effect_destroy(s->effect);
	gs_texture_destroy(s->pile_tex);
	obs_leave_graphics();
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
	}

	/* nothing to do while it isn't being shown anywhere */
	if (!obs_source_showing(s->source)) {
		return;
	}
	const float dt = clampf(seconds, 0.0f, 0.1f);
	s->t += dt;
	/* keep the float precision healthy on very long streams */
	if (s->t > 3600.0 * 6.0) {
		s->t -= 3600.0 * 6.0;
	}
	grow_pile(s, dt);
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

	struct vec2 size;
	vec2_set(&size, (float)s->width, (float)s->height);

	const bool prev_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);

	/* every value is set right before the draw: libobs clears them when a
	 * technique ends */
	gs_effect_set_texture(s->p_pile, s->pile_tex);
	gs_effect_set_vec2(s->p_size, &size);
	gs_effect_set_float(s->p_t, (float)s->t);
	gs_effect_set_float(s->p_amount, s->amount);
	gs_effect_set_float(s->p_flake, s->flake_size);
	gs_effect_set_float(s->p_fall, s->fall);
	gs_effect_set_float(s->p_wind, s->wind);
	gs_effect_set_float(s->p_sway, s->sway);
	gs_effect_set_float(s->p_soft, s->softness);
	gs_effect_set_float(s->p_sparkle, s->sparkle);
	gs_effect_set_float(s->p_opacity, s->opacity);
	gs_effect_set_float(s->p_pile_max, s->pile_height);
	gs_effect_set_float(s->p_pile_on, s->pile_on ? 1.0f : 0.0f);
	gs_effect_set_vec3(s->p_snow_col, &s->snow_col);
	gs_effect_set_vec3(s->p_shade_col, &s->shade_col);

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
	obs_register_source(&spazz_snow_info);
	return true;
}
