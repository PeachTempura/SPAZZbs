/******************************************************************************
    SPAZZbs - SpazzNews: a parody news overlay (network bug, LIVE clock,
    BREAKING banner, ticker, lower third, markets, weather, experts, viewer
    reactions from chat), laid out in the SpazzNews editor.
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

/* The overlay itself is a web page (data/news/index.html) drawn by a
 * private browser source. Its layout and words are one JSON string in the
 * "config" setting, written by the SpazzNews editor in the app: the page
 * gets it in its address when it loads, and through obs-browser's
 * "javascript_event" after every change. Chat from the Chat dock is passed
 * on the same way for the Viewer Reactions box. */

#include <obs-module.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("spazz-news", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "SPAZZbs SpazzNews";
}

#define T_(s) obs_module_text(s)

struct spazz_news {
	obs_source_t *source;
	obs_source_t *browser;
	volatile long width, height;
};

/* a local file as the browser's "http://absolute/" address, the way
 * obs-browser does it for local files */
static void absolute_url(struct dstr *out, const char *path)
{
	static const char hexd[] = "0123456789ABCDEF";
	dstr_copy(out, "http://absolute/");
	for (const unsigned char *p = (const unsigned char *)path; p && *p; p++) {
		unsigned char ch = *p;
		if (ch == '\\') {
			ch = '/';
		}
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
		    ch == '.' || ch == '_' || ch == '~' || ch == '/' || ch == ':') {
			dstr_ncat(out, (const char *)&ch, 1);
		} else {
			char esc[4] = {'%', hexd[ch >> 4], hexd[ch & 15], 0};
			dstr_cat(out, esc);
		}
	}
}

static void hash_encode(struct dstr *out, const char *s)
{
	static const char hexd[] = "0123456789ABCDEF";
	for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
		const unsigned char ch = *p;
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
		    ch == '.' || ch == '_' || ch == '~') {
			dstr_ncat(out, (const char *)&ch, 1);
		} else {
			char esc[4] = {'%', hexd[ch >> 4], hexd[ch & 15], 0};
			dstr_cat(out, esc);
		}
	}
}

static void send_event(struct spazz_news *sn, const char *name, const char *json)
{
	if (!sn->browser) {
		return;
	}
	proc_handler_t *ph = obs_source_get_proc_handler(sn->browser);
	if (!ph) {
		return;
	}
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "eventName", name);
	calldata_set_string(&cd, "jsonString", json && *json ? json : "{}");
	proc_handler_call(ph, "javascript_event", &cd);
	calldata_free(&cd);
}

static void canvas_size(uint32_t *w, uint32_t *h)
{
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height) {
		*w = ovi.base_width;
		*h = ovi.base_height;
	} else {
		*w = 1920;
		*h = 1080;
	}
}

static void make_browser(struct spazz_news *sn, const char *config)
{
	char *page = obs_module_file("news/index.html");
	if (!page) {
		blog(LOG_ERROR, "[spazznews] news/index.html is missing");
		return;
	}
	uint32_t w, h;
	canvas_size(&w, &h);
	os_atomic_set_long(&sn->width, (long)w);
	os_atomic_set_long(&sn->height, (long)h);

	struct dstr url = {0};
	absolute_url(&url, page);
	dstr_cat(&url, "#");
	hash_encode(&url, config && *config ? config : "{}");

	obs_data_t *bs = obs_data_create();
	obs_data_set_bool(bs, "is_local_file", false);
	obs_data_set_string(bs, "url", url.array);
	obs_data_set_int(bs, "width", w);
	obs_data_set_int(bs, "height", h);
	obs_data_set_bool(bs, "fps_custom", true);
	obs_data_set_int(bs, "fps", 60);
	obs_data_set_bool(bs, "shutdown", false);
	obs_data_set_bool(bs, "restart_when_active", false);
	obs_data_set_bool(bs, "reroute_audio", false);
	obs_data_set_string(bs, "css",
			    "body { background-color: rgba(0, 0, 0, 0); margin: 0px auto; overflow: hidden; }");

	sn->browser = obs_source_create_private("browser_source", "SpazzNews page", bs);
	if (!sn->browser) {
		blog(LOG_WARNING, "[spazznews] the browser source isn't available");
	} else {
		obs_source_add_active_child(sn->source, sn->browser);
	}
	obs_data_release(bs);
	dstr_free(&url);
	bfree(page);
}

/* chat from the Chat dock, for the Viewer Reactions box */
static void chat_message(void *data, calldata_t *cd)
{
	struct spazz_news *sn = data;
	const char *text = calldata_string(cd, "text");
	const char *user = calldata_string(cd, "user");
	if (!text || !*text) {
		return;
	}
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "text", text);
	obs_data_set_string(d, "user", user ? user : "");
	obs_data_set_string(d, "platform", calldata_string(cd, "platform"));
	send_event(sn, "spazznews_chat", obs_data_get_json(d));
	obs_data_release(d);
}

static const char *sn_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("SpazzNews");
}

static void sn_update(void *data, obs_data_t *settings)
{
	struct spazz_news *sn = data;
	send_event(sn, "spazznews_config", obs_data_get_string(settings, "config"));
}

static void sn_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "config", "{}");
}

static bool edit_clicked(obs_properties_t *props, obs_property_t *prop, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(prop);
	struct spazz_news *sn = data;
	if (!sn) {
		return false;
	}
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "uuid", obs_source_get_uuid(sn->source));
	proc_handler_call(obs_get_proc_handler(), "spazz_news_edit", &cd);
	calldata_free(&cd);
	return false;
}

static obs_properties_t *sn_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(props, "info", T_("Info"), OBS_TEXT_INFO);
	obs_properties_add_button2(props, "edit", T_("OpenEditor"), edit_clicked, data);
	return props;
}

static void *sn_create(obs_data_t *settings, obs_source_t *source)
{
	struct spazz_news *sn = bzalloc(sizeof(*sn));
	sn->source = source;
	make_browser(sn, obs_data_get_string(settings, "config"));
	signal_handler_connect(obs_get_signal_handler(), "spazz_chat_message", chat_message, sn);
	return sn;
}

static void sn_destroy(void *data)
{
	struct spazz_news *sn = data;
	signal_handler_disconnect(obs_get_signal_handler(), "spazz_chat_message", chat_message, sn);
	if (sn->browser) {
		obs_source_remove_active_child(sn->source, sn->browser);
		obs_source_release(sn->browser);
	}
	bfree(sn);
}

/* follow the canvas size */
static void sn_tick(void *data, float seconds)
{
	UNUSED_PARAMETER(seconds);
	struct spazz_news *sn = data;
	uint32_t w, h;
	canvas_size(&w, &h);
	if ((long)w != os_atomic_load_long(&sn->width) || (long)h != os_atomic_load_long(&sn->height)) {
		os_atomic_set_long(&sn->width, (long)w);
		os_atomic_set_long(&sn->height, (long)h);
		if (sn->browser) {
			obs_data_t *bs = obs_data_create();
			obs_data_set_int(bs, "width", w);
			obs_data_set_int(bs, "height", h);
			obs_source_update(sn->browser, bs);
			obs_data_release(bs);
		}
	}
}

static void sn_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct spazz_news *sn = data;
	if (sn->browser) {
		obs_source_video_render(sn->browser);
	}
}

static uint32_t sn_width(void *data)
{
	struct spazz_news *sn = data;
	return (uint32_t)os_atomic_load_long(&sn->width);
}

static uint32_t sn_height(void *data)
{
	struct spazz_news *sn = data;
	return (uint32_t)os_atomic_load_long(&sn->height);
}

static void sn_enum_sources(void *data, obs_source_enum_proc_t cb, void *param)
{
	struct spazz_news *sn = data;
	if (sn->browser) {
		cb(sn->source, sn->browser, param);
	}
}

static enum gs_color_space sn_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	struct spazz_news *sn = data;
	if (sn->browser) {
		return obs_source_get_color_space(sn->browser, count, preferred);
	}
	return count ? preferred[0] : GS_CS_SRGB;
}

static struct obs_source_info spazz_news_info = {
	.id = "spazz_news",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW,
	.get_name = sn_get_name,
	.create = sn_create,
	.destroy = sn_destroy,
	.update = sn_update,
	.get_defaults = sn_defaults,
	.get_properties = sn_properties,
	.video_tick = sn_tick,
	.video_render = sn_render,
	.get_width = sn_width,
	.get_height = sn_height,
	.enum_active_sources = sn_enum_sources,
	.enum_all_sources = sn_enum_sources,
	.video_get_color_space = sn_color_space,
	.icon_type = OBS_ICON_TYPE_TEXT,
};

bool obs_module_load(void)
{
	/* declared here as well as by SPAZZ Snow, whichever loads first */
	signal_handler_add(obs_get_signal_handler(),
			   "void spazz_chat_message(string text, string user, string platform)");
	obs_register_source(&spazz_news_info);
	return true;
}
