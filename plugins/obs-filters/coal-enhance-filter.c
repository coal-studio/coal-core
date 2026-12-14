/* Coal Enhance: one-click webcam clean-up that runs on every PC (no AI, no extra installs).
 * One shader pass on the GPU:
 *   1. Denoise   - edge-preserving smoothing (a small bilateral blur) that removes sensor grain
 *                  without smearing edges.
 *   2. Sharpen   - unsharp mask with a halo limiter, so detail pops without white outlines.
 *   3. Light     - lifts shadows and adds a gentle S-curve, for cameras that look dark or flat.
 *   4. Color     - vibrance: boosts dull colors more than ones that are already strong (skin stays natural).
 * Works in sRGB (gamma) space so the sliders feel even. Skips HDR sources. */

#include <obs-module.h>
#include <util/platform.h>

struct coal_enhance {
	obs_source_t *context;
	gs_effect_t *effect;
	gs_eparam_t *p_denoise, *p_sharpen, *p_light, *p_color, *p_texel;
	float denoise, sharpen, light, color;
};

static const char *enhance_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("CoalEnhanceFilter");
}

static void enhance_update(void *data, obs_data_t *s)
{
	struct coal_enhance *f = data;
	const double strength = obs_data_get_double(s, "strength");
	f->denoise = (float)(obs_data_get_double(s, "denoise") * strength);
	f->sharpen = (float)(obs_data_get_double(s, "sharpen") * strength);
	f->light = (float)(obs_data_get_double(s, "light") * strength);
	f->color = (float)(obs_data_get_double(s, "color") * strength);
}

static void enhance_destroy(void *data)
{
	struct coal_enhance *f = data;
	if (f->effect) {
		obs_enter_graphics();
		gs_effect_destroy(f->effect);
		obs_leave_graphics();
	}
	bfree(f);
}

static void *enhance_create(obs_data_t *settings, obs_source_t *context)
{
	struct coal_enhance *f = bzalloc(sizeof(*f));
	char *path = obs_module_file("coal_enhance.effect");
	f->context = context;

	obs_enter_graphics();
	f->effect = gs_effect_create_from_file(path, NULL);
	if (f->effect) {
		f->p_denoise = gs_effect_get_param_by_name(f->effect, "denoise");
		f->p_sharpen = gs_effect_get_param_by_name(f->effect, "sharpen");
		f->p_light = gs_effect_get_param_by_name(f->effect, "light");
		f->p_color = gs_effect_get_param_by_name(f->effect, "color_boost");
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
	}
	obs_leave_graphics();
	bfree(path);

	if (!f->effect) {
		enhance_destroy(f);
		return NULL;
	}
	enhance_update(f, settings);
	return f;
}

static void enhance_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct coal_enhance *f = data;
	obs_source_t *target = obs_filter_get_target(f->context);

	const enum gs_color_space preferred[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(target, OBS_COUNTOF(preferred), preferred);
	if (space == GS_CS_709_EXTENDED) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	const uint32_t w = obs_source_get_width(target), h = obs_source_get_height(target);
	if (!w || !h) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!obs_source_process_filter_begin_with_color_space(f->context, gs_get_format_from_space(space), space,
							      OBS_ALLOW_DIRECT_RENDERING))
		return;

	struct vec2 texel;
	vec2_set(&texel, 1.0f / (float)w, 1.0f / (float)h);
	gs_effect_set_float(f->p_denoise, f->denoise);
	gs_effect_set_float(f->p_sharpen, f->sharpen);
	gs_effect_set_float(f->p_light, f->light);
	gs_effect_set_float(f->p_color, f->color);
	gs_effect_set_vec2(f->p_texel, &texel);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();
}

static obs_properties_t *enhance_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_float_slider(props, "strength", obs_module_text("CoalEnhance.Strength"), 0.0, 1.5, 0.05);
	obs_properties_add_float_slider(props, "denoise", obs_module_text("CoalEnhance.Denoise"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "sharpen", obs_module_text("CoalEnhance.Sharpen"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "light", obs_module_text("CoalEnhance.Light"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "color", obs_module_text("CoalEnhance.Color"), 0.0, 1.0, 0.01);
	return props;
}

static void enhance_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "strength", 1.0);
	obs_data_set_default_double(s, "denoise", 0.45);
	obs_data_set_default_double(s, "sharpen", 0.40);
	obs_data_set_default_double(s, "light", 0.35);
	obs_data_set_default_double(s, "color", 0.35);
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
	.video_render = enhance_render,
	.get_properties = enhance_properties,
	.get_defaults = enhance_defaults,
	.video_get_color_space = enhance_color_space,
};
