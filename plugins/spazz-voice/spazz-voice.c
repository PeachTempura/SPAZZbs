/* SPAZZ Voice Style: an audio filter that turns a mic into a broadcaster
 * (1950s newscaster, church echo, walkie-talkie...). The sound work is in
 * voice-dsp.c; this is the OBS side. The Audio Overlays dock drives it. */

#include <obs-module.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <media-io/audio-io.h>
#include <math.h>

#include "voice-dsp.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("spazz-voice", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "SPAZZbs broadcaster voice styles";
}

#define T_(s) obs_module_text(s)

struct spazz_voice {
	obs_source_t *source;
	struct voice *v;
	pthread_mutex_t mutex;
	int style;
	struct voice_knobs knobs;
	bool dirty;
	size_t channels;
	uint64_t next_ts;
};

static const char *sv_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("SpazzVoice");
}

static void sv_update(void *data, obs_data_t *settings)
{
	struct spazz_voice *s = data;
	pthread_mutex_lock(&s->mutex);
	s->style = voice_style_find(obs_data_get_string(settings, "style"));
	s->knobs.amount = (float)obs_data_get_int(settings, "amount") / 100.0f;
	s->knobs.space = (float)obs_data_get_int(settings, "space") / 100.0f;
	s->knobs.extras = (float)obs_data_get_int(settings, "extras") / 100.0f;
	s->knobs.out_db = (float)obs_data_get_double(settings, "volume");
	s->dirty = true;
	pthread_mutex_unlock(&s->mutex);
}

static void *sv_create(obs_data_t *settings, obs_source_t *source)
{
	struct spazz_voice *s = bzalloc(sizeof(*s));
	s->source = source;
	s->channels = audio_output_get_channels(obs_get_audio());
	s->v = voice_create(audio_output_get_sample_rate(obs_get_audio()));
	if (!s->v || pthread_mutex_init(&s->mutex, NULL) != 0) {
		voice_destroy(s->v);
		bfree(s);
		return NULL;
	}
	sv_update(s, settings);
	return s;
}

static void sv_destroy(void *data)
{
	struct spazz_voice *s = data;
	pthread_mutex_destroy(&s->mutex);
	voice_destroy(s->v);
	bfree(s);
}

static struct obs_audio_data *sv_filter_audio(void *data, struct obs_audio_data *audio)
{
	struct spazz_voice *s = data;

	pthread_mutex_lock(&s->mutex);
	if (s->dirty) {
		voice_set(s->v, s->style, &s->knobs);
		s->dirty = false;
	}
	pthread_mutex_unlock(&s->mutex);

	/* coming back after being switched off (or a long gap): start clean so
	 * old echoes don't play */
	if (s->next_ts && (audio->timestamp > s->next_ts + 500000000ULL || audio->timestamp + 500000000ULL < s->next_ts))
		voice_reset(s->v);
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	s->next_ts = audio->timestamp + (uint64_t)audio->frames * 1000000000ULL / (rate ? rate : 48000);

	float *planes[MAX_AV_PLANES] = {0};
	size_t ch = s->channels > MAX_AV_PLANES ? MAX_AV_PLANES : s->channels;
	for (size_t i = 0; i < ch; i++)
		planes[i] = (float *)audio->data[i];
	voice_process(s->v, planes, ch, audio->frames);
	return audio;
}

static void sv_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "style", voice_styles[0].id);
	obs_data_set_default_int(settings, "amount", 100);
	obs_data_set_default_int(settings, "space", 100);
	obs_data_set_default_int(settings, "extras", 100);
	obs_data_set_default_double(settings, "volume", 0.0);
}

static obs_properties_t *sv_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = obs_properties_add_text(props, "info", T_("Info"), OBS_TEXT_INFO);
	UNUSED_PARAMETER(p);

	obs_property_t *list =
		obs_properties_add_list(props, "style", T_("Style"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (int i = 0; i < voice_style_count; i++)
		obs_property_list_add_string(list, voice_styles[i].name, voice_styles[i].id);

	p = obs_properties_add_int_slider(props, "amount", T_("Amount"), 0, 100, 1);
	obs_property_int_set_suffix(p, " %");
	p = obs_properties_add_int_slider(props, "space", T_("Space"), 0, 200, 1);
	obs_property_int_set_suffix(p, " %");
	p = obs_properties_add_int_slider(props, "extras", T_("Extras"), 0, 200, 1);
	obs_property_int_set_suffix(p, " %");
	p = obs_properties_add_float_slider(props, "volume", T_("Volume"), -12.0, 12.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	return props;
}

static struct obs_source_info spazz_voice_info = {
	.id = "spazz_voice",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = sv_name,
	.create = sv_create,
	.destroy = sv_destroy,
	.update = sv_update,
	.filter_audio = sv_filter_audio,
	.get_defaults = sv_defaults,
	.get_properties = sv_properties,
};

/* the Audio Overlays dock asks for the style list (names and blurbs) */
static void json_str(struct dstr *out, const char *s)
{
	dstr_cat_ch(out, '"');
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') {
			dstr_cat_ch(out, '\\');
			dstr_cat_ch(out, *s);
		} else if ((unsigned char)*s < 0x20) {
			dstr_cat_ch(out, ' ');
		} else {
			dstr_cat_ch(out, *s);
		}
	}
	dstr_cat_ch(out, '"');
}

static void proc_styles(void *unused, calldata_t *cd)
{
	UNUSED_PARAMETER(unused);
	struct dstr out = {0};
	dstr_cat_ch(&out, '[');
	for (int i = 0; i < voice_style_count; i++) {
		if (i)
			dstr_cat_ch(&out, ',');
		dstr_cat(&out, "{\"id\":");
		json_str(&out, voice_styles[i].id);
		dstr_cat(&out, ",\"name\":");
		json_str(&out, voice_styles[i].name);
		dstr_cat(&out, ",\"about\":");
		json_str(&out, voice_styles[i].about);
		dstr_cat_ch(&out, '}');
	}
	dstr_cat_ch(&out, ']');
	calldata_set_string(cd, "json", out.array);
	dstr_free(&out);
}

bool obs_module_load(void)
{
	obs_register_source(&spazz_voice_info);
	proc_handler_add(obs_get_proc_handler(), "void spazz_voice_styles(out string json)", proc_styles, NULL);
	return true;
}
