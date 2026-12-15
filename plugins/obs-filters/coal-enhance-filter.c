/* Coal Enhance: webcam clean-up that runs on every PC (NVIDIA, AMD, Intel; no AI model, no extra installs,
 * nothing leaves the PC).
 *
 * Adaptive engine (coal_enhance.effect), three small GPU passes per frame:
 *   capture  - the camera picture is drawn into a texture once.
 *   Denoise  - 3x3 edge-preserving blur, then a motion-aware blend with the previous cleaned frame.
 *   Finish   - contrast-adaptive sharpen, white balance, exposure curve, contrast, vibrance.
 * A few times a second a 96x54 sample grid of the input (and of the output) is read back and measured on the
 * CPU (coal-enhance-math.h). Those measurements choose the amounts, eased over time so the picture never pops.
 * The full-size picture never leaves the GPU.
 *
 * Light engine (coal_enhance_basic.effect): the original single pass with fixed amounts. Used for
 * "Performance" mode, for sources that are not plain 8-bit SDR, and if the adaptive effect fails to load.
 *
 * Reversible: switching the filter off, or "bypass", shows the untouched camera. Nothing in the camera
 * itself is changed. Coaly reads the measurements through the "coal_enhance_stats" procedure. */

#include <obs-module.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/dstr.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>

#include "coal-enhance-math.h"

#define ANA_W 96
#define ANA_H 54
#define ANA_EVERY 8 /* frames between measurements */
#define ANA_WAIT 2  /* frames between asking the GPU for the grid and reading it (avoids a stall) */

struct coal_enhance {
	obs_source_t *context;

	/* adaptive engine */
	gs_effect_t *effect;
	gs_eparam_t *p_image, *p_history, *p_texel, *p_denoise_mix, *p_inv_2sr2, *p_temporal_w, *p_t_lo, *p_t_hi, *p_tol;
	gs_eparam_t *p_cas_w, *p_noise_gate, *p_wb, *p_black, *p_tone_k, *p_contrast, *p_vib, *p_clarity, *p_haze;
	gs_texrender_t *in, *hist[2], *final, *ana;
	gs_stagesurf_t *stage;
	gs_texrender_t *shown; /* what to draw this frame (final, or in when bypassed) */
	int cur;
	bool history_valid;
	bool processed;
	uint32_t cx, cy;
	uint64_t frame_no;
	float dt;

	/* measurement */
	bool stage_pending, stage_is_output, next_is_output;
	uint64_t stage_frame;
	uint8_t prev_y[ANA_W * ANA_H];
	bool have_prev_y;
	struct ce_stats st_in, st_out;
	struct ce_params target, live;

	/* GPU timing, only while Coaly asks for it */
	gs_timer_t *timer;
	gs_timer_range_t *range;
	bool timer_pending;
	uint64_t timer_frame;
	int measure_left;
	double gpu_ms_sum, gpu_ms_max;
	int gpu_samples;

	/* light engine */
	gs_effect_t *basic;
	gs_eparam_t *b_denoise, *b_sharpen, *b_light, *b_color, *b_texel;

	/* settings */
	struct ce_settings set;
	bool bypass;

	/* shared with the UI thread (coal_enhance_stats) */
	pthread_mutex_t mutex;
	struct ce_stats pub_in, pub_out;
	struct ce_params pub_live;
	uint32_t pub_cx, pub_cy;
	int pub_engine; /* 0 = not running yet, 1 = adaptive, 2 = light */
	uint64_t pub_frames;
	double pub_gpu_avg, pub_gpu_max;
	int pub_gpu_samples;
};

static const char *enhance_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("CoalEnhanceFilter");
}

static void retarget(struct coal_enhance *f)
{
	ce_params_from(&f->st_in, &f->set, &f->target);
}

static void enhance_update(void *data, obs_data_t *s)
{
	struct coal_enhance *f = data;
	const char *mode = obs_data_get_string(s, "mode");
	const bool was_temporal = f->set.temporal;

	f->set.strength = (float)obs_data_get_double(s, "strength");
	f->set.denoise = (float)obs_data_get_double(s, "denoise");
	f->set.sharpen = (float)obs_data_get_double(s, "sharpen");
	f->set.light = (float)obs_data_get_double(s, "light");
	f->set.color = (float)obs_data_get_double(s, "color");
	f->set.automatic = obs_data_get_bool(s, "auto");
	f->set.temporal = obs_data_get_bool(s, "temporal");
	f->set.white_balance = obs_data_get_bool(s, "white_balance");
	f->set.mode = CE_MODE_AUTO;
	if (mode && strcmp(mode, "natural") == 0)
		f->set.mode = CE_MODE_NATURAL;
	else if (mode && strcmp(mode, "low_light") == 0)
		f->set.mode = CE_MODE_LOW_LIGHT;
	else if (mode && strcmp(mode, "performance") == 0)
		f->set.mode = CE_MODE_PERFORMANCE;
	f->bypass = obs_data_get_bool(s, "bypass");

	if (was_temporal != f->set.temporal)
		f->history_valid = false;
	retarget(f);
}

static void enhance_destroy(void *data)
{
	struct coal_enhance *f = data;

	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_effect_destroy(f->basic);
	gs_texrender_destroy(f->in);
	gs_texrender_destroy(f->hist[0]);
	gs_texrender_destroy(f->hist[1]);
	gs_texrender_destroy(f->final);
	gs_texrender_destroy(f->ana);
	gs_stagesurface_destroy(f->stage);
	if (f->timer)
		gs_timer_destroy(f->timer);
	if (f->range)
		gs_timer_range_destroy(f->range);
	obs_leave_graphics();

	pthread_mutex_destroy(&f->mutex);
	bfree(f);
}

/* ---- what Coaly reads: one JSON string, whole numbers only (values x10000) so the locale can't change it ---- */
static int e4(float v)
{
	return (int)(v * 10000.0f + (v >= 0.0f ? 0.5f : -0.5f));
}

static void stats_json(struct dstr *out, const char *key, const struct ce_stats *st)
{
	dstr_catf(out,
		  "\"%s\":{\"valid\":%s,\"p1\":%d,\"p10\":%d,\"p50\":%d,\"p80\":%d,\"p90\":%d,\"p99\":%d,\"clip_hi\":%d,"
		  "\"clip_lo\":%d,\"noise\":%d,\"detail\":%d,\"sat\":%d,\"neutral_frac\":%d,\"wb_r\":%d,\"wb_b\":%d,"
		  "\"motion\":%d}",
		  key, st->valid ? "true" : "false", e4(st->p1), e4(st->p10), e4(st->p50), e4(st->p80), e4(st->p90),
		  e4(st->p99), e4(st->clip_hi), e4(st->clip_lo), e4(st->noise), e4(st->detail), e4(st->sat),
		  e4(st->neutral_frac), e4(st->wb_r), e4(st->wb_b), e4(st->motion));
}

static void proc_stats(void *data, calldata_t *cd)
{
	struct coal_enhance *f = data;
	struct dstr j = {0};

	pthread_mutex_lock(&f->mutex);
	dstr_catf(&j, "{\"engine\":%d,\"width\":%u,\"height\":%u,\"frames\":%llu,\"gpu_samples\":%d,\"gpu_avg_us\":%d,\"gpu_max_us\":%d,",
		  f->pub_engine, f->pub_cx, f->pub_cy, (unsigned long long)f->pub_frames, f->pub_gpu_samples,
		  (int)(f->pub_gpu_avg * 1000.0), (int)(f->pub_gpu_max * 1000.0));
	stats_json(&j, "in", &f->pub_in);
	dstr_cat(&j, ",");
	stats_json(&j, "out", &f->pub_out);
	dstr_catf(&j,
		  ",\"applied\":{\"denoise_mix\":%d,\"temporal_w\":%d,\"tone_b\":%d,\"black\":%d,\"contrast\":%d,\"wb_r\":%d,"
		  "\"wb_g\":%d,\"wb_b\":%d,\"sharpen\":%d,\"vibrance\":%d}}",
		  e4(f->pub_live.denoise_mix), e4(f->pub_live.temporal_w), e4(f->pub_live.tone_b), e4(f->pub_live.black),
		  e4(f->pub_live.contrast), e4(f->pub_live.wb[0]), e4(f->pub_live.wb[1]), e4(f->pub_live.wb[2]),
		  e4(f->pub_live.cas), e4(f->pub_live.vib));
	pthread_mutex_unlock(&f->mutex);

	calldata_set_string(cd, "json", j.array ? j.array : "{}");
	dstr_free(&j);
}

/* Time the GPU work for the next `frames` processed frames (Coaly's verify step). */
static void proc_measure(void *data, calldata_t *cd)
{
	struct coal_enhance *f = data;
	long long frames = calldata_int(cd, "frames");
	if (frames < 1)
		frames = 1;
	if (frames > 120)
		frames = 120;

	pthread_mutex_lock(&f->mutex);
	f->measure_left = (int)frames;
	f->gpu_ms_sum = 0.0;
	f->gpu_ms_max = 0.0;
	f->gpu_samples = 0;
	f->pub_gpu_avg = 0.0;
	f->pub_gpu_max = 0.0;
	f->pub_gpu_samples = 0;
	pthread_mutex_unlock(&f->mutex);
}

static void *enhance_create(obs_data_t *settings, obs_source_t *context)
{
	struct coal_enhance *f = bzalloc(sizeof(*f));
	char *path = obs_module_file("coal_enhance.effect");
	char *basic_path = obs_module_file("coal_enhance_basic.effect");
	f->context = context;
	pthread_mutex_init(&f->mutex, NULL);
	ce_params_identity(&f->target);
	ce_params_identity(&f->live);

	obs_enter_graphics();
	f->effect = gs_effect_create_from_file(path, NULL);
	if (f->effect) {
		f->p_image = gs_effect_get_param_by_name(f->effect, "image");
		f->p_history = gs_effect_get_param_by_name(f->effect, "history");
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
		f->p_denoise_mix = gs_effect_get_param_by_name(f->effect, "denoise_mix");
		f->p_inv_2sr2 = gs_effect_get_param_by_name(f->effect, "inv_2sr2");
		f->p_temporal_w = gs_effect_get_param_by_name(f->effect, "temporal_w");
		f->p_t_lo = gs_effect_get_param_by_name(f->effect, "t_lo");
		f->p_t_hi = gs_effect_get_param_by_name(f->effect, "t_hi");
		f->p_tol = gs_effect_get_param_by_name(f->effect, "tol");
		f->p_cas_w = gs_effect_get_param_by_name(f->effect, "cas_w");
		f->p_noise_gate = gs_effect_get_param_by_name(f->effect, "noise_gate");
		f->p_wb = gs_effect_get_param_by_name(f->effect, "wb");
		f->p_black = gs_effect_get_param_by_name(f->effect, "black");
		f->p_tone_k = gs_effect_get_param_by_name(f->effect, "tone_k");
		f->p_contrast = gs_effect_get_param_by_name(f->effect, "contrast");
		f->p_clarity = gs_effect_get_param_by_name(f->effect, "clarity");
		f->p_haze = gs_effect_get_param_by_name(f->effect, "haze");
		f->p_vib = gs_effect_get_param_by_name(f->effect, "vib");
	} else {
		blog(LOG_WARNING, "[coal-enhance] adaptive effect failed to load; using the light engine");
	}
	f->basic = gs_effect_create_from_file(basic_path, NULL);
	if (f->basic) {
		f->b_denoise = gs_effect_get_param_by_name(f->basic, "denoise");
		f->b_sharpen = gs_effect_get_param_by_name(f->basic, "sharpen");
		f->b_light = gs_effect_get_param_by_name(f->basic, "light");
		f->b_color = gs_effect_get_param_by_name(f->basic, "color_boost");
		f->b_texel = gs_effect_get_param_by_name(f->basic, "texel");
	}
	f->in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->hist[0] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->hist[1] = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->final = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->ana = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->stage = gs_stagesurface_create(ANA_W, ANA_H, GS_RGBA);
	obs_leave_graphics();
	bfree(path);
	bfree(basic_path);

	if (!f->effect && !f->basic) {
		enhance_destroy(f);
		return NULL;
	}

	proc_handler_t *ph = obs_source_get_proc_handler(context);
	proc_handler_add(ph, "void coal_enhance_stats(out string json)", proc_stats, f);
	proc_handler_add(ph, "void coal_enhance_measure(in int frames)", proc_measure, f);

	enhance_update(f, settings);
	return f;
}

static void enhance_tick(void *data, float seconds)
{
	struct coal_enhance *f = data;
	f->processed = false;
	f->dt = seconds;
	/* A gap (source was hidden, app stalled): the old frame is no longer a fair guide. */
	if (seconds > 0.5f)
		f->history_valid = false;
}

/* ---- light engine: one pass, fixed amounts ---- */
static void render_basic(struct coal_enhance *f, obs_source_t *target, enum gs_color_space space)
{
	const uint32_t w = obs_source_get_width(target), h = obs_source_get_height(target);
	if (!f->basic || !w || !h || f->bypass) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	if (!obs_source_process_filter_begin_with_color_space(f->context, gs_get_format_from_space(space), space,
							      OBS_ALLOW_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);
	gs_effect_set_float(f->b_denoise, f->set.denoise * f->set.strength);
	gs_effect_set_float(f->b_sharpen, f->set.sharpen * f->set.strength);
	gs_effect_set_float(f->b_light, f->set.light * f->set.strength);
	gs_effect_set_float(f->b_color, f->set.color * f->set.strength);
	gs_effect_set_vec2(f->b_texel, &texel);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->basic, 0, 0);
	gs_blend_state_pop();

	pthread_mutex_lock(&f->mutex);
	f->pub_engine = 2;
	f->pub_cx = w;
	f->pub_cy = h;
	pthread_mutex_unlock(&f->mutex);
}

/* ---- adaptive engine ---- */
static bool run_pass(gs_texrender_t *dst, gs_effect_t *effect, const char *tech, gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_texrender_reset(dst);
	if (!gs_texrender_begin(dst, cx, cy))
		return false;

	struct vec4 zero;
	vec4_zero(&zero);
	gs_clear(GS_CLEAR_COLOR, &zero, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	while (gs_effect_loop(effect, tech))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_texrender_end(dst);
	return true;
}

/* Draw the finished picture into whatever OBS is rendering to (same approach as the GPU delay filter). */
static void draw_shown(struct coal_enhance *f)
{
	gs_texture_t *tex = f->shown ? gs_texrender_get_texture(f->shown) : NULL;
	if (!tex)
		return;

	const char *tech = "Draw";
	float multiplier = 1.0f;
	if (gs_get_color_space() == GS_CS_709_SCRGB) {
		tech = "DrawMultiply";
		multiplier = obs_get_video_sdr_white_level() / 80.0f;
	}

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "multiplier"), multiplier);
	while (gs_effect_loop(effect, tech))
		gs_draw_sprite(tex, 0, f->cx, f->cy);
	gs_enable_framebuffer_srgb(previous);
}

static void read_measurement(struct coal_enhance *f)
{
	uint8_t *ptr = NULL;
	uint32_t linesize = 0;
	if (!gs_stagesurface_map(f->stage, &ptr, &linesize))
		return;

	if (f->stage_is_output) {
		ce_analyze(ptr, linesize, ANA_W, ANA_H, NULL, NULL, &f->st_out);
	} else {
		struct ce_stats now;
		uint8_t y[ANA_W * ANA_H];
		ce_analyze(ptr, linesize, ANA_W, ANA_H, f->have_prev_y ? f->prev_y : NULL, y, &now);
		memcpy(f->prev_y, y, sizeof(y));
		f->have_prev_y = true;

		if (now.valid) {
			/* A cut or a big lighting change: start again instead of blending old with new. */
			const bool jump = f->st_in.valid &&
					  (fabsf(now.p50 - f->st_in.p50) > 0.15f || now.motion > 0.12f);
			if (!f->st_in.valid || jump) {
				f->st_in = now;
				if (jump)
					f->history_valid = false;
			} else {
				/* Smooth the measurements (about one second) so the amounts stay steady. */
				ce_stats_blend(&f->st_in, &now, 0.35f);
			}
			retarget(f);
		}
	}
	gs_stagesurface_unmap(f->stage);

	pthread_mutex_lock(&f->mutex);
	f->pub_in = f->st_in;
	f->pub_out = f->st_out;
	pthread_mutex_unlock(&f->mutex);
}

static void enhance_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct coal_enhance *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);
	obs_source_t *parent = obs_filter_get_parent(f->context);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const enum gs_color_space preferred[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(preferred), preferred);
	if (space == GS_CS_709_EXTENDED) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	if (!f->effect || space != GS_CS_SRGB || f->set.mode == CE_MODE_PERFORMANCE) {
		render_basic(f, target, space);
		return;
	}

	if (f->processed) {
		draw_shown(f);
		return;
	}

	const uint32_t cx = obs_source_get_base_width(target), cy = obs_source_get_base_height(target);
	if (!cx || !cy) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	if (cx != f->cx || cy != f->cy) {
		f->cx = cx;
		f->cy = cy;
		f->history_valid = false;
		f->stage_pending = false;
		f->have_prev_y = false;
	}

	/* 1. The camera picture, once, into a texture. */
	bool captured = false;
	gs_texrender_reset(f->in);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	if (gs_texrender_begin_with_color_space(f->in, cx, cy, GS_CS_SRGB)) {
		const uint32_t flags = obs_source_get_output_flags(target);
		const bool custom_draw = (flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
		const bool async = (flags & OBS_SOURCE_ASYNC) != 0;
		struct vec4 zero;
		vec4_zero(&zero);
		gs_clear(GS_CLEAR_COLOR, &zero, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		if (target == parent && !custom_draw && !async)
			obs_source_default_render(target);
		else
			obs_source_video_render(target);
		gs_texrender_end(f->in);
		captured = true;
	}
	gs_blend_state_pop();

	gs_texture_t *in_tex = captured ? gs_texrender_get_texture(f->in) : NULL;
	if (!in_tex) {
		f->shown = NULL;
		if (!captured)
			obs_source_skip_video_filter(f->context);
		return;
	}

	f->frame_no++;
	f->processed = true;
	f->shown = f->in;

	/* Ease the live amounts toward what the last measurement asked for. */
	{
		float alpha = 1.0f - expf(-f->dt / 0.6f);
		if (alpha < 0.0f)
			alpha = 0.0f;
		if (alpha > 1.0f)
			alpha = 1.0f;
		if (f->bypass)
			ce_params_identity(&f->live);
		else
			ce_params_ease(&f->live, &f->target, alpha);
	}

	const bool previous_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)cx, 1.0f / (float)cy);

	/* GPU timing only while Coaly is checking performance. */
	bool timing = false;
	if (f->measure_left > 0 && !f->timer_pending && !f->bypass) {
		if (!f->timer)
			f->timer = gs_timer_create();
		if (!f->range)
			f->range = gs_timer_range_create();
		if (f->timer && f->range) {
			gs_timer_range_begin(f->range);
			gs_timer_begin(f->timer);
			timing = true;
		} else {
			f->measure_left = 0;
		}
	}

	if (!f->bypass) {
		const int cur = f->cur, prev = 1 - f->cur;
		gs_texture_t *hist_tex = f->history_valid ? gs_texrender_get_texture(f->hist[prev]) : NULL;
		const bool use_history = hist_tex != NULL;

		/* 2. Denoise (spatial + temporal) into hist[cur]. */
		gs_effect_set_texture(f->p_image, in_tex);
		gs_effect_set_texture(f->p_history, use_history ? hist_tex : in_tex);
		gs_effect_set_vec2(f->p_texel, &texel);
		gs_effect_set_float(f->p_denoise_mix, f->live.denoise_mix);
		gs_effect_set_float(f->p_inv_2sr2, 1.0f / (2.0f * f->live.sigma_r * f->live.sigma_r));
		gs_effect_set_float(f->p_temporal_w, use_history ? f->live.temporal_w : 0.0f);
		gs_effect_set_float(f->p_t_lo, f->live.t_lo);
		gs_effect_set_float(f->p_t_hi, f->live.t_hi);
		gs_effect_set_float(f->p_tol, f->live.tol);
		if (run_pass(f->hist[cur], f->effect, "Denoise", in_tex, cx, cy)) {
			gs_texture_t *clean = gs_texrender_get_texture(f->hist[cur]);

			/* 3. Finish into final. */
			struct vec3 wb;
			vec3_set(&wb, f->live.wb[0], f->live.wb[1], f->live.wb[2]);
			gs_effect_set_texture(f->p_image, clean);
			gs_effect_set_texture(f->p_history, clean);
			gs_effect_set_vec2(f->p_texel, &texel);
			gs_effect_set_float(f->p_cas_w, -(0.125f + 0.075f * f->live.cas) * ce_clampf(f->live.cas * 4.0f, 0.0f, 1.0f));
			gs_effect_set_float(f->p_noise_gate, f->live.noise_gate > 0.002f ? f->live.noise_gate : 0.002f);
			gs_effect_set_vec3(f->p_wb, &wb);
			gs_effect_set_float(f->p_black, f->live.black);
			gs_effect_set_float(f->p_tone_k, 1.0f / ce_clampf(f->live.tone_b, 0.4f, 0.85f) - 2.0f);
			gs_effect_set_float(f->p_contrast, f->live.contrast);
			if (f->p_clarity)
				gs_effect_set_float(f->p_clarity, f->live.clarity);
			if (f->p_haze)
				gs_effect_set_float(f->p_haze, f->live.haze);
			gs_effect_set_float(f->p_vib, f->live.vib);
			if (clean && run_pass(f->final, f->effect, "Finish", clean, cx, cy)) {
				f->shown = f->final;
				f->history_valid = f->set.temporal;
				f->cur = prev;
			} else {
				f->history_valid = false;
			}
		} else {
			f->history_valid = false;
		}
	} else {
		f->history_valid = false;
	}

	if (timing) {
		gs_timer_end(f->timer);
		gs_timer_range_end(f->range);
		f->timer_pending = true;
		f->timer_frame = f->frame_no;
	} else if (f->timer_pending && f->frame_no - f->timer_frame >= 6) {
		uint64_t ticks = 0, freq = 0;
		bool disjoint = false;
		if (gs_timer_get_data(f->timer, &ticks) && gs_timer_range_get_data(f->range, &disjoint, &freq) && !disjoint &&
		    freq) {
			const double ms = (double)ticks * 1000.0 / (double)freq;
			f->gpu_ms_sum += ms;
			if (ms > f->gpu_ms_max)
				f->gpu_ms_max = ms;
			f->gpu_samples++;
		}
		f->timer_pending = false;
		if (f->measure_left > 0)
			f->measure_left--;
	}

	/* 4. Measure: ask for the sample grid now, read it a couple of frames later. */
	if (f->stage && f->stage_pending && f->frame_no - f->stage_frame >= ANA_WAIT) {
		f->stage_pending = false;
		read_measurement(f);
	} else if (f->stage && !f->stage_pending && f->frame_no % ANA_EVERY == 0) {
		const bool want_out = f->next_is_output && !f->bypass && f->shown == f->final && f->st_in.valid;
		gs_texture_t *src = want_out ? gs_texrender_get_texture(f->final) : in_tex;
		gs_effect_set_texture(f->p_image, src);
		gs_effect_set_texture(f->p_history, src);
		gs_effect_set_vec2(f->p_texel, &texel);
		if (src && run_pass(f->ana, f->effect, "Analyze", src, ANA_W, ANA_H)) {
			gs_texture_t *ana_tex = gs_texrender_get_texture(f->ana);
			if (ana_tex) {
				gs_stage_texture(f->stage, ana_tex);
				f->stage_pending = true;
				f->stage_is_output = want_out;
				f->stage_frame = f->frame_no;
			}
		}
		f->next_is_output = !want_out;
	}

	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous_srgb);

	pthread_mutex_lock(&f->mutex);
	f->pub_engine = 1;
	f->pub_cx = cx;
	f->pub_cy = cy;
	f->pub_frames = f->frame_no;
	f->pub_live = f->live;
	if (f->gpu_samples > 0) {
		f->pub_gpu_avg = f->gpu_ms_sum / (double)f->gpu_samples;
		f->pub_gpu_max = f->gpu_ms_max;
		f->pub_gpu_samples = f->gpu_samples;
	}
	pthread_mutex_unlock(&f->mutex);

	draw_shown(f);
}

static bool auto_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const bool automatic = obs_data_get_bool(settings, "auto");
	obs_property_set_visible(obs_properties_get(props, "mode"), automatic);
	obs_property_set_visible(obs_properties_get(props, "white_balance"), automatic);
	return true;
}

static obs_properties_t *enhance_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = obs_properties_add_bool(props, "auto", obs_module_text("CoalEnhance.Auto"));
	obs_property_set_modified_callback(p, auto_changed);
	p = obs_properties_add_list(props, "mode", obs_module_text("CoalEnhance.Mode"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, obs_module_text("CoalEnhance.Mode.Auto"), "auto");
	obs_property_list_add_string(p, obs_module_text("CoalEnhance.Mode.Natural"), "natural");
	obs_property_list_add_string(p, obs_module_text("CoalEnhance.Mode.LowLight"), "low_light");
	obs_property_list_add_string(p, obs_module_text("CoalEnhance.Mode.Performance"), "performance");
	obs_properties_add_float_slider(props, "strength", obs_module_text("CoalEnhance.Strength"), 0.0, 1.5, 0.05);
	obs_properties_add_float_slider(props, "denoise", obs_module_text("CoalEnhance.Denoise"), 0.0, 1.0, 0.01);
	obs_properties_add_bool(props, "temporal", obs_module_text("CoalEnhance.Temporal"));
	obs_properties_add_float_slider(props, "sharpen", obs_module_text("CoalEnhance.Sharpen"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "light", obs_module_text("CoalEnhance.Light"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "color", obs_module_text("CoalEnhance.Color"), 0.0, 1.0, 0.01);
	obs_properties_add_bool(props, "white_balance", obs_module_text("CoalEnhance.WhiteBalance"));
	obs_properties_add_bool(props, "bypass", obs_module_text("CoalEnhance.Bypass"));
	return props;
}

static void enhance_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, "auto", true);
	obs_data_set_default_string(s, "mode", "auto");
	obs_data_set_default_double(s, "strength", 1.0);
	obs_data_set_default_double(s, "denoise", 0.45);
	obs_data_set_default_bool(s, "temporal", true);
	obs_data_set_default_double(s, "sharpen", 0.40);
	obs_data_set_default_double(s, "light", 0.35);
	obs_data_set_default_double(s, "color", 0.35);
	obs_data_set_default_bool(s, "white_balance", true);
	obs_data_set_default_bool(s, "bypass", false);
}

static enum gs_color_space enhance_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);
	struct coal_enhance *f = data;
	const enum gs_color_space potential[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(f->context), OBS_COUNTOF(potential), potential);
}

struct obs_source_info coal_enhance_filter = {
	.id = "coal_enhance_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB,
	.get_name = enhance_name,
	.create = enhance_create,
	.destroy = enhance_destroy,
	.update = enhance_update,
	.video_tick = enhance_tick,
	.video_render = enhance_render,
	.get_properties = enhance_properties,
	.get_defaults = enhance_defaults,
	.video_get_color_space = enhance_color_space,
};
