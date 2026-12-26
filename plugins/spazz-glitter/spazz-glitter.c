/* SPAZZ Glitter: any picture or video as a wall of tiny glowing LEDs.
 *
 * "spazz_glitter" is a source: the built-in cherry blossoms, or your own
 * picture or video. "spazz_glitter_filter" is the same effect as a filter,
 * for anything already in a scene. */

#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <math.h>
#include <string.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("spazz-glitter", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "SPAZZbs LED glitter effect";
}

#define T_(s) obs_module_text(s)

enum { FIT_FILL, FIT_WHOLE, FIT_STRETCH };

/* the numbers that go straight to the shader: settings key = uniform name */
struct slider {
	const char *key, *label, *group;
	double min, max, step, def;
	double scale; /* slider units to shader units */
	const char *suffix;
};

static const struct slider sliders[] = {
	{"pitch", "Pitch", "Dots", 3, 40, 0.5, 6, 1, " px"},
	{"dot_size", "Size", "Dots", 10, 100, 1, 52, 0.01, " %"},
	{"grow", "Grow", "Dots", 0, 100, 1, 25, 0.01, " %"},
	{"unlit", "Unlit", "Dots", 0, 100, 1, 0, 0.0015, " %"},
	{"gain", "Gain", "Picture", 10, 400, 1, 100, 0.01, " %"},
	{"contrast", "Contrast", "Picture", 40, 300, 1, 115, 0.01, " %"},
	{"edges", "Edges", "Picture", 0, 200, 1, 60, 0.01, " %"},
	{"twinkle", "Twinkle", "Sparkle", 0, 100, 1, 45, 0.01, " %"},
	{"shimmer", "Shimmer", "Sparkle", 0, 100, 1, 55, 0.01, " %"},
	{"sparks", "Sparks", "Sparkle", 0, 100, 1, 30, 0.01, " %"},
	{"sway", "Sway", "Sparkle", 0, 100, 1, 25, 0.03, " %"},
	{"speed", "Speed", "Sparkle", 0, 300, 1, 100, 0.01, " %"},
	{"glow", "Glow", "Sparkle", 0, 200, 1, 45, 0.01, " %"},
	{"bg", "Background", "Sparkle", 0, 100, 1, 100, 0.01, " %"},
};
#define SLIDERS (sizeof(sliders) / sizeof(sliders[0]))

static const char *groups[] = {"Dots", "Picture", "Sparkle"};

/* colours are 0xRRGGBB here; tint 0 keeps the picture's own */
struct preset {
	const char *name;
	int tint, shape;
	uint32_t dark, mid, hot;
	double pitch, dot_size, grow, gain, contrast, edges, twinkle, shimmer, sparks, glow;
};

static const struct preset presets[] = {
	{"Night Blossoms", 0, 0, 0x38101f, 0xb8385f, 0xffc4d8, 6, 52, 25, 100, 115, 60, 45, 55, 30, 45},
	{"Picture's Own Colours", 0, 0, 0x202020, 0x909090, 0xffffff, 6, 62, 15, 125, 90, 25, 20, 20, 12, 35},
	{"Hot Pink", 1, 0, 0x3d0320, 0xff1a75, 0xffd0e6, 6, 55, 30, 120, 105, 60, 45, 50, 30, 60},
	{"Mint Glitter", 1, 1, 0x03302a, 0x2ee6b8, 0xe0fff6, 7, 60, 50, 120, 105, 60, 55, 45, 45, 60},
	{"Gold Dust", 1, 1, 0x331a02, 0xe89a1c, 0xfff0b8, 5, 60, 60, 120, 110, 70, 70, 50, 80, 55},
	{"Acid Lime", 1, 0, 0x142b00, 0xa6f000, 0xf6ffc4, 6, 55, 25, 120, 110, 60, 35, 50, 25, 55},
	{"Ice", 1, 2, 0x051a3d, 0x4aa8ff, 0xf0faff, 7, 70, 40, 120, 105, 70, 50, 55, 50, 60},
	{"Stadium Screen", 0, 1, 0x202020, 0x909090, 0xffffff, 10, 82, 0, 135, 90, 10, 5, 10, 0, 50},
};
#define PRESETS (sizeof(presets) / sizeof(presets[0]))

struct glitter {
	obs_source_t *source;
	bool filter;

	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_size, *p_grid, *p_scale, *p_off, *p_t, *p_tint, *p_shape, *p_col[3];
	gs_eparam_t *p_slider[SLIDERS];
	gs_texrender_t *input, *grid;

	pthread_mutex_t mutex;
	obs_source_t *media; /* the picture or video (source only) */
	char *media_key;

	float val[SLIDERS];
	int fit, shape;
	bool tint;
	struct vec4 col[3];

	double t;
	uint32_t cx, cy;
	bool busy;
	bool due;                /* a new frame: work the LEDs out again */
	uint32_t made_w, made_h; /* the size they were made for */
};

/* ------------------------------------------------------------------ */

static bool is_picture(const char *path)
{
	const char *ext = path ? strrchr(path, '.') : NULL;
	static const char *exts[] = {".png", ".jpg", ".jpeg", ".bmp", ".tga", ".gif", ".webp", ".psd", ".jxr"};
	for (size_t i = 0; ext && i < sizeof(exts) / sizeof(exts[0]); i++) {
		if (astrcmpi(ext, exts[i]) == 0)
			return true;
	}
	return false;
}

static obs_source_t *media_ref(struct glitter *g)
{
	pthread_mutex_lock(&g->mutex);
	obs_source_t *m = g->media ? obs_source_get_ref(g->media) : NULL;
	pthread_mutex_unlock(&g->mutex);
	return m;
}

static void set_media(struct glitter *g, obs_source_t *next)
{
	pthread_mutex_lock(&g->mutex);
	obs_source_t *old = g->media;
	g->media = next;
	pthread_mutex_unlock(&g->mutex);
	/* it plays while this source is on screen */
	if (next)
		obs_source_add_active_child(g->source, next);
	if (old) {
		obs_source_remove_active_child(g->source, old);
		obs_source_release(old);
	}
}

static void update_media(struct glitter *g, obs_data_t *settings)
{
	const bool own = strcmp(obs_data_get_string(settings, "from"), "file") == 0;
	char *path = own ? bstrdup(obs_data_get_string(settings, "file")) : obs_module_file("blossoms.png");
	if (g->media_key && path && strcmp(g->media_key, path) == 0) {
		bfree(path);
		return;
	}
	bfree(g->media_key);
	g->media_key = path;

	obs_source_t *next = NULL;
	if (path && *path) {
		obs_data_t *s = obs_data_create();
		if (is_picture(path)) {
			obs_data_set_string(s, "file", path);
			next = obs_source_create_private("image_source", "SPAZZ Glitter picture", s);
		} else {
			obs_data_set_string(s, "local_file", path);
			obs_data_set_bool(s, "is_local_file", true);
			obs_data_set_bool(s, "looping", true);
			obs_data_set_bool(s, "restart_on_activate", false);
			obs_data_set_bool(s, "hw_decode", true);
			next = obs_source_create_private("ffmpeg_source", "SPAZZ Glitter video", s);
		}
		obs_data_release(s);
	}
	set_media(g, next);
}

static void glitter_update(void *data, obs_data_t *settings)
{
	struct glitter *g = data;
	for (size_t i = 0; i < SLIDERS; i++)
		g->val[i] = (float)(obs_data_get_double(settings, sliders[i].key) * sliders[i].scale);
	g->fit = (int)obs_data_get_int(settings, "fit");
	g->shape = (int)obs_data_get_int(settings, "shape");
	g->tint = obs_data_get_bool(settings, "tint");
	vec4_from_rgba(&g->col[0], (uint32_t)obs_data_get_int(settings, "dark"));
	vec4_from_rgba(&g->col[1], (uint32_t)obs_data_get_int(settings, "mid"));
	vec4_from_rgba(&g->col[2], (uint32_t)obs_data_get_int(settings, "hot"));
	if (!g->filter)
		update_media(g, settings);
	g->due = true;
}

static void canvas_size(struct glitter *g)
{
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi)) {
		g->cx = ovi.base_width;
		g->cy = ovi.base_height;
	}
}

static void glitter_destroy(void *data)
{
	struct glitter *g = data;
	if (g->media)
		set_media(g, NULL);
	obs_enter_graphics();
	gs_effect_destroy(g->effect);
	gs_texrender_destroy(g->input);
	gs_texrender_destroy(g->grid);
	obs_leave_graphics();
	pthread_mutex_destroy(&g->mutex);
	bfree(g->media_key);
	bfree(g);
}

static void *create(obs_data_t *settings, obs_source_t *source, bool filter)
{
	struct glitter *g = bzalloc(sizeof(*g));
	g->source = source;
	g->filter = filter;
	pthread_mutex_init(&g->mutex, NULL);

	char *path = obs_module_file("spazz-glitter.effect");
	char *errors = NULL;
	obs_enter_graphics();
	g->effect = path ? gs_effect_create_from_file(path, &errors) : NULL;
	g->input = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	g->grid = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	obs_leave_graphics();
	bfree(path);
	if (!g->effect) {
		blog(LOG_ERROR, "[SPAZZ Glitter] shader didn't load: %s", errors ? errors : "file missing");
		bfree(errors);
		glitter_destroy(g);
		return NULL;
	}
	bfree(errors);

	static const char *cols[] = {"c_dark", "c_mid", "c_hot"};
	g->p_image = gs_effect_get_param_by_name(g->effect, "image");
	g->p_size = gs_effect_get_param_by_name(g->effect, "size");
	g->p_grid = gs_effect_get_param_by_name(g->effect, "grid_tex");
	g->p_scale = gs_effect_get_param_by_name(g->effect, "uv_scale");
	g->p_off = gs_effect_get_param_by_name(g->effect, "uv_off");
	g->p_t = gs_effect_get_param_by_name(g->effect, "t");
	g->p_tint = gs_effect_get_param_by_name(g->effect, "tint");
	g->p_shape = gs_effect_get_param_by_name(g->effect, "shape");
	for (int i = 0; i < 3; i++)
		g->p_col[i] = gs_effect_get_param_by_name(g->effect, cols[i]);
	for (size_t i = 0; i < SLIDERS; i++) /* "speed" isn't in the shader */
		g->p_slider[i] = gs_effect_get_param_by_name(g->effect, sliders[i].key);

	canvas_size(g);
	glitter_update(g, settings);
	return g;
}

static void *source_create(obs_data_t *settings, obs_source_t *source)
{
	return create(settings, source, false);
}

static void *filter_create(obs_data_t *settings, obs_source_t *source)
{
	return create(settings, source, true);
}

static void glitter_tick(void *data, float seconds)
{
	struct glitter *g = data;
	float speed = 1.0f;
	for (size_t i = 0; i < SLIDERS; i++) {
		if (strcmp(sliders[i].key, "speed") == 0)
			speed = g->val[i];
	}
	/* wraps after two hours so the maths stays precise on long streams */
	g->t = fmod(g->t + seconds * speed, 7200.0);
	if (!g->filter)
		canvas_size(g);
	g->due = true;
}

/* ------------------------------------------------------------------ */

static void set_params(struct glitter *g, gs_texture_t *tex, const struct vec2 *size, const struct vec2 *grid,
		       const struct vec2 *scale, const struct vec2 *off)
{
	gs_effect_set_texture(g->p_image, tex);
	gs_effect_set_vec2(g->p_size, size);
	gs_effect_set_vec2(g->p_grid, grid);
	gs_effect_set_vec2(g->p_scale, scale);
	gs_effect_set_vec2(g->p_off, off);
	gs_effect_set_float(g->p_t, (float)g->t);
	gs_effect_set_float(g->p_tint, g->tint ? 1.0f : 0.0f);
	gs_effect_set_float(g->p_shape, (float)g->shape);
	for (int i = 0; i < 3; i++) {
		struct vec3 c;
		vec3_set(&c, g->col[i].x, g->col[i].y, g->col[i].z);
		gs_effect_set_vec3(g->p_col[i], &c);
	}
	for (size_t i = 0; i < SLIDERS; i++) {
		if (g->p_slider[i])
			gs_effect_set_float(g->p_slider[i], g->val[i]);
	}
}

/* the picture, video or filtered source, into g->input */
static bool capture(struct glitter *g, obs_source_t *src, uint32_t w, uint32_t h, bool plain)
{
	gs_texrender_reset(g->input);
	if (!gs_texrender_begin(g->input, w, h))
		return false;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	if (plain)
		obs_source_default_render(src);
	else
		obs_source_video_render(src);
	gs_blend_state_pop();
	gs_texrender_end(g->input);
	return true;
}

static void draw(struct glitter *g, uint32_t w, uint32_t h, uint32_t pw, uint32_t ph, bool make)
{
	const float pitch = g->val[0] < 1.0f ? 1.0f : g->val[0];
	const uint32_t gw = (uint32_t)ceilf((float)w / pitch), gh = (uint32_t)ceilf((float)h / pitch);

	struct vec2 size, grid, scale, off;
	vec2_set(&size, (float)w, (float)h);
	vec2_set(&grid, (float)gw, (float)gh);
	vec2_set(&scale, 1.0f, 1.0f);
	if (g->fit != FIT_STRETCH && !g->filter) {
		const float out = (float)w / (float)h, pic = (float)pw / (float)ph;
		if ((g->fit == FIT_FILL) == (pic > out))
			scale.x = out / pic;
		else
			scale.y = pic / out;
	}
	vec2_set(&off, 0.5f - 0.5f * scale.x, 0.5f - 0.5f * scale.y);

	if (make) {
		gs_texrender_reset(g->grid);
		if (!gs_texrender_begin(g->grid, gw, gh))
			return;
		gs_ortho(0.0f, (float)gw, 0.0f, (float)gh, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		set_params(g, gs_texrender_get_texture(g->input), &size, &grid, &scale, &off);
		while (gs_effect_loop(g->effect, "Grid"))
			gs_draw_sprite(gs_texrender_get_texture(g->input), 0, gw, gh);
		gs_blend_state_pop();
		gs_texrender_end(g->grid);
		g->made_w = w;
		g->made_h = h;
	}

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	set_params(g, gs_texrender_get_texture(g->grid), &size, &grid, &scale, &off);
	while (gs_effect_loop(g->effect, "Draw"))
		gs_draw_sprite(gs_texrender_get_texture(g->grid), 0, w, h);
	gs_blend_state_pop();
}

static void glitter_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct glitter *g = data;
	obs_source_t *src = NULL;
	bool plain = false;
	uint32_t pw, ph;

	if (g->busy)
		return;
	if (g->filter) {
		obs_source_t *target = obs_filter_get_target(g->source), *parent = obs_filter_get_parent(g->source);
		pw = target ? obs_source_get_base_width(target) : 0;
		ph = target ? obs_source_get_base_height(target) : 0;
		if (!pw || !ph || !parent) {
			obs_source_skip_video_filter(g->source);
			return;
		}
		const uint32_t flags = obs_source_get_output_flags(target);
		plain = target == parent && !(flags & OBS_SOURCE_CUSTOM_DRAW) && !(flags & OBS_SOURCE_ASYNC);
		src = obs_source_get_ref(target);
	} else {
		src = media_ref(g);
		pw = src ? obs_source_get_width(src) : 0;
		ph = src ? obs_source_get_height(src) : 0;
	}

	if (src && pw && ph) {
		const uint32_t w = g->filter ? pw : g->cx, h = g->filter ? ph : g->cy;
		const bool linear = gs_set_linear_srgb(false);
		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);
		g->busy = true;
		/* drawn again in the same frame (preview, projector): the LEDs
		 * are the same, so only draw them */
		const bool make = g->due || w != g->made_w || h != g->made_h;
		if (w && h && (!make || capture(g, src, pw, ph, plain))) {
			draw(g, w, h, pw, ph, make);
			g->due = false;
		}
		g->busy = false;
		gs_enable_framebuffer_srgb(srgb);
		gs_set_linear_srgb(linear);
	}
	obs_source_release(src);
}

static uint32_t glitter_width(void *data)
{
	return ((struct glitter *)data)->cx;
}

static uint32_t glitter_height(void *data)
{
	return ((struct glitter *)data)->cy;
}

static void glitter_enum(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct glitter *g = data;
	obs_source_t *m = media_ref(g);
	if (m) {
		cb(g->source, m, param);
		obs_source_release(m);
	}
}

/* ------------------------------------------------------------------ */
/* settings                                                            */

/* 0xRRGGBB to the 0xAABBGGRR OBS keeps */
static long long obs_color(uint32_t c)
{
	return (long long)(0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | (c >> 16));
}

static void glitter_defaults(obs_data_t *s)
{
	for (size_t i = 0; i < SLIDERS; i++)
		obs_data_set_default_double(s, sliders[i].key, sliders[i].def);
	obs_data_set_default_string(s, "from", "blossoms");
	obs_data_set_default_string(s, "preset", presets[0].name);
	obs_data_set_default_string(s, "preset_applied", presets[0].name);
	obs_data_set_default_int(s, "dark", obs_color(presets[0].dark));
	obs_data_set_default_int(s, "mid", obs_color(presets[0].mid));
	obs_data_set_default_int(s, "hot", obs_color(presets[0].hot));
}

static bool preset_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const char *name = obs_data_get_string(s, "preset");
	/* also called when the window opens: only act on a real pick */
	if (strcmp(name, obs_data_get_string(s, "preset_applied")) == 0)
		return false;
	obs_data_set_string(s, "preset_applied", name);
	for (size_t i = 0; i < PRESETS; i++) {
		const struct preset *q = &presets[i];
		if (strcmp(q->name, name) != 0)
			continue;
		obs_data_set_bool(s, "tint", q->tint != 0);
		obs_data_set_int(s, "shape", q->shape);
		obs_data_set_int(s, "dark", obs_color(q->dark));
		obs_data_set_int(s, "mid", obs_color(q->mid));
		obs_data_set_int(s, "hot", obs_color(q->hot));
		obs_data_set_double(s, "pitch", q->pitch);
		obs_data_set_double(s, "dot_size", q->dot_size);
		obs_data_set_double(s, "grow", q->grow);
		obs_data_set_double(s, "gain", q->gain);
		obs_data_set_double(s, "contrast", q->contrast);
		obs_data_set_double(s, "edges", q->edges);
		obs_data_set_double(s, "twinkle", q->twinkle);
		obs_data_set_double(s, "shimmer", q->shimmer);
		obs_data_set_double(s, "sparks", q->sparks);
		obs_data_set_double(s, "glow", q->glow);
		for (int c = 0; c < 3; c++) {
			static const char *keys[] = {"dark", "mid", "hot"};
			obs_property_set_visible(obs_properties_get(props, keys[c]), q->tint != 0);
		}
		return true;
	}
	return false;
}

static bool tint_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const bool on = obs_data_get_bool(s, "tint");
	obs_property_set_visible(obs_properties_get(props, "dark"), on);
	obs_property_set_visible(obs_properties_get(props, "mid"), on);
	obs_property_set_visible(obs_properties_get(props, "hot"), on);
	return true;
}

static bool from_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	const bool own = strcmp(obs_data_get_string(s, "from"), "file") == 0;
	obs_property_set_visible(obs_properties_get(props, "file"), own);
	return true;
}

static obs_properties_t *glitter_properties(void *data)
{
	struct glitter *g = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	if (!g || !g->filter) {
		p = obs_properties_add_list(props, "from", T_("From"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, T_("From.Blossoms"), "blossoms");
		obs_property_list_add_string(p, T_("From.File"), "file");
		obs_property_set_modified_callback(p, from_changed);

		struct dstr f = {0};
		dstr_printf(&f,
			    "%s (*.png *.jpg *.jpeg *.bmp *.tga *.gif *.webp *.psd *.jxr *.mp4 *.mov *.mkv *.webm *.avi "
			    "*.m4v *.ts *.flv)",
			    T_("FileTypes"));
		obs_properties_add_path(props, "file", T_("File"), OBS_PATH_FILE, f.array, NULL);
		dstr_free(&f);

		p = obs_properties_add_list(props, "fit", T_("Fit"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, T_("Fit.Fill"), FIT_FILL);
		obs_property_list_add_int(p, T_("Fit.Whole"), FIT_WHOLE);
		obs_property_list_add_int(p, T_("Fit.Stretch"), FIT_STRETCH);
	}

	p = obs_properties_add_list(props, "preset", T_("Preset"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (size_t i = 0; i < PRESETS; i++)
		obs_property_list_add_string(p, presets[i].name, presets[i].name);
	obs_property_set_modified_callback(p, preset_changed);

	for (size_t n = 0; n < sizeof(groups) / sizeof(groups[0]); n++) {
		obs_properties_t *grp = obs_properties_create();
		if (n == 0) {
			p = obs_properties_add_list(grp, "shape", T_("Shape"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
			obs_property_list_add_int(p, T_("Shape.Square"), 0);
			obs_property_list_add_int(p, T_("Shape.Round"), 1);
			obs_property_list_add_int(p, T_("Shape.Diamond"), 2);
		}
		for (size_t i = 0; i < SLIDERS; i++) {
			const struct slider *sl = &sliders[i];
			if (strcmp(sl->group, groups[n]) != 0)
				continue;
			p = obs_properties_add_float_slider(grp, sl->key, T_(sl->label), sl->min, sl->max, sl->step);
			obs_property_float_set_suffix(p, sl->suffix);
		}
		if (n == 1) {
			p = obs_properties_add_bool(grp, "tint", T_("Tint"));
			obs_property_set_modified_callback(p, tint_changed);
			obs_properties_add_color(grp, "dark", T_("Dark"));
			obs_properties_add_color(grp, "mid", T_("Mid"));
			obs_properties_add_color(grp, "hot", T_("Hot"));
		}
		char id[32];
		snprintf(id, sizeof(id), "grp_%s", groups[n]);
		obs_properties_add_group(props, id, T_(groups[n]), OBS_GROUP_NORMAL, grp);
	}
	return props;
}

static const char *glitter_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("SpazzGlitter");
}

static struct obs_source_info glitter_source = {
	.id = "spazz_glitter",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.icon_type = OBS_ICON_TYPE_IMAGE,
	.get_name = glitter_name,
	.create = source_create,
	.destroy = glitter_destroy,
	.update = glitter_update,
	.video_tick = glitter_tick,
	.video_render = glitter_render,
	.get_width = glitter_width,
	.get_height = glitter_height,
	.enum_active_sources = glitter_enum,
	.get_defaults = glitter_defaults,
	.get_properties = glitter_properties,
};

static struct obs_source_info glitter_filter = {
	.id = "spazz_glitter_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.get_name = glitter_name,
	.create = filter_create,
	.destroy = glitter_destroy,
	.update = glitter_update,
	.video_tick = glitter_tick,
	.video_render = glitter_render,
	.get_defaults = glitter_defaults,
	.get_properties = glitter_properties,
};

bool obs_module_load(void)
{
	obs_register_source(&glitter_source);
	obs_register_source(&glitter_filter);
	return true;
}
