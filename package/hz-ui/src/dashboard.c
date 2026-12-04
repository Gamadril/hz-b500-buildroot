/*
 * Instrument cluster (see dashboard.h), styled after the Tina HMI's BMW
 * cluster (there pre-rendered artwork, here drawn by LVGL so it scales):
 * silver bezels, black faces, white ticks and numbers, white needles on a
 * black hub, a red zone on the tachometer; coolant and fuel as partial dials
 * behind the big gauges. Around them a housing with a silver rim rising in
 * a smooth sweep from a long body (small dials) to a taller middle part (big
 * dials, the lamp row at its bottom). Each dial is one lv_scale (ticks, labels, needle).
 * Positions and sizes are fractions of the parent in dashboard_create().
 */
#include "dashboard.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define C_BG     lv_color_hex(0x030304)
#define C_RIM    lv_color_hex(0xe6e8ec)	/* housing rim: silver gradient */
#define C_RIM2   lv_color_hex(0x5c6068)
#define C_PANEL  lv_color_hex(0x1a1c21)	/* housing panel */
#define C_PANEL2 lv_color_hex(0x0c0d10)
#define C_SILVER lv_color_hex(0xe2e4e8)
#define C_STEEL  lv_color_hex(0x4c5058)
#define C_FACE   lv_color_hex(0x0b0b0c)
#define C_FACE2  lv_color_hex(0x1c1d20)
#define C_WHITE  lv_color_hex(0xf4f4f4)
#define C_DIM    lv_color_hex(0x8a8f98)
#define C_RED    lv_color_hex(0xe0202a)
#define C_GREEN  lv_color_hex(0x30e060)
#define C_GREEN0 lv_color_hex(0x123a1e)	/* lamps off: dim, as in Tina */
#define C_BLUE   lv_color_hex(0x2f8cff)
#define C_BLUE0  lv_color_hex(0x10284a)

typedef struct {
	lv_obj_t *scale, *needle;
	int min, max, needle_len, shown;	/* shown: the value the needle points at */
	bool reversed;				/* fuel: full at the start of the arc */
} gauge_t;

static gauge_t speed_gauge, rpm_gauge, fuel_gauge, temp_gauge;
static lv_obj_t *odo_value, *gear_value, *left_lamp, *right_lamp, *low_lamp, *high_lamp;
static lv_style_t red_ticks;

/* the built-in Montserrat closest to px (12..28 are enabled in lv_conf.h) */
static const lv_font_t *font_px(int px)
{
	static const lv_font_t *const f[] = {
		&lv_font_montserrat_12, &lv_font_montserrat_14, &lv_font_montserrat_16,
		&lv_font_montserrat_18, &lv_font_montserrat_20, &lv_font_montserrat_22,
		&lv_font_montserrat_24, &lv_font_montserrat_26, &lv_font_montserrat_28 };
	int i = (px - 11) / 2;

	return f[i < 0 ? 0 : i > 8 ? 8 : i];
}

/* a plain object: no theme padding, scrolling or clicks */
static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = lv_obj_create(parent);

	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* a disc of radius r, vertical gradient top..bottom, optional border */
static lv_obj_t *disc(lv_obj_t *parent, int cx, int cy, int r, lv_color_t top, lv_color_t bottom,
		      lv_color_t border, int bw)
{
	lv_obj_t *o = plain(parent, cx - r, cy - r, 2 * r, 2 * r);

	lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(o, top, 0);
	lv_obj_set_style_bg_grad_color(o, bottom, 0);
	lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(o, border, 0);
	lv_obj_set_style_border_width(o, bw, 0);
	return o;
}

/* a centred label of width w around (cx, y) */
static lv_obj_t *text(lv_obj_t *parent, const char *t, int cx, int y, int w, const lv_font_t *font,
		      lv_color_t color)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_label_set_text(l, t);
	lv_obj_set_width(l, w);
	lv_obj_set_pos(l, cx - w / 2, y);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, color, 0);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	return l;
}

static void gauge_set(gauge_t *g, int v)
{
	if (!g->scale)
		return;
	v = v < g->min ? g->min : v > g->max ? g->max : v;
	if (g->reversed)
		v = g->max + g->min - v;
	if (v == g->shown)
		return;		/* a needle move redraws the whole scale */
	g->shown = v;
	lv_scale_set_line_needle_value(g->scale, g->needle, g->needle_len, v);
}

/*
 * A dial of radius r around (cx, cy): silver bezel, black face, ticks over
 * `sweep` degrees from `rotation` (clockwise, 0 = right), ticks+1 ticks,
 * every major_every-th long and labelled (labels: NULL = the values),
 * values from red_from (if > min) on in red. The needle is drawn over it.
 */
static void gauge_create(lv_obj_t *parent, gauge_t *g, int cx, int cy, int r, int min, int max,
			 int rotation, int sweep, int ticks, int major_every, const char *const *labels,
			 int red_from, const char *caption)
{
	int bezel = r / 18 + 2, sr = r - bezel - r / 40;
	lv_obj_t *s;

	g->min = min;
	g->max = max;
	disc(parent, cx, cy, r, C_SILVER, C_STEEL, lv_color_black(), 1);	/* bezel */
	disc(parent, cx, cy, r - bezel, C_FACE, C_FACE2, lv_color_black(), 2);	/* face */

	s = g->scale = lv_scale_create(parent);
	lv_obj_remove_style_all(s);
	lv_obj_set_pos(s, cx - sr, cy - sr);
	lv_obj_set_size(s, 2 * sr, 2 * sr);
	lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_scale_set_mode(s, LV_SCALE_MODE_ROUND_INNER);
	lv_scale_set_range(s, min, max);
	lv_scale_set_total_tick_count(s, ticks + 1);
	lv_scale_set_major_tick_every(s, major_every);
	lv_scale_set_angle_range(s, sweep);
	lv_scale_set_rotation(s, rotation);
	lv_scale_set_label_show(s, true);
	if (labels)
		lv_scale_set_text_src(s, (const char **)labels);
	lv_obj_set_style_arc_width(s, 0, LV_PART_MAIN);
	lv_obj_set_style_length(s, r / 7, LV_PART_INDICATOR);		/* major ticks */
	lv_obj_set_style_line_width(s, r > 100 ? 4 : 3, LV_PART_INDICATOR);
	lv_obj_set_style_line_color(s, C_WHITE, LV_PART_INDICATOR);
	lv_obj_set_style_length(s, r / 13, LV_PART_ITEMS);		/* minor ticks */
	lv_obj_set_style_line_width(s, 2, LV_PART_ITEMS);
	lv_obj_set_style_line_color(s, C_WHITE, LV_PART_ITEMS);
	/* label size: fewer, larger numbers (tachometer) or more, smaller ones */
	lv_obj_set_style_text_font(s, font_px(ticks / major_every > 9 ? r / 8 : r / 6), LV_PART_INDICATOR);
	lv_obj_set_style_text_color(s, C_WHITE, LV_PART_INDICATOR);
	if (red_from > min) {
		lv_scale_section_t *sec = lv_scale_add_section(s);

		lv_scale_section_set_range(sec, red_from, max);
		lv_scale_section_set_style(sec, LV_PART_INDICATOR, &red_ticks);
		lv_scale_section_set_style(sec, LV_PART_ITEMS, &red_ticks);
	}
	if (caption)
		text(parent, caption, cx, cy - r * 45 / 100, r, font_px(r / 10), C_WHITE);

	g->needle = lv_line_create(s);
	g->needle_len = sr - r / 10;
	lv_obj_set_style_line_color(g->needle, C_WHITE, 0);
	lv_obj_set_style_line_width(g->needle, r > 100 ? 6 : 4, 0);
	lv_obj_set_style_line_rounded(g->needle, true, 0);
	disc(parent, cx, cy, r / 8 + 3, lv_color_hex(0x3a3c40), lv_color_hex(0x101012), lv_color_black(), 2);	/* hub */
	disc(parent, cx, cy, r / 8 - 3, lv_color_hex(0x050505), lv_color_hex(0x1a1a1a), C_STEEL, 1);
	g->shown = min - 1;
	gauge_set(g, g->reversed ? max : min);
}

/* a rounded rectangle x1..x2, y1..y2 with a vertical gradient */
static void rrect(lv_obj_t *parent, int x1, int y1, int x2, int y2, int r, lv_color_t top, lv_color_t bottom)
{
	lv_obj_t *o = plain(parent, x1, y1, x2 - x1, y2 - y1);

	lv_obj_set_style_radius(o, r, 0);
	lv_obj_set_style_bg_color(o, top, 0);
	lv_obj_set_style_bg_grad_color(o, bottom, 0);
	lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

/*
 * The housing, computed once per pixel into a canvas: a long rounded body
 * (small dials) and a taller middle part (big dials) as signed distance
 * fields, joined by a smooth minimum, so the outline flows into a fillet
 * instead of a corner. Distance 0..-rim is the silver rim, below that the
 * panel; edges anti-aliased from the distance. LVGL itself has no free
 * shapes. body/mid: x1, y1, x2, y2; radii in pixels.
 */
static float sd_rbox(float px, float py, const int b[4], float r)
{
	float cx = (b[0] + b[2]) / 2.0f, cy = (b[1] + b[3]) / 2.0f;
	float qx = fabsf(px - cx) - ((b[2] - b[0]) / 2.0f - r), qy = fabsf(py - cy) - ((b[3] - b[1]) / 2.0f - r);
	float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, in = qx > qy ? qx : qy;

	return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static float smooth_min(float a, float b, float k)
{
	float h = k - fabsf(a - b);

	h = h > 0 ? h / k : 0;
	return (a < b ? a : b) - h * h * k / 4;
}

static uint32_t mix(lv_color_t top, lv_color_t bottom, float t, float a)
{
	uint32_t r = top.red + (bottom.red - top.red) * t, g = top.green + (bottom.green - top.green) * t;
	uint32_t b = top.blue + (bottom.blue - top.blue) * t;

	return (uint32_t)(a * 255) << 24 | r << 16 | g << 8 | b;
}

static void housing_free(lv_event_t *e)
{
	lv_draw_buf_destroy(lv_event_get_user_data(e));
}

static void housing(lv_obj_t *parent, const int body[4], float body_r, const int mid[4], float mid_r,
		    float blend, int rim)
{
	/* the smooth minimum bulges up to blend/4 beyond the boxes */
	int g = (int)(blend / 4) + 2;
	int x0 = (body[0] < mid[0] ? body[0] : mid[0]) - g, y0 = (body[1] < mid[1] ? body[1] : mid[1]) - g;
	int x1 = (body[2] > mid[2] ? body[2] : mid[2]) + g, y1 = (body[3] > mid[3] ? body[3] : mid[3]) + g;
	int w = x1 - x0, h = y1 - y0;
	lv_draw_buf_t *buf = lv_draw_buf_create(w, h, LV_COLOR_FORMAT_ARGB8888, 0);
	lv_obj_t *c;

	if (!buf)
		return;
	for (int y = 0; y < h; y++) {
		uint32_t *row = (uint32_t *)(buf->data + y * buf->header.stride);
		float t = (float)y / h;

		for (int x = 0; x < w; x++) {
			float px = x0 + x + 0.5f, py = y0 + y + 0.5f;
			float d = smooth_min(sd_rbox(px, py, body, body_r), sd_rbox(px, py, mid, mid_r), blend);
			float a = 0.5f - d, p = 0.5f - (d + rim);	/* coverage: outer edge, panel edge */

			a = a < 0 ? 0 : a > 1 ? 1 : a;
			p = p < 0 ? 0 : p > 1 ? 1 : p;
			if (a <= 0) {
				row[x] = 0;
			} else {
				uint32_t s = mix(C_RIM, C_RIM2, t, a), q = mix(C_PANEL, C_PANEL2, t, a);

				/* rim over panel by the panel edge coverage */
				row[x] = p <= 0 ? s : p >= 1 ? q :
					 mix(lv_color_hex(s & 0xffffff), lv_color_hex(q & 0xffffff), p, a);
			}
		}
	}
	c = lv_canvas_create(parent);
	lv_canvas_set_draw_buf(c, buf);
	lv_obj_set_pos(c, x0, y0);
	lv_obj_add_event_cb(c, housing_free, LV_EVENT_DELETE, buf);
}

/* a dark rounded box under a dial with a value in it */
static lv_obj_t *box_value(lv_obj_t *parent, int cx, int cy, int w, int h)
{
	lv_obj_t *b = plain(parent, cx - w / 2, cy - h / 2, w, h), *l;

	lv_obj_set_style_radius(b, h / 5, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x141518), 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(b, lv_color_hex(0x2c2e33), 0);
	lv_obj_set_style_border_width(b, 1, 0);
	l = lv_label_create(b);
	lv_label_set_text(l, "-");
	lv_obj_set_style_text_font(l, font_px(h * 7 / 10), 0);
	lv_obj_set_style_text_color(l, C_WHITE, 0);
	lv_obj_center(l);
	return l;
}

/* an indicator arrow (two chevrons), dim green when off */
static lv_obj_t *arrow(lv_obj_t *parent, bool left, int cx, int cy, int px)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_label_set_text(l, left ? LV_SYMBOL_LEFT LV_SYMBOL_LEFT : LV_SYMBOL_RIGHT LV_SYMBOL_RIGHT);
	lv_obj_set_style_text_font(l, font_px(px), 0);
	lv_obj_set_style_text_color(l, C_GREEN0, 0);
	lv_obj_update_layout(l);
	lv_obj_set_pos(l, cx - lv_obj_get_width(l) / 2, cy - lv_obj_get_height(l) / 2);
	return l;
}

/*
 * A headlamp symbol (a "D" with rays) of height h around (cx, cy), dim when
 * off; rays to the left when `left`. Returned: the container; lamp_set
 * recolours it.
 */
static lv_obj_t *beam(lv_obj_t *parent, bool left, int cx, int cy, int h, lv_color_t off)
{
	lv_obj_t *c = plain(parent, cx - h, cy - h / 2, 2 * h, h), *d;
	int dw = h * 7 / 10;

	d = plain(c, left ? h : 0, 0, dw, h);			/* the lamp body */
	lv_obj_set_style_radius(d, h / 2, 0);
	lv_obj_set_style_bg_color(d, off, 0);
	lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
	for (int i = 0; i < 4; i++) {				/* the beam: four rays */
		lv_obj_t *ray = plain(c, left ? h - dw * 9 / 10 - 2 : dw + 2, h / 10 + i * h * 23 / 100,
				      dw * 9 / 10, h / 9 > 2 ? h / 9 : 2);

		lv_obj_set_style_radius(ray, 2, 0);
		lv_obj_set_style_bg_color(ray, off, 0);
		lv_obj_set_style_bg_opa(ray, LV_OPA_COVER, 0);
	}
	return c;
}

static void lamp_set(lv_obj_t *o, bool is_label, lv_color_t color)
{
	if (!o)
		return;
	if (is_label) {
		if (!lv_color_eq(lv_obj_get_style_text_color(o, 0), color))
			lv_obj_set_style_text_color(o, color, 0);
		return;
	}
	if (lv_color_eq(lv_obj_get_style_bg_color(lv_obj_get_child(o, 0), 0), color))
		return;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		lv_obj_set_style_bg_color(lv_obj_get_child(o, i), color, 0);
}

/* the parent goes: forget its objects, the setters do nothing afterwards */
static void gone(lv_event_t *e)
{
	(void)e;
	speed_gauge.scale = rpm_gauge.scale = fuel_gauge.scale = temp_gauge.scale = NULL;
	odo_value = gear_value = left_lamp = right_lamp = low_lamp = high_lamp = NULL;
}

void dashboard_create(lv_obj_t *parent)
{
	static const char *const rpm_labels[] = { "0", "1", "2", "3", "4", "5", "6", "7", NULL };
	static const char *const fuel_labels[] = { "1", "1/2", "0", NULL };
	static bool styled;
	int w, h, big, small, cy, scy, sx, rx, tx, fx, ly, m, rim;

	if (!styled) {
		lv_style_init(&red_ticks);
		lv_style_set_line_color(&red_ticks, C_RED);
		lv_style_set_text_color(&red_ticks, C_WHITE);
		styled = true;
	}
	lv_obj_update_layout(parent);
	w = lv_obj_get_width(parent);
	h = lv_obj_get_height(parent);
	/* proportions (of the parent, from the Tina cluster at 1024x536): change
	 * these to rearrange */
	big = h * 25 / 100;		/* speedometer/tachometer radius */
	small = h * 145 / 1000;		/* coolant/fuel radius */
	cy = h * 46 / 100;		/* centre line of the big dials */
	scy = h * 59 / 100;		/* centre line of the small dials */
	sx = w * 354 / 1000;		/* speedometer */
	rx = w * 646 / 1000;		/* tachometer */
	tx = w * 205 / 1000;		/* coolant */
	fx = w * 795 / 1000;		/* fuel */
	ly = h * 77 / 100;		/* lamp row */
	m = h * 3 / 100;		/* housing margin around the dials */
	rim = h * 16 / 1000;		/* housing rim */

	lv_obj_add_event_cb(parent, gone, LV_EVENT_DELETE, NULL);
	lv_obj_set_style_bg_color(parent, C_BG, 0);
	lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);

	/* housing: a long body around the small dials, a taller middle part
	 * around the big ones down to the lamp row */
	{
		const int body[4] = { tx - small - m - rim, scy - small - m - rim,
				      fx + small + m + rim, scy + small + m + rim };
		const int mid[4] = { sx - big - m - rim, cy - big - m - rim,
				     rx + big + m + rim, ly + h * 6 / 100 + rim };

		housing(parent, body, (body[3] - body[1]) / 2.0f, mid, big + m + rim, h * 14 / 100.0f, rim);
	}

	/* small dials first: the big ones cover their inner side */
	gauge_create(parent, &temp_gauge, tx, scy, small, 40, 120, 180, 90, 8, 4, NULL, 110, NULL);
	fuel_gauge.reversed = true;
	gauge_create(parent, &fuel_gauge, fx, scy, small, 0, 100, 270, 90, 4, 2, fuel_labels, 85, NULL);
	text(parent, "C", tx, scy + small / 3, small, font_px(small / 6), C_DIM);
	text(parent, "FUEL", fx, scy + small / 3, small, font_px(small / 7), C_DIM);

	gauge_create(parent, &speed_gauge, sx, cy, big, 0, 220, 151, 238, 44, 4, NULL, 0, "km/h");
	gauge_create(parent, &rpm_gauge, rx, cy, big, 0, 7000, 151, 238, 28, 4, rpm_labels, 6000,
		     "1/min x 1000");
	odo_value = box_value(parent, sx, cy + big * 60 / 100, big, big / 4);	/* mileage */
	lv_obj_set_style_text_font(odo_value, font_px(big / 7), 0);	/* room for "999999 km" */
	gear_value = box_value(parent, rx, cy + big * 60 / 100, big / 2, big / 4);

	/* the lamp row at the bottom of the middle part */
	left_lamp = arrow(parent, true, w / 2 - h * 22 / 100, ly, h / 16);
	low_lamp = beam(parent, false, w / 2 - h * 7 / 100, ly, h / 20, C_GREEN0);
	high_lamp = beam(parent, false, w / 2 + h * 7 / 100, ly, h / 20, C_BLUE0);
	right_lamp = arrow(parent, false, w / 2 + h * 22 / 100, ly, h / 16);
}

void dashboard_set_speed(int kmh) { gauge_set(&speed_gauge, kmh); }

void dashboard_set_odometer(int km)
{
	char b[24];

	if (!odo_value)
		return;
	if (km < 0)
		snprintf(b, sizeof(b), "-");
	else
		snprintf(b, sizeof(b), "%d km", km);
	if (strcmp(lv_label_get_text(odo_value), b))
		lv_label_set_text(odo_value, b);
}

void dashboard_set_gear(int gear)
{
	char b[4];

	if (!gear_value)
		return;
	if (gear < 0)
		snprintf(b, sizeof(b), "-");
	else
		snprintf(b, sizeof(b), "%s", gear == 0 ? "N" : gear == 7 ? "R" : (char[2]){ (char)('0' + gear), 0 });
	if (strcmp(lv_label_get_text(gear_value), b))
		lv_label_set_text(gear_value, b);
}

void dashboard_set_rpm(int rpm) { gauge_set(&rpm_gauge, rpm); }
void dashboard_set_fuel(int percent) { gauge_set(&fuel_gauge, percent); }
void dashboard_set_temperature(int celsius) { gauge_set(&temp_gauge, celsius); }
void dashboard_set_left_indicator(bool on) { lamp_set(left_lamp, true, on ? C_GREEN : C_GREEN0); }
void dashboard_set_right_indicator(bool on) { lamp_set(right_lamp, true, on ? C_GREEN : C_GREEN0); }
void dashboard_set_highbeam(bool on) { lamp_set(high_lamp, false, on ? C_BLUE : C_BLUE0); }
void dashboard_set_lowbeam(bool on) { lamp_set(low_lamp, false, on ? C_GREEN : C_GREEN0); }
