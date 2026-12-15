/* Coal Enhance: frame analysis and automatic settings (plain C, no OBS types, so it can be unit-tested).
 *
 * ce_analyze() reads the small analysis image the filter renders (RGB = the camera picture sampled on a
 * coarse grid, A = how much each sampled pixel differs from its four neighbours, x8) and measures
 * brightness percentiles, clipping, grain, colour cast, saturation and motion.
 * ce_params_from() turns those measurements plus the user's sliders into the numbers the shader uses.
 * Rules: correct only what the measurements show; every correction is bounded; a picture that is already
 * good is left almost alone. */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CE_MAX_PIXELS (128 * 72)

enum ce_mode { CE_MODE_AUTO = 0, CE_MODE_NATURAL = 1, CE_MODE_LOW_LIGHT = 2, CE_MODE_PERFORMANCE = 3 };

struct ce_stats {
	bool valid;
	float p1, p10, p50, p80, p90, p99; /* luma percentiles, 0..1 (gamma) */
	float clip_hi, clip_lo;            /* fraction of pixels blown out / crushed */
	float noise;                       /* grain sigma, 0..1 (gamma); -1 = could not measure */
	float detail;                      /* 95th percentile of local contrast; -1 = unknown */
	float sat;                         /* mean saturation (max-min) */
	float neutral_frac;                /* share of pixels that are credible greys */
	float wb_r, wb_b;                  /* gains that would make those greys neutral (linear light) */
	float motion;                      /* mean luma change since the last analysis */
};

struct ce_settings {
	float strength, denoise, sharpen, light, color;
	bool automatic, temporal, white_balance;
	int mode;
};

struct ce_params {
	float denoise_mix, sigma_r, temporal_w, t_lo, t_hi, tol;
	float tone_b, tone_k, black, contrast;
	float wb[3];
	float cas, cas_w, noise_gate, vib;
	float clarity, haze; /* local contrast amount; veil level to subtract (0..~0.12) */
};

static inline float ce_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline float ce_sstep(float a, float b, float x)
{
	float t = ce_clampf((x - a) / (b - a), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

static inline float ce_hist_pct(const uint32_t *hist, uint32_t total, float pct)
{
	const float want = pct * (float)total;
	uint32_t run = 0;
	for (int i = 0; i < 256; i++) {
		run += hist[i];
		if ((float)run >= want)
			return (float)i;
	}
	return 255.0f;
}

/* Settings that change nothing (used until the first measurement arrives, and for bypass). */
static inline void ce_params_identity(struct ce_params *p)
{
	memset(p, 0, sizeof(*p));
	p->sigma_r = 0.02f;
	p->t_lo = 0.012f;
	p->t_hi = 0.035f;
	p->tol = 0.01f;
	p->tone_b = 0.5f;
	p->wb[0] = p->wb[1] = p->wb[2] = 1.0f;
	p->noise_gate = 0.006f;
}

/* rgba: w*h pixels, R,G,B,A bytes, `linesize` bytes per row. prev_y/out_y: w*h luma bytes (prev_y may be NULL). */
static inline void ce_analyze(const uint8_t *rgba, uint32_t linesize, int w, int h, const uint8_t *prev_y, uint8_t *out_y,
			      struct ce_stats *st)
{
	static float lin[256];
	static bool lin_ready = false;
	if (!lin_ready) {
		for (int i = 0; i < 256; i++)
			lin[i] = powf((float)i / 255.0f, 2.2f);
		lin_ready = true;
	}

	uint32_t hy[256] = {0}, hr[256] = {0};
	uint32_t n = 0, nvalid = 0, nhi = 0, nlo = 0, nneu = 0;
	double sat_sum = 0.0, motion_sum = 0.0, lr = 0.0, lg = 0.0, lb = 0.0;

	memset(st, 0, sizeof(*st));
	if (w <= 0 || h <= 0 || w * h > CE_MAX_PIXELS)
		return;

	for (int y = 0; y < h; y++) {
		const uint8_t *row = rgba + (size_t)y * linesize;
		for (int x = 0; x < w; x++, n++) {
			const int r = row[x * 4], g = row[x * 4 + 1], b = row[x * 4 + 2], a = row[x * 4 + 3];
			const int yv = (int)(0.2126f * (float)r + 0.7152f * (float)g + 0.0722f * (float)b + 0.5f);
			const int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
			const int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
			hy[yv > 255 ? 255 : yv]++;
			if (yv >= 250 || mx >= 253)
				nhi++;
			if (yv <= 4)
				nlo++;
			if (yv > 8 && yv < 245) {
				hr[a]++;
				nvalid++;
			}
			sat_sum += (double)(mx - mn);
			if (yv >= 50 && yv <= 235 && (mx - mn) < 30) {
				lr += lin[r];
				lg += lin[g];
				lb += lin[b];
				nneu++;
			}
			if (prev_y)
				motion_sum += (double)abs(yv - (int)prev_y[n]);
			if (out_y)
				out_y[n] = (uint8_t)(yv > 255 ? 255 : yv);
		}
	}

	st->p1 = ce_hist_pct(hy, n, 0.01f) / 255.0f;
	st->p10 = ce_hist_pct(hy, n, 0.10f) / 255.0f;
	st->p50 = ce_hist_pct(hy, n, 0.50f) / 255.0f;
	st->p80 = ce_hist_pct(hy, n, 0.80f) / 255.0f;
	st->p90 = ce_hist_pct(hy, n, 0.90f) / 255.0f;
	st->p99 = ce_hist_pct(hy, n, 0.99f) / 255.0f;
	st->clip_hi = (float)nhi / (float)n;
	st->clip_lo = (float)nlo / (float)n;
	if ((float)nvalid > 0.10f * (float)n) {
		/* 30th percentile of the residual: robust to edges and texture. For Gaussian grain the 30th
		 * percentile of |x| is 0.385 sigma; the centre-minus-4-neighbours residual has 1.118 sigma. */
		st->noise = ce_hist_pct(hr, nvalid, 0.30f) / 255.0f / 8.0f / (0.385f * 1.118f);
		st->detail = ce_hist_pct(hr, nvalid, 0.95f) / 255.0f / 8.0f;
	} else {
		st->noise = -1.0f;
		st->detail = -1.0f;
	}
	st->sat = (float)(sat_sum / (double)n / 255.0);
	st->neutral_frac = (float)nneu / (float)n;
	if (nneu > 0 && lr > 1e-6 && lb > 1e-6) {
		st->wb_r = (float)(lg / lr);
		st->wb_b = (float)(lg / lb);
	} else {
		st->wb_r = st->wb_b = 1.0f;
	}
	st->motion = prev_y ? (float)(motion_sum / (double)n / 255.0) : 0.0f;
	st->valid = true;
}

static inline void ce_params_from(const struct ce_stats *st, const struct ce_settings *s, struct ce_params *p)
{
	ce_params_identity(p);

	if (!s->automatic) {
		/* Manual: the sliders mean what they say, nothing adapts. */
		const float d = s->denoise * s->strength, li = s->light * s->strength;
		p->denoise_mix = ce_clampf(d * 1.5f, 0.0f, 1.0f);
		p->sigma_r = 0.035f + 0.07f * d;
		p->temporal_w = s->temporal ? 0.5f : 0.0f;
		p->t_lo = 0.02f;
		p->t_hi = 0.06f;
		p->tol = 0.01f;
		p->tone_b = 0.5f + 0.12f * ce_clampf(li, 0.0f, 1.5f);
		p->contrast = ce_clampf(0.22f * li, 0.0f, 0.3f);
		p->cas = ce_clampf(s->sharpen * s->strength * 1.25f, 0.0f, 1.0f);
		p->noise_gate = 0.006f;
		p->vib = s->color * s->strength * 0.45f;
		p->clarity = ce_clampf(s->sharpen * s->strength * 1.1f, 0.0f, 0.8f);
	} else {
		const float m = s->mode == CE_MODE_NATURAL ? 0.7f : (s->mode == CE_MODE_LOW_LIGHT ? 1.25f : 1.0f);
		const float k = s->strength * m;
		const float udn = s->denoise / 0.45f, ush = s->sharpen / 0.40f, uli = s->light / 0.35f, uco = s->color / 0.35f;
		const float sg = (st->valid && st->noise >= 0.0f) ? st->noise : 0.006f;
		const float p80 = st->valid ? ce_clampf(st->p80, 0.02f, 0.98f) : 0.56f;
		const float p50 = st->valid ? ce_clampf(st->p50, 0.02f, 0.9f) : 0.4f;
		const float p99 = st->valid ? st->p99 : 1.0f;
		const float target = 0.56f;
		float b = 0.5f;

		/* Exposure. Bright things already in the frame mean the dark is a look (RGB room), not
		 * under-exposure, so leave it. A frame with nothing bright gets a bounded lift with a soft
		 * shoulder: f(x) = x / (k (1 - x) + 1), which never clips. */
		float head = 1.0f - ce_sstep(0.60f, 0.92f, p99);
		if (s->mode == CE_MODE_LOW_LIGHT && head < 0.5f)
			head = 0.5f;
		float bmax = (s->mode == CE_MODE_LOW_LIGHT ? 0.72f : 0.66f) + 0.09f * (1.0f - ce_sstep(0.45f, 0.75f, p99)) -
			     0.04f * ce_sstep(0.02f, 0.05f, sg);
		if (p80 < target && head > 0.0f) {
			const float want = p80 + (target - p80) * ce_clampf(0.7f * uli * k, 0.0f, 1.0f) * head;
			b = ce_clampf(1.0f / (2.0f + (p80 / want - 1.0f) / (1.0f - p80)), 0.5f, bmax);
		} else if (st->valid && st->clip_hi > 0.05f && st->p50 > 0.6f) {
			b = 0.5f - 0.04f * ce_clampf(uli * k, 0.0f, 1.0f);
		}
		p->tone_b = b;

		{
			/* Grain as it will look after the tone curve (lifting shadows lifts grain too). */
			const float kk = 1.0f / b - 2.0f;
			const float den = kk * (1.0f - p50) + 1.0f;
			const float se = sg * (kk + 1.0f) / (den * den);

			p->denoise_mix = ce_clampf(ce_sstep(0.002f, 0.010f, se) * udn * k, 0.0f, 1.0f);
			p->sigma_r = ce_clampf(2.5f * sg, 0.010f, 0.10f);
			if (s->temporal) {
				const float lim = udn * k < 1.0f ? udn * k : 1.0f;
				p->temporal_w = ce_clampf((0.30f + 0.42f * ce_sstep(0.004f, 0.018f, se)) *
								  ce_sstep(0.002f, 0.006f, se) * lim,
							  0.0f, 0.8f);
			}
			p->t_lo = 2.0f * sg > 0.012f ? 2.0f * sg : 0.012f;
			p->t_hi = 4.5f * sg > 0.035f ? 4.5f * sg : 0.035f;
			p->tol = 1.5f * sg + 0.004f;
			/* Punchy default: full-strength sharpening and local contrast on a clean picture, both
			 * backing off as grain rises so noise is never what gets enhanced. Natural mode (m = 0.7)
			 * scales all of it down. */
			p->cas = ce_clampf(1.0f * ush * k, 0.0f, 1.0f) * (1.0f - 0.6f * ce_sstep(0.015f, 0.04f, se));
			p->noise_gate = sg > 0.003f ? sg : 0.003f;
			p->clarity = ce_clampf(0.45f * ush * k, 0.0f, 0.8f) * (1.0f - 0.7f * ce_sstep(0.012f, 0.035f, se));
		}

		/* Veil removal: a webcam picture whose darkest parts sit well above black looks washed out.
		 * Subtract most of that floor (about the 5th percentile) and stretch back. Dark looks (floor
		 * near zero) are left alone because there is nothing to subtract. */
		if (st->valid) {
			const float p5 = 0.5f * (st->p1 + st->p10);
			p->haze = ce_clampf(0.6f * p5 * ce_clampf(uli * k, 0.0f, 1.2f), 0.0f, 0.12f);
		}
		if (st->valid && st->p1 > 0.05f && p->haze <= 0.0f)
			p->black = ce_clampf(st->p1 - 0.03f, 0.0f, 0.10f) * ce_clampf(uli * k, 0.0f, 1.0f);
		p->contrast = ce_clampf(0.22f * uli * k, 0.0f, 0.30f);

		/* White balance: only from credible greys, only small casts (a big cast is room lighting). */
		if (s->white_balance && st->valid && st->neutral_frac >= 0.06f) {
			const float dr = fabsf(st->wb_r - 1.0f), db = fabsf(st->wb_b - 1.0f);
			const float dev = dr > db ? dr : db;
			const float a = 0.6f * ce_sstep(0.06f, 0.25f, st->neutral_frac) * (k < 1.0f ? k : 1.0f) *
					(1.0f - ce_sstep(0.10f, 0.18f, dev));
			const float gr = 1.0f + (ce_clampf(st->wb_r, 0.88f, 1.14f) - 1.0f) * a;
			const float gb = 1.0f + (ce_clampf(st->wb_b, 0.88f, 1.14f) - 1.0f) * a;
			const float nrm = 0.2126f * gr + 0.7152f + 0.0722f * gb;
			p->wb[0] = gr / nrm;
			p->wb[1] = 1.0f / nrm;
			p->wb[2] = gb / nrm;
		}

		p->vib = 0.28f * uco * k * (1.0f - ce_sstep(0.16f, 0.36f, st->valid ? st->sat : 0.2f));
	}

	p->tone_k = 1.0f / p->tone_b - 2.0f;
	/* Contrast-adaptive sharpening weight (after AMD FidelityFX CAS, MIT licence): negative lobe. */
	p->cas_w = -(0.125f + 0.075f * p->cas) * ce_clampf(p->cas * 4.0f, 0.0f, 1.0f);
}

/* Smooth one measurement into the running one (keeps the amounts steady from frame to frame). */
static inline void ce_stats_blend(struct ce_stats *run, const struct ce_stats *now, float a)
{
#define CE_MIX(field) run->field += (now->field - run->field) * a
	const bool noise_ok = now->noise >= 0.0f && run->noise >= 0.0f;
	CE_MIX(p1);
	CE_MIX(p10);
	CE_MIX(p50);
	CE_MIX(p80);
	CE_MIX(p90);
	CE_MIX(p99);
	CE_MIX(clip_hi);
	CE_MIX(clip_lo);
	CE_MIX(sat);
	CE_MIX(neutral_frac);
	CE_MIX(wb_r);
	CE_MIX(wb_b);
	run->motion = now->motion;
	if (noise_ok) {
		CE_MIX(noise);
		CE_MIX(detail);
	} else {
		run->noise = now->noise;
		run->detail = now->detail;
	}
#undef CE_MIX
}

/* Ease the live numbers toward the target so the picture never pops (alpha = 1 - exp(-dt / tau)). */
static inline void ce_params_ease(struct ce_params *live, const struct ce_params *target, float alpha)
{
	float *a = (float *)live;
	const float *b = (const float *)target;
	const size_t n = sizeof(struct ce_params) / sizeof(float);
	for (size_t i = 0; i < n; i++)
		a[i] += (b[i] - a[i]) * alpha;
}
