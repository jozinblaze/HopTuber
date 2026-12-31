// HopTuber - an OBS source that plays .pngtuber models
// Copyright (C) 2026 jozinblaze
//
// This program is free software; you can redistribute it and/or modify it under
// the terms of the GNU General Public License as published by the Free Software
// Foundation; either version 2 of the License, or (at your option) any later version.
//
// How it works: load_model opens the file and puts its pictures on the graphics
// card, heard gets the mic's sound, tick works out blinking and bouncing, and
// render draws the right picture.

#include <obs-module.h>
#include <graphics/matrix4.h>
#include <util/platform.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"

#define HOPTUBER_VERSION "0.4.0"
#define BIGGEST_FILE (200 * 1024 * 1024)
#define HEIGHT 1080.0f     // how tall the source is in OBS before you resize it
#define HEADROOM 0.93f     // leaves space above the head for the bounce

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_name(void) { return "HopTuber"; }
MODULE_EXPORT const char *obs_module_description(void) { return "PNGTuber models that talk, blink and hop"; }

enum { EYES_OPEN_MOUTH_CLOSED, EYES_OPEN_MOUTH_OPEN, EYES_CLOSED_MOUTH_CLOSED, EYES_CLOSED_MOUTH_OPEN, YELLING, PICTURES };
#define SIZES 3
static const char *picture_names[PICTURES] = {"eyesOpen_mouthClosed", "eyesOpen_mouthOpen", "eyesClosed_mouthClosed",
					      "eyesClosed_mouthOpen", "yelling"}; // yelling is optional

struct hoptuber {
	obs_source_t *source;
	bool ready;

	// model
	char *path;
	char message[512]; // shown in the properties window
	gs_texture_t *pictures[PICTURES][SIZES];
	atomic_bool open_again;
	uint32_t width, height;
	float model_bounce, model_breathing, blink_min, blink_max;

	// mic. The lock is because OBS changes settings and draws at the same time
	pthread_mutex_t mic_lock;
	char *mic_name;
	obs_weak_source_t *mic;
	float mic_wait;
	atomic_int level; // dB x 100, written by the audio thread
	atomic_bool heard_something;
	float mic_silent_for;

	// settings
	float talk_at, yell_at, hold, bounce, breathing;
	bool dim;

	// right now
	float quiet_for, no_yell_for, time, push, until_blink, blinking, brightness;
	bool talking, yelling;
};

// ---------- model file ----------

static unsigned char *from_base64(const char *text, size_t *size)
{
	size_t length = strlen(text), out = 0;
	unsigned char *bytes = bmalloc(length / 4 * 3 + 4);
	uint32_t bits = 0;
	int count = 0;
	for (size_t i = 0; i < length && text[i] != '='; i++) {
		char c = text[i];
		int v = c >= 'A' && c <= 'Z'   ? c - 'A'
			: c >= 'a' && c <= 'z' ? c - 'a' + 26
			: c >= '0' && c <= '9' ? c - '0' + 52
			: c == '+'             ? 62
			: c == '/'             ? 63
					       : -1;
		if (v < 0) {
			bfree(bytes);
			return NULL;
		}
		bits = (bits << 6) | (uint32_t)v;
		if (++count == 4) {
			bytes[out++] = (unsigned char)(bits >> 16);
			bytes[out++] = (unsigned char)(bits >> 8);
			bytes[out++] = (unsigned char)bits;
			bits = 0;
			count = 0;
		}
	}
	if (count == 3) {
		bytes[out++] = (unsigned char)(bits >> 10);
		bytes[out++] = (unsigned char)(bits >> 2);
	} else if (count == 2) {
		bytes[out++] = (unsigned char)(bits >> 4);
	}
	*size = out;
	return bytes;
}

// OBS blends with the color already multiplied by the transparency, done in linear light
static void premultiply(unsigned char *p, size_t pixels)
{
	float to_linear[256];
	unsigned char to_srgb[4097];
	for (int i = 0; i < 256; i++) {
		float c = (float)i / 255.0f;
		to_linear[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
	}
	for (int i = 0; i <= 4096; i++) {
		float c = (float)i / 4096.0f;
		c = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
		to_srgb[i] = (unsigned char)(c * 255.0f + 0.5f);
	}
	for (size_t i = 0; i < pixels; i++, p += 4) {
		if (p[3] == 255)
			continue;
		float a = (float)p[3] / 255.0f;
		for (int c = 0; c < 3; c++)
			p[c] = to_srgb[(int)(to_linear[p[c]] * a * 4096.0f + 0.5f)];
	}
}

// Keeps a full, a half and a quarter size copy, so thin line art stays smooth when he's small
static bool make_textures(gs_texture_t **sizes, const unsigned char *pixels, uint32_t w, uint32_t h)
{
	uint8_t *smaller = NULL;
	bool ok = true;
	for (int size = 0; size < SIZES && w && h; size++) {
		const uint8_t *from = smaller ? smaller : pixels;
		obs_enter_graphics();
		sizes[size] = gs_texture_create(w, h, GS_RGBA, 1, &from, 0);
		obs_leave_graphics();
		ok = ok && sizes[size];

		const uint32_t nw = w / 2, nh = h / 2;
		uint8_t *to = bmalloc((size_t)nw * nh * 4 + 4);
		for (uint32_t y = 0; y < nh; y++) {
			const uint8_t *a = from + (size_t)y * 2 * w * 4, *b = a + (size_t)w * 4;
			uint8_t *o = to + (size_t)y * nw * 4;
			for (uint32_t x = 0; x < nw; x++, a += 8, b += 8, o += 4)
				for (int c = 0; c < 4; c++)
					o[c] = (uint8_t)((a[c] + a[c + 4] + b[c] + b[c + 4] + 2) / 4);
		}
		bfree(smaller);
		smaller = to;
		w = nw;
		h = nh;
	}
	bfree(smaller);
	return ok;
}

static float number(obs_data_t *data, const char *name, float normal)
{
	if (!obs_data_has_user_value(data, name))
		return normal;
	const float v = (float)obs_data_get_double(data, name);
	return v > 0.0f ? fminf(v, 60.0f) : 0.0f;
}

static void drop_pictures(gs_texture_t *pictures[PICTURES][SIZES])
{
	obs_enter_graphics();
	for (int i = 0; i < PICTURES; i++) {
		for (int size = 0; size < SIZES; size++) {
			gs_texture_destroy(pictures[i][size]);
			pictures[i][size] = NULL;
		}
	}
	obs_leave_graphics();
}

static void load_model(struct hoptuber *h)
{
	gs_texture_t *fresh[PICTURES][SIZES] = {0};
	uint32_t width = 0, height = 0;
	obs_data_t *model = NULL, *stored = NULL;
	const char *problem = NULL;

	const int64_t size = os_get_file_size(h->path);
	char *text = size > 0 && size <= BIGGEST_FILE ? os_quick_read_utf8_file(h->path) : NULL;
	if (text)
		model = obs_data_create_from_json(text);
	bfree(text);

	if (size <= 0)
		problem = "Can't find that file.";
	else if (!model || strcmp(obs_data_get_string(model, "format"), "pngtuber-model") != 0)
		problem = "That isn't a PNGTuber model.";
	else if (obs_data_get_int(model, "version") != 1 || strcmp(obs_data_get_string(model, "type"), "basic") != 0)
		problem = "This model needs a newer version of HopTuber.";
	else
		stored = obs_data_get_obj(model, "pictures");

	for (int i = 0; i < PICTURES && !problem; i++) {
		if (i == YELLING && !*obs_data_get_string(stored, picture_names[i]))
			break;
		size_t bytes = 0;
		int w = 0, ht = 0, channels = 0;
		unsigned char *png = from_base64(obs_data_get_string(stored, picture_names[i]), &bytes);
		unsigned char *pixels = png && bytes ? stbi_load_from_memory(png, (int)bytes, &w, &ht, &channels, 4) : NULL;
		bfree(png);
		if (!pixels) {
			problem = "One of the pictures in this model is missing or broken.";
			break;
		}
		if (i == 0) {
			width = (uint32_t)w;
			height = (uint32_t)ht;
		}
		if ((uint32_t)w != width || (uint32_t)ht != height) {
			problem = "The pictures in this model aren't all the same size.";
		} else {
			premultiply(pixels, (size_t)w * (size_t)ht);
			if (!make_textures(fresh[i], pixels, width, height))
				problem = "Your graphics card couldn't load this model.";
		}
		stbi_image_free(pixels);
	}

	if (problem) {
		drop_pictures(fresh);
		snprintf(h->message, sizeof(h->message), "%s", problem);
		blog(LOG_WARNING, "[HopTuber] %s (%s)", problem, h->path);
	} else {
		obs_data_t *motion = obs_data_get_obj(model, "motion");
		h->model_bounce = motion ? number(motion, "bounce", 1.0f) : 1.0f;
		h->model_breathing = motion ? number(motion, "breathing", 1.0f) : 1.0f;
		h->blink_min = fmaxf(0.5f, motion ? number(motion, "blinkMin", 2.5f) : 2.5f);
		h->blink_max = fmaxf(h->blink_min, motion ? number(motion, "blinkMax", 6.0f) : 6.0f);
		obs_data_release(motion);

		const char *name = obs_data_get_string(model, "name"), *creator = obs_data_get_string(model, "creator");
		const char *link = obs_data_get_string(model, "link");
		snprintf(h->message, sizeof(h->message), "%.80s%s%.80s%s%.160s", *name ? name : "Model",
			 *creator ? " by " : "", creator, *link ? "\n" : "", link);
	}

	// swap while nothing is drawing
	obs_enter_graphics();
	drop_pictures(h->pictures);
	memcpy(h->pictures, fresh, sizeof(fresh));
	h->width = problem ? 0 : width;
	h->height = problem ? 0 : height;
	obs_leave_graphics();

	obs_data_release(stored);
	obs_data_release(model);
}

// ---------- mic ----------

static void heard(void *data, obs_source_t *mic, const struct audio_data *audio, bool muted)
{
	struct hoptuber *h = data;
	float loudest = 0.0f;
	if (!muted) {
		for (size_t c = 0; c < MAX_AV_PLANES && audio->data[c]; c++) {
			const float *samples = (const float *)audio->data[c];
			for (uint32_t i = 0; i < audio->frames; i++)
				loudest = fmaxf(loudest, fabsf(samples[i]));
		}
		loudest *= obs_source_get_volume(mic); // so it matches the meter in the mixer
	}
	const float db = loudest > 0.0f ? 20.0f * log10f(loudest) : -100.0f;
	atomic_store(&h->level, (int)(fmaxf(db, -100.0f) * 100.0f));
	atomic_store(&h->heard_something, true);
}

static void drop_mic(struct hoptuber *h)
{
	obs_source_t *mic = obs_weak_source_get_source(h->mic);
	if (mic) {
		obs_source_remove_audio_capture_callback(mic, heard, h);
		obs_source_release(mic);
	}
	obs_weak_source_release(h->mic);
	h->mic = NULL;
	atomic_store(&h->level, -10000);
}

static bool is_a_mic(obs_source_t *source)
{
	const char *id = obs_source_get_unversioned_id(source);
	return id && (strcmp(id, "wasapi_input_capture") == 0 || strcmp(id, "coreaudio_input_capture") == 0 ||
		      strcmp(id, "pulse_input_capture") == 0);
}

static bool first_mic(void *data, obs_source_t *source)
{
	obs_source_t **found = data;
	if (!is_a_mic(source))
		return true;
	*found = obs_source_get_ref(source);
	return *found == NULL;
}

// Sources load in any order, so this keeps trying until the mic exists
static void find_mic(struct hoptuber *h)
{
	pthread_mutex_lock(&h->mic_lock);
	const bool have = h->mic && !obs_weak_source_expired(h->mic);
	char *name = bstrdup(h->mic_name);
	pthread_mutex_unlock(&h->mic_lock);

	obs_source_t *mic = NULL;
	if (!have && *name)
		mic = obs_get_source_by_name(name);
	else if (!have)
		obs_enum_sources(first_mic, &mic);

	if (mic) {
		pthread_mutex_lock(&h->mic_lock);
		if (strcmp(name, h->mic_name) == 0) { // still the one we want
			drop_mic(h);
			h->mic = obs_source_get_weak_source(mic);
			obs_source_add_audio_capture_callback(mic, heard, h);
		}
		pthread_mutex_unlock(&h->mic_lock);
		obs_source_release(mic);
	}
	bfree(name);
}

// ---------- OBS source ----------

static const char *get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "HopTuber";
}

static void defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "talk_at", -40.0);
	obs_data_set_default_double(settings, "yell_at", -12.0);
	obs_data_set_default_int(settings, "hold", 140);
	obs_data_set_default_int(settings, "bounce", 100);
	obs_data_set_default_int(settings, "breathing", 100);
}

static void update(void *data, obs_data_t *settings)
{
	struct hoptuber *h = data;
	const char *path = obs_data_get_string(settings, "model");
	const char *mic = obs_data_get_string(settings, "mic");

	h->talk_at = (float)obs_data_get_double(settings, "talk_at");
	h->yell_at = (float)obs_data_get_double(settings, "yell_at");
	h->dim = obs_data_get_bool(settings, "dim");
	h->hold = (float)obs_data_get_int(settings, "hold") / 1000.0f;
	h->bounce = (float)obs_data_get_int(settings, "bounce") / 100.0f;
	h->breathing = (float)obs_data_get_int(settings, "breathing") / 100.0f;

	if (!h->path || strcmp(h->path, path) != 0) {
		bfree(h->path);
		h->path = bstrdup(path);
		if (*path) {
			load_model(h);
		} else {
			drop_pictures(h->pictures);
			h->width = h->height = 0;
			snprintf(h->message, sizeof(h->message), "Pick a .pngtuber file to start.");
		}
		if (h->ready)
			obs_source_update_properties(h->source); // shows the new model's name
	}
	if (!h->mic_name || strcmp(h->mic_name, mic) != 0) {
		pthread_mutex_lock(&h->mic_lock);
		drop_mic(h);
		bfree(h->mic_name);
		h->mic_name = bstrdup(mic);
		h->mic_wait = 0.0f;
		pthread_mutex_unlock(&h->mic_lock);
	}
}

static void *create(obs_data_t *settings, obs_source_t *source)
{
	struct hoptuber *h = bzalloc(sizeof(*h));
	h->source = source;
	h->quiet_for = h->no_yell_for = 999.0f;
	h->brightness = 1.0f;
	h->until_blink = 2.0f;
	h->blink_min = 2.5f;
	h->blink_max = 6.0f;
	atomic_init(&h->level, -10000);
	pthread_mutex_init(&h->mic_lock, NULL);
	update(h, settings);
	h->ready = true;
	return h;
}

static void destroy(void *data)
{
	struct hoptuber *h = data;
	drop_mic(h);
	drop_pictures(h->pictures);
	pthread_mutex_destroy(&h->mic_lock);
	bfree(h->mic_name);
	bfree(h->path);
	bfree(h);
}

static void tick(void *data, float seconds)
{
	struct hoptuber *h = data;
	seconds = fminf(seconds, 0.05f);
	h->time += seconds;

	if (atomic_exchange(&h->open_again, false) && *h->path) {
		load_model(h);
		obs_source_update_properties(h->source);
	}

	h->mic_wait -= seconds;
	if (h->mic_wait <= 0.0f) {
		h->mic_wait = 1.0f;
		find_mic(h);
	}

	// an unplugged mic stops sending anything, so don't stay stuck on the last thing it heard
	h->mic_silent_for = atomic_exchange(&h->heard_something, false) ? 0.0f : h->mic_silent_for + seconds;
	const float db = h->mic_silent_for > 0.3f ? -100.0f : (float)atomic_load(&h->level) / 100.0f;
	h->quiet_for = db > h->talk_at ? 0.0f : h->quiet_for + seconds;
	h->talking = h->quiet_for <= h->hold;
	h->no_yell_for = db > h->yell_at ? 0.0f : h->no_yell_for + seconds;
	h->yelling = h->talking && h->no_yell_for <= h->hold;

	// waits a second before going dark, so it doesn't flicker between words
	const float bright = h->dim && h->quiet_for > 1.0f ? 0.3f : 1.0f;
	h->brightness += (bright - h->brightness) * (1.0f - expf(-(bright < 1.0f ? 4.0f : 14.0f) * seconds));
	if (fabsf(bright - h->brightness) < 0.002f)
		h->brightness = bright;

	if (h->blinking > 0.0f) {
		h->blinking -= seconds;
	} else if ((h->until_blink -= seconds) <= 0.0f) {
		h->blinking = 0.13f;
		h->until_blink = h->blink_min + (h->blink_max - h->blink_min) * ((float)rand() / (float)RAND_MAX);
	}

	// louder = higher hop
	const float loud = fminf(1.0f, fmaxf(0.0f, (db - h->talk_at) / 30.0f));
	const float goal = h->talking ? 0.4f + loud * 0.6f : 0.0f;
	h->push += (goal - h->push) * (1.0f - expf(-20.0f * seconds));
}

static uint32_t get_height(void *data)
{
	const struct hoptuber *h = data;
	return h->height ? (uint32_t)HEIGHT : 0;
}

static uint32_t get_width(void *data)
{
	const struct hoptuber *h = data;
	return h->height ? (uint32_t)(HEIGHT * (float)h->width / (float)h->height + 0.5f) : 0;
}

static void render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct hoptuber *h = data;
	const bool shut = h->blinking > 0.0f;
	gs_texture_t **sizes = h->pictures[shut ? (h->talking ? EYES_CLOSED_MOUTH_OPEN : EYES_CLOSED_MOUTH_CLOSED)
						 : (h->talking ? EYES_OPEN_MOUTH_OPEN : EYES_OPEN_MOUTH_CLOSED)];
	if (h->yelling && h->pictures[YELLING][0])
		sizes = h->pictures[YELLING];
	if (!sizes[0])
		return;

	// stretches up from the bottom edge, so there is never a gap underneath
	const float stretch = sinf(h->time / 1.1f) * 0.004f * h->model_breathing * h->breathing +
			      h->push * 0.022f * h->model_bounce * h->bounce;
	const float size = HEADROOM * HEIGHT / (float)h->height;
	const float sx = size * (1.0f - stretch / 2.0f), sy = size * (1.0f + stretch);

	const bool before = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(((float)get_width(h) - (float)h->width * sx) / 2.0f, HEIGHT - (float)h->height * sy, 0.0f);
	gs_matrix_scale3f(sx, sy, 1.0f);

	// the smallest copy that is still at least as big as he is on screen
	struct matrix4 where;
	gs_matrix_get(&where);
	const float scale = sqrtf(where.x.x * where.x.x + where.x.y * where.x.y);
	gs_texture_t *picture = sizes[0];
	if (scale <= 0.25f && sizes[2])
		picture = sizes[2];
	else if (scale <= 0.5f && sizes[1])
		picture = sizes[1];

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), picture);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "multiplier"), h->brightness);
	while (gs_effect_loop(effect, h->brightness < 1.0f ? "DrawMultiply" : "Draw"))
		gs_draw_sprite(picture, 0, h->width, h->height);

	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(before);
}

static bool add_to_list(void *data, obs_source_t *source)
{
	const char *name = obs_source_get_name(source);
	if (name && *name && (obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO))
		obs_property_list_add_string(data, name, name);
	return true;
}

static bool open_again(obs_properties_t *props, obs_property_t *button, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(button);
	struct hoptuber *h = data;
	if (h)
		atomic_store(&h->open_again, true); // tick does it, so it can't clash with a settings change
	return false;
}

static obs_properties_t *properties(void *data)
{
	struct hoptuber *h = data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_add_path(props, "model", "Model", OBS_PATH_FILE, "PNGTuber model (*.pngtuber)", NULL);
	obs_properties_add_text(props, "message", h ? h->message : "", OBS_TEXT_INFO);

	p = obs_properties_add_list(props, "mic", "Mic", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, "Find my mic for me", "");
	obs_enum_sources(add_to_list, p);

	p = obs_properties_add_float_slider(props, "talk_at", "Talk at", -60.0, 0.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	obs_property_set_long_description(p, "Louder than this opens the mouth. Same numbers as the audio mixer.");
	p = obs_properties_add_float_slider(props, "yell_at", "Yell at", -60.0, 0.0, 0.5);
	obs_property_float_set_suffix(p, " dB");
	obs_property_set_long_description(p, "Louder than this shows the yelling picture.");
	obs_property_set_visible(p, h && h->pictures[YELLING][0]); // only for models that have one
	p = obs_properties_add_int_slider(props, "hold", "Mouth stays open", 0, 1000, 10);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_int_slider(props, "bounce", "Bounce", 0, 300, 5);
	obs_property_int_set_suffix(p, "%");
	p = obs_properties_add_int_slider(props, "breathing", "Breathing", 0, 300, 5);
	obs_property_int_set_suffix(p, "%");

	obs_properties_add_bool(props, "dim", "Go darker when I'm quiet");

	obs_properties_add_button2(props, "open_again", "Open the model file again", open_again, h);
	obs_properties_add_text(props, "credits", "HopTuber " HOPTUBER_VERSION " by <a href=\"https://ko-fi.com/jozinblaze\">JozinBlaze</a>",
				OBS_TEXT_INFO);
	return props;
}

static struct obs_source_info hoptuber_info = {
	.id = "hoptuber",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB,
	.icon_type = OBS_ICON_TYPE_IMAGE,
	.get_name = get_name,
	.create = create,
	.destroy = destroy,
	.update = update,
	.get_defaults = defaults,
	.get_properties = properties,
	.get_width = get_width,
	.get_height = get_height,
	.video_tick = tick,
	.video_render = render,
};

bool obs_module_load(void)
{
	obs_register_source(&hoptuber_info);
	blog(LOG_INFO, "[HopTuber] version " HOPTUBER_VERSION " loaded");
	return true;
}
