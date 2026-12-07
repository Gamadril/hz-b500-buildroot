/*
 * HZ-B500 head unit UI: the Tina HMI home layout (vehicle on the left, app
 * launcher on the right) with app tiles (colored square, white disc,
 * FontAwesome glyph). LVGL on /dev/fb0 (sun4i-drm fbdev emulation).
 * Fonts: Noto Sans (as the Tina UI) + FontAwesome 4, FreeType with hinting.
 * Helpers: ttf, fa, label, page, find_touch.
 */
#define _GNU_SOURCE
#include "lvgl.h"
#include "dashboard.h"
#include "src/libs/tjpgd/tjpgd.h"
#include "src/display/lv_display_private.h"	/* flush_cb, for the benchmark */

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <gst/gst.h>
#include <strings.h>
#include <sys/stat.h>
#include <linux/input.h>
#include <signal.h>
#include <stdarg.h>
#include <glob.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define SHARE "/usr/share/hz-ui/"
#define BL_PATH "/sys/class/backlight/backlight/brightness"
#define UI_CONF "/data/hz-ui.conf"		/* key=value: brightness, dimmed_brightness */
#define VEHICLE_STATE "/var/run/vehicle/state"	/* vehicled: name=value */
#define VEHICLE_NIGHT "/var/run/vehicle/night"	/* vehicled: 1 headlights on */
#define AB_CONF "/data/ab5301b"		/* VOLUME, SPEAKER, MUTE */
#define TEXT 0xf4f4f4
#define MUTED 0xb1b1b1
#define LINE 0x4e4e4e
#define SLIDE_MS 250

static volatile sig_atomic_t quit;
static lv_font_t *f_text, *f_title, *f_small, *f_tile, *f_back, *f_s22, *f_s17;
static lv_font_t *f_track, *f_play, *f_skip;	/* BT Music player */
static lv_font_t *f_play_s, *f_skip_s;		/* Music player (smaller keys) */
static lv_display_t *ui_disp;
static lv_indev_t *touch;
static char touch_path[64];
static lv_obj_t *home, *clock_lbl;

static void on_sig(int s)
{
	(void)s;
	quit = 1;
}

static uint32_t tick_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000u + ts.tv_nsec / 1000000u;
}

/* UTF-8 of a FontAwesome code point (all are in the BMP) */
static const char *fa(uint32_t cp)
{
	static char b[8][4];
	static int i;
	char *s = b[i++ & 7];

	s[0] = 0xe0 | cp >> 12;
	s[1] = 0x80 | (cp >> 6 & 0x3f);
	s[2] = 0x80 | (cp & 0x3f);
	s[3] = 0;
	return s;
}

static lv_obj_t *label(lv_obj_t *parent, const char *txt, lv_font_t *font, uint32_t col)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_label_set_text(l, txt);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
	return l;
}

static int run(const char *fmt, ...)
{
	char cmd[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(cmd, sizeof(cmd), fmt, ap);
	va_end(ap);
	return system(cmd);
}

static int read_int(const char *path, int def)
{
	FILE *f = fopen(path, "r");
	int v = def;

	if (f) {
		if (fscanf(f, "%d", &v) != 1)
			v = def;
		fclose(f);
	}
	return v;
}

/* "key=value" files: /data/hz-ui.conf, /var/run/vehicle/state, /data/vehicle */
static int file_get(const char *path, const char *key, int def)
{
	FILE *f = fopen(path, "r");
	char line[96];
	size_t n = strlen(key);
	int v = def;

	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, key, n) && line[n] == '=') {
			v = atoi(line + n + 1);
			break;
		}
	if (f)
		fclose(f);
	return v;
}

static void conf_set(const char *key, int value)
{
	char line[96], tmp[] = UI_CONF ".new";
	size_t n = strlen(key);
	FILE *in = fopen(UI_CONF, "r"), *out = fopen(tmp, "w");

	if (!out) {
		if (in)
			fclose(in);
		return;
	}
	while (in && fgets(line, sizeof(line), in))
		if (strncmp(line, key, n) || line[n] != '=')
			fputs(line, out);
	if (in)
		fclose(in);
	fprintf(out, "%s=%d\n", key, value);
	fclose(out);
	rename(tmp, UI_CONF);
	sync();
}

static lv_obj_t *screen(void)
{
	lv_obj_t *scr = lv_obj_create(NULL);

	lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
	return scr;
}

/* Tina header: title in the middle, 64 px high, line below */
static void header(lv_obj_t *scr, const char *title)
{
	lv_obj_t *l = lv_obj_create(scr);

	lv_obj_align(label(scr, title, f_title, TEXT), LV_ALIGN_TOP_MID, 0, 14);
	lv_obj_remove_style_all(l);
	lv_obj_set_size(l, 1024, 1);
	lv_obj_set_pos(l, 0, 63);
	lv_obj_set_style_bg_color(l, lv_color_hex(LINE), 0);
	lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
}

/* ------------------------------------------------------- sub pages */

static void back_cb(lv_event_t *e)
{
	(void)e;
	lv_screen_load_anim(home, LV_SCR_LOAD_ANIM_MOVE_RIGHT, SLIDE_MS, 0, true);
}

/* page with the Tina header and a back button */
static lv_obj_t *page(const char *title)
{
	lv_obj_t *scr = screen(), *back;

	header(scr, title);
	back = lv_button_create(scr);
	lv_obj_set_size(back, 72, 48);
	lv_obj_set_pos(back, 12, 8);
	lv_obj_set_style_bg_color(back, lv_color_hex(0x2a2a38), 0);
	lv_obj_set_style_radius(back, 14, 0);
	lv_obj_set_style_shadow_width(back, 0, 0);
	lv_obj_center(label(back, fa(0xF053), f_back, 0xffffff));	/* chevron-left */
	lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);
	return scr;
}

/* the apps come with the next steps (sound, Bluetooth, Android Auto, ...) */
static void open_app(lv_event_t *e)
{
	lv_obj_t *scr = page(lv_event_get_user_data(e));

	lv_obj_center(label(scr, "Not available yet", f_text, MUTED));
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}

/* ------------------------------------------------------ settings */
/*
 * Settings in the style of the HZ-B500 UI (Tina HMI): header
 * (home, category, "Settings"), a sidebar of grouped categories, the
 * selected one marked by a white bar, and a pane of rows.
 */
#define S_BG 0x000000
#define S_ACCENT 0xffffff
#define PANE_W 624

enum category { C_SOUND, C_BACKLIGHT, C_PICTURE, C_PHONES, C_WIFI, C_ABOUT, C_COUNT };
static const char *const cat_title[] = { "Sound", "Backlight control", "Picture", "Phones", "Wi-Fi", "System information" };
/* volume, sun, image, mobile, wifi, list */
static const uint32_t cat_icon[] = { 0xF028, 0xF185, 0xF03E, 0xF10B, 0xF1EB, 0xF03A };
static lv_obj_t *s_heading, *s_pane, *s_nav[C_COUNT];

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = lv_obj_create(parent);

	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	return o;
}

static void line(lv_obj_t *o)
{
	lv_obj_set_style_border_color(o, lv_color_hex(LINE), 0);
	lv_obj_set_style_border_width(o, 1, 0);
	lv_obj_set_style_border_side(o, LV_BORDER_SIDE_BOTTOM, 0);
}

static lv_obj_t *s_button(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = lv_button_create(parent);

	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_style_bg_color(o, lv_color_hex(S_BG), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(o, lv_color_hex(0x404040), LV_STATE_PRESSED);
	lv_obj_set_style_bg_color(o, lv_color_hex(0x373737), LV_STATE_CHECKED);
	lv_obj_set_style_border_color(o, lv_color_hex(S_ACCENT), LV_STATE_CHECKED);
	lv_obj_set_style_border_width(o, 4, LV_STATE_CHECKED);
	lv_obj_set_style_border_side(o, LV_BORDER_SIDE_LEFT, LV_STATE_CHECKED);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	return o;
}

static lv_obj_t *s_row(const char *name, int y, int h)
{
	lv_obj_t *o = box(s_pane, 0, y, PANE_W - 16, h);

	line(o);
	lv_obj_align(label(o, name, f_s22, TEXT), LV_ALIGN_LEFT_MID, 8, 0);
	return o;
}

/* a row with a grey value on the right */
static void value_row(const char *name, int index, const char *value)
{
	lv_obj_t *v = label(s_row(name, index * 66, 66), value, f_small, MUTED);

	lv_obj_set_width(v, 330);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -8, 0);
}

static void note(const char *text, int y)
{
	lv_obj_t *o = label(s_pane, text, f_s17, MUTED);

	lv_obj_set_pos(o, 0, y);
	lv_obj_set_width(o, PANE_W - 16);
	lv_obj_set_style_pad_hor(o, 8, 0);
	lv_label_set_long_mode(o, LV_LABEL_LONG_WRAP);
}

/* row with the value in white and a slider below it */
static void s_slider(const char *name, int y, int min, int max, int val,
		     lv_event_cb_t cb, const char *(*fmt)(int))
{
	lv_obj_t *r = s_row(name, y, 76), *v, *s;

	v = label(r, fmt(val), f_s22, S_ACCENT);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -8, 0);
	s = lv_slider_create(s_pane);
	lv_obj_set_pos(s, 28, y + 118);
	lv_obj_set_size(s, PANE_W - 16 - 56, 12);
	lv_slider_set_range(s, min, max);
	lv_slider_set_value(s, val, LV_ANIM_OFF);
	lv_obj_set_ext_click_area(s, 24);
	lv_obj_set_style_bg_color(s, lv_color_hex(LINE), LV_PART_MAIN);
	lv_obj_set_style_bg_color(s, lv_color_hex(S_ACCENT), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(s, lv_color_hex(TEXT), LV_PART_KNOB);
	lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, v);
	lv_obj_add_event_cb(s, cb, LV_EVENT_RELEASED, v);
}

/* ON/OFF button on the right of a row */
static void s_toggle(const char *name, int y, int on, lv_event_cb_t cb)
{
	lv_obj_t *b = s_button(s_row(name, y, 68), 0, 0, 82, 42), *t;

	lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
	lv_obj_align(b, LV_ALIGN_RIGHT_MID, -10, 0);
	t = label(b, on ? "ON" : "OFF", f_small, TEXT);
	lv_obj_center(t);
	if (on)
		lv_obj_add_state(b, LV_STATE_CHECKED);
	lv_obj_add_event_cb(b, cb, LV_EVENT_VALUE_CHANGED, t);
}

static int toggled(lv_event_t *e)
{
	int on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);

	lv_label_set_text(lv_event_get_user_data(e), on ? "ON" : "OFF");
	return on;
}

static const char *fmt_int(int v)
{
	static char b[8];

	snprintf(b, sizeof(b), "%d", v);
	return b;
}

static const char *fmt_bl(int v)
{
	static char b[8];

	snprintf(b, sizeof(b), "%d%%", (v * 100 + 127) / 255);
	return b;
}

/*
 * Sound: the AB5301B companion (ab5301b service); applied at once and
 * saved to its settings for the next boot.
 */
static struct { int volume, speaker, mute, fm, fm_freq; } ab;

static void ab_read(void)
{
	char l[512] = "", *s;
	FILE *p = popen("ab5301b status 2>/dev/null", "r");

	ab.volume = 18;
	ab.speaker = 1;
	ab.mute = 0;
	ab.fm = 0;
	ab.fm_freq = 8750;
	if (!p)
		return;
	if (fgets(l, sizeof(l), p)) {
		if ((s = strstr(l, "requested_volume=")))
			ab.volume = atoi(s + 17);
		if ((s = strstr(l, "requested_speaker=")))
			ab.speaker = !strncmp(s + 18, "on", 2);
		if ((s = strstr(l, "requested_mute=")))
			ab.mute = !strncmp(s + 15, "on", 2);
		if ((s = strstr(l, " fm=")))
			ab.fm = !strncmp(s + 4, "on", 2);
		if ((s = strstr(l, "fm_freq=")))
			ab.fm_freq = atoi(s + 8);
	}
	pclose(p);
}

static void ab_save(const char *key, int v)
{
	run("grep -q '^%s=' " AB_CONF " && sed -i 's/^%s=[0-9]*/%s=%d/' " AB_CONF
	    " || echo '%s=%d' >> " AB_CONF "; sync", key, key, key, v, key, v);
}

static void vol_cb(lv_event_t *e)
{
	int v = lv_slider_get_value(lv_event_get_target_obj(e));

	lv_label_set_text(lv_event_get_user_data(e), fmt_int(v));
	if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
		run("ab5301b volume %d >/dev/null 2>&1", v);
		ab_save("VOLUME", v);
	}
}

/*
 * Output, as a stock head unit "line out" menu (a dropdown): Speaker (line out
 * + built-in speaker), Line out (speaker off), Car Bluetooth (speaker on;
 * Android Auto runs with --no-audio and the AB5301B leaves Bluetooth to the
 * car once the phone's picture is up, so media and calls play through the
 * car; UI_CONF car_bt, from the next Android Auto start), FM transmitter
 * (the AB5301B's own, "ab5301b fm on", speaker off; frequency row below).
 * Line out always plays.
 */
enum { OUT_SPEAKER, OUT_LINE, OUT_FM, OUT_CAR_BT };	/* Car Bluetooth last: only with HZ_AA */

static int out_current(void)
{
#ifdef HZ_AA
	if (!ab.fm && file_get(UI_CONF, "car_bt", 0) == 1)
		return OUT_CAR_BT;
#endif
	return ab.fm ? OUT_FM : ab.speaker ? OUT_SPEAKER : OUT_LINE;
}

static void select_category(enum category c);

static void sound_reload(void *p)
{
	(void)p;
	select_category(C_SOUND);
}

static void out_cb(lv_event_t *e)
{
	int sel = lv_dropdown_get_selected(lv_event_get_target_obj(e));
	int spk = sel == OUT_SPEAKER || sel == OUT_CAR_BT, fm = sel == OUT_FM;

	run("ab5301b speaker %s >/dev/null 2>&1; ab5301b fm %s >/dev/null 2>&1",
	    spk ? "on" : "off", fm ? "on" : "off");
	ab_save("SPEAKER", spk);
	ab_save("FM", fm);
	conf_set("car_bt", sel == OUT_CAR_BT);
	if (fm != ab.fm)		/* the frequency row comes or goes */
		lv_async_call(sound_reload, NULL);
	ab.speaker = spk;
	ab.fm = fm;
}

static const char *fmt_mhz(int v)	/* 100 kHz steps */
{
	static char b[16];

	snprintf(b, sizeof(b), "%d.%d MHz", v / 10, v % 10);
	return b;
}

static void fm_freq_cb(lv_event_t *e)
{
	int v = lv_slider_get_value(lv_event_get_target_obj(e));

	lv_label_set_text(lv_event_get_user_data(e), fmt_mhz(v));
	if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
		run("ab5301b fm freq %d >/dev/null 2>&1", v * 10);
		ab_save("FM_FREQ", v * 10);
		ab.fm_freq = v * 10;
	}
}

static void s_output(int y)
{
	lv_obj_t *row = s_row("Output", y, 68), *dd = lv_dropdown_create(row), *list;

#ifdef HZ_AA
	lv_dropdown_set_options_static(dd, "Speaker\nLine out\nFM transmitter\nCar Bluetooth");
#else
	lv_dropdown_set_options_static(dd, "Speaker\nLine out\nFM transmitter");
#endif
	lv_dropdown_set_selected(dd, out_current());
	lv_obj_set_size(dd, 240, 46);
	lv_obj_align(dd, LV_ALIGN_RIGHT_MID, -10, 0);
	lv_obj_set_style_bg_color(dd, lv_color_hex(0x262626), 0);
	lv_obj_set_style_bg_color(dd, lv_color_hex(0x404040), LV_STATE_PRESSED);
	lv_obj_set_style_border_color(dd, lv_color_hex(LINE), 0);
	lv_obj_set_style_border_width(dd, 1, 0);
	lv_obj_set_style_radius(dd, 4, 0);
	lv_obj_set_style_text_color(dd, lv_color_hex(TEXT), 0);
	lv_obj_set_style_text_font(dd, f_small, 0);
	lv_obj_set_style_pad_ver(dd, 11, 0);
	lv_obj_set_style_text_font(dd, &lv_font_montserrat_18, LV_PART_INDICATOR);
	list = lv_dropdown_get_list(dd);
	lv_obj_set_style_bg_color(list, lv_color_hex(0x1c1c1c), 0);
	lv_obj_set_style_border_color(list, lv_color_hex(LINE), 0);
	lv_obj_set_style_text_color(list, lv_color_hex(TEXT), 0);
	lv_obj_set_style_text_font(list, f_small, 0);
	lv_obj_set_style_text_line_space(list, 22, 0);
	lv_obj_set_style_bg_color(list, lv_color_hex(0x404040), LV_PART_SELECTED | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(list, lv_color_hex(0x505050), LV_PART_SELECTED | LV_STATE_PRESSED);
	lv_obj_add_event_cb(dd, out_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void mute_cb(lv_event_t *e)
{
	int on = toggled(e);

	run("ab5301b mute %s >/dev/null 2>&1", on ? "on" : "off");
	ab_save("MUTE", on);
}

/*
 * Backlight (pwm-backlight 0..255), as in the Tina HMI: a normal and a dimmed
 * preset; headlights on (vehicled night) select the dimmed one on every page.
 * Without CAN data the last mode stays. A slider's value is shown while it
 * moves and 1 s after release, then the active preset returns.
 */
static int bl_day = 255, bl_dimmed = 64, bl_night;
static lv_timer_t *bl_preview;

static void bl_apply(void)
{
	run("echo %d > " BL_PATH, bl_night ? bl_dimmed : bl_day);
}

static void bl_preview_end(lv_timer_t *t)
{
	(void)t;
	bl_preview = NULL;
	bl_apply();
}

static void bl_preset(lv_event_t *e, int *preset, int night, const char *key)
{
	int v = lv_slider_get_value(lv_event_get_target_obj(e));

	lv_label_set_text(lv_event_get_user_data(e), fmt_bl(v));
	*preset = v;
	run("echo %d > " BL_PATH, v);
	if (bl_preview)
		lv_timer_delete(bl_preview);
	bl_preview = NULL;
	if (lv_event_get_code(e) != LV_EVENT_RELEASED)
		return;
	conf_set(key, v);
	if (bl_night != night) {
		bl_preview = lv_timer_create(bl_preview_end, 1000, NULL);
		lv_timer_set_repeat_count(bl_preview, 1);
	}
}

static void bl_cb(lv_event_t *e) { bl_preset(e, &bl_day, 0, "brightness"); }
static void bl_dim_cb(lv_event_t *e) { bl_preset(e, &bl_dimmed, 1, "dimmed_brightness"); }

#ifdef HZ_VEHICLE
/* follows /var/run/vehicle/night (written by vehicled on a change) */
static void night_tick(lv_timer_t *t)
{
	int night = read_int(VEHICLE_NIGHT, -1);

	(void)t;
	if (night >= 0 && night != bl_night) {
		bl_night = night;
		if (!bl_preview)
			bl_apply();
	}
}
#endif

/* one request on the ab5301b control socket, no helper process */
static int ab_request(const char *req, char *reply, size_t n)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/var/run/ab5301b.sock" };
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	size_t used = 0;

	*reply = 0;
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) ||
	    write(fd, req, strlen(req)) != (ssize_t)strlen(req)) {
		close(fd);
		return -1;
	}
	while (used < n - 1) {
		struct pollfd pf = { fd, POLLIN, 0 };
		ssize_t k;

		if (poll(&pf, 1, 1000) <= 0 || (k = read(fd, reply + used, n - 1 - used)) <= 0)
			break;
		used += k;
		reply[used] = 0;
		if (strchr(reply, '\n'))
			break;
	}
	close(fd);
	return strncmp(reply, "OK", 2) ? -1 : 0;
}

/* "40DE24B3F4BE" -> "40:DE:24:B3:F4:BE" */
static const char *fmt_addr(const char *a)
{
	static char b[24];
	size_t k = 0;

	for (int i = 0; a[i] && k < sizeof(b) - 2; i++) {
		if (i && !(i % 2))
			b[k++] = ':';
		b[k++] = a[i];
	}
	b[k] = 0;
	return b;
}

/* ------------------------------------------------ text editor */
/*
 * Full-screen text entry in the Tina HMI style (its Bluetooth name editor:
 * own keys, no LVGL keyboard): the Bluetooth name (letters, digits, - _ .)
 * and Wi-Fi passwords (also a symbol page and space). done() returns false
 * to keep editing (after putting the reason into ed_msg).
 */
enum { K_BS = 1, K_SHIFT, K_SYM, K_SPACE, K_CANCEL, K_SAVE, K_CHAR = 100 };
static lv_obj_t *ed, *ed_text, *ed_msg, *ed_keys[40];
static char ed_buf[64];
static int ed_max;
static bool ed_lower, ed_sym;
static bool (*ed_done)(const char *text);
static const char *const ed_rows[2][4] = {
	{ "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM_." },
	{ "1234567890", "!@#$%^&*()", "+=[]{};:'\"", ",.<>/?\\|~`" } };

static char ed_char(int i)
{
	char c = ed_rows[ed_sym][i / 10][i % 10];

	return ed_lower && c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static void ed_show(void)
{
	char t[sizeof(ed_buf) + 2];

	snprintf(t, sizeof(t), "%s_", ed_buf);
	lv_label_set_text(ed_text, t);
	for (int i = 0; i < 40; i++) {
		char s[2] = { ed_char(i), 0 };

		lv_label_set_text(ed_keys[i], s);
		if (*s)		/* the letter page's last row has 9 keys */
			lv_obj_remove_flag(lv_obj_get_parent(ed_keys[i]), LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(lv_obj_get_parent(ed_keys[i]), LV_OBJ_FLAG_HIDDEN);
	}
}

static void ed_key(lv_event_t *e)
{
	intptr_t k = (intptr_t)lv_event_get_user_data(e);
	size_t n = strlen(ed_buf);

	if (k == K_BS) {
		if (n)
			ed_buf[n - 1] = 0;
	} else if (k == K_SHIFT) {
		ed_lower = !ed_lower;
	} else if (k == K_SYM) {
		ed_sym = !ed_sym;
	} else if (k == K_CANCEL || k == K_SAVE) {
		if (k == K_SAVE && !ed_done(ed_buf))
			return;
		lv_obj_delete_async(ed);
		ed = NULL;
		return;
	} else if ((int)n < ed_max) {
		char c = k == K_SPACE ? ' ' : ed_char(k - K_CHAR);

		if (c) {
			ed_buf[n] = c;
			ed_buf[n + 1] = 0;
		}
	}
	ed_show();
}

static lv_obj_t *ed_button(const char *text, intptr_t key, int x, int y, int w)
{
	lv_obj_t *b = lv_button_create(ed), *l;

	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, 62);
	lv_obj_set_style_radius(b, 6, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x262626), 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x505050), LV_STATE_PRESSED);
	l = label(b, text, f_s22, TEXT);
	lv_obj_center(l);
	lv_obj_add_event_cb(b, ed_key, LV_EVENT_CLICKED, (void *)key);
	return l;
}

/* full: passwords (lower case first, symbols, space), else names */
static void text_edit(const char *title, const char *hint, const char *text, int max, bool full,
		      bool (*done)(const char *text))
{
	lv_obj_t *field;

	if (ed)
		return;
	snprintf(ed_buf, sizeof(ed_buf), "%s", text);
	ed_max = max < (int)sizeof(ed_buf) - 1 ? max : (int)sizeof(ed_buf) - 1;
	ed_lower = full;
	ed_sym = false;
	ed_done = done;
	ed = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(ed);
	lv_obj_set_size(ed, 1024, 600);
	lv_obj_set_style_bg_color(ed, lv_color_hex(S_BG), 0);
	lv_obj_set_style_bg_opa(ed, LV_OPA_COVER, 0);
	lv_obj_add_flag(ed, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(ed, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_pos(label(ed, title, f_small, MUTED), 24, 20);
	field = box(ed, 24, 56, 976, 56);
	line(field);
	ed_text = label(field, "", f_title, TEXT);
	lv_obj_align(ed_text, LV_ALIGN_LEFT_MID, 8, 0);
	ed_msg = label(ed, hint, f_s17, MUTED);
	lv_obj_set_pos(ed_msg, 24, 124);
	for (int i = 0; i < 40; i++)
		ed_keys[i] = ed_button("", K_CHAR + i, 12 + i % 10 * 101, 166 + i / 10 * 72, 95);
	if (full) {
		ed_button("aA", K_SHIFT, 12, 454, 120);
		ed_button("#+=", K_SYM, 138, 454, 120);
		ed_button("Space", K_SPACE, 264, 454, 240);
		ed_button("Delete", K_BS, 510, 454, 160);
		ed_button("Cancel", K_CANCEL, 676, 454, 160);
		ed_button("Save", K_SAVE, 842, 454, 170);
	} else {
		ed_button("aA", K_SHIFT, 12, 454, 196);
		ed_button("Delete", K_BS, 214, 454, 196);	/* FA4 has no backspace glyph */
		ed_button("Cancel", K_CANCEL, 416, 454, 290);
		ed_button("Save", K_SAVE, 712, 454, 300);
	}
	ed_show();
}

/* back to a settings category once the event that changed it is over */
static void select_category(enum category c);
static void reselect(void *p)
{
	if (s_pane && lv_obj_is_valid(s_pane))
		select_category((enum category)(uintptr_t)p);
}

/* "KEY=text" from a sh-style settings file */
static void conf_str(const char *path, const char *key, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	char l[160];
	size_t k = strlen(key);

	*out = 0;
	while (f && fgets(l, sizeof(l), f))
		if (!strncmp(l, key, k) && l[k] == '=') {
			l[strcspn(l, "\r\n")] = 0;
			snprintf(out, n, "%s", l + k + 1);
			break;
		}
	if (f)
		fclose(f);
}

/* the name the AB5301B reports (ab5301b status: bt_name=, the rest of the
 * line), else the configured BT_NAME */
static void bt_name_get(char *out, size_t n)
{
	char reply[512], *p;

	*out = 0;
	if (!ab_request("status\n", reply, sizeof(reply)) && (p = strstr(reply, "bt_name="))) {
		p += 8;
		p[strcspn(p, "\r\n")] = 0;
		snprintf(out, n, "%s", p);
	}
	if (!*out)
		conf_str(AB_CONF, "BT_NAME", out, n);
}

/* Bluetooth name: applied by ab5301b at once, BT_NAME for its next start */
static bool bt_name_done(const char *name)
{
	char req[40], reply[160];

	if (!*name) {
		lv_label_set_text(ed_msg, "The name must not be empty.");
		return false;
	}
	snprintf(req, sizeof(req), "name %s\n", name);
	if (ab_request(req, reply, sizeof(reply))) {
		lv_label_set_text(ed_msg, "The Bluetooth service did not accept the name.");
		return false;
	}
	/* only A-Z a-z 0-9 - _ . (editor keys): safe in sed and sh */
	run("grep -q '^BT_NAME=' " AB_CONF " && sed -i 's/^BT_NAME=.*/BT_NAME=%s/' " AB_CONF
	    " || echo 'BT_NAME=%s' >> " AB_CONF "; sync", name, name);
	lv_async_call(reselect, (void *)(uintptr_t)C_PHONES);
	return true;
}

static void bt_name_cb(lv_event_t *e)
{
	char name[40];

	(void)e;
	bt_name_get(name, sizeof(name));
	text_edit("Bluetooth name", "Up to 16 characters, no spaces. Phones see it when they search.",
		  name, 16, false, bt_name_done);
}

static char phone_addr[8][18];

static void forget_cb(lv_event_t *e)
{
	char req[48], reply[128];

	snprintf(req, sizeof(req), "bt forget %s\n", (char *)lv_event_get_user_data(e));
	ab_request(req, reply, sizeof(reply));
	select_category(C_PHONES);
}

/* the confirmed phones ("bt allowed": "OK ADDR name|ADDR name") */
static void phones_pane(void)
{
	char reply[512], *save, *item;
	int i = 0;

	char name[40];
	lv_obj_t *nr;

	if (ab_request("bt allowed\n", reply, sizeof(reply))) {
		note("The Bluetooth service is not running.", 0);
		return;
	}
	bt_name_get(name, sizeof(name));
	value_row("Bluetooth name", 0, *name ? name : "not reported yet");
	nr = lv_obj_get_child(s_pane, -1);	/* the row: tap to edit */
	lv_obj_add_flag(nr, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_bg_color(nr, lv_color_hex(0x404040), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(nr, LV_OPA_COVER, LV_STATE_PRESSED);
	lv_obj_add_event_cb(nr, bt_name_cb, LV_EVENT_CLICKED, NULL);
	reply[strcspn(reply, "\n")] = 0;
	for (item = strtok_r(reply + 3, "|", &save); item && i < 4; item = strtok_r(NULL, "|", &save), i++) {
		char *name = strchr(item, ' ');
		lv_obj_t *r, *b;

		if (name)
			*name++ = 0;
		snprintf(phone_addr[i], sizeof(phone_addr[i]), "%s", item);
		r = s_row(name && *name ? name : "Phone", (i + 1) * 66, 66);
		lv_obj_align(label(r, fmt_addr(item), f_small, MUTED), LV_ALIGN_RIGHT_MID, -120, 0);
		b = s_button(r, 0, 0, 100, 42);
		lv_obj_align(b, LV_ALIGN_RIGHT_MID, -10, 0);
		lv_obj_center(label(b, "Remove", f_s17, TEXT));
		lv_obj_add_event_cb(b, forget_cb, LV_EVENT_CLICKED, phone_addr[i]);
	}
	note(i ? "Tap the name to change it. Bluetooth is on while this page is open:\n"
		 "pair a new phone now and confirm it here within 30 s."
	       : "Tap the name to change it. No phone confirmed yet. Bluetooth is on\n"
		 "while this page is open: pair the phone now and confirm it here (30 s).",
	     (i + 1) * 66 + 16);
}
/* ------------------------------------------------ Wi-Fi */
/*
 * S45wifi-ap runs the SSV6006C as the access point for wireless Android Auto,
 * or ("client" in WIFI_MODE) as a station on a local network (wpa_supplicant
 * with WPA_CONF, udhcpc), e.g. for ADB from a PC in that network.
 */
#define WIFI_MODE "/data/wifi-mode"
#define WPA_CONF "/data/wpa_supplicant.conf"
#define WIFI_RESTART "/etc/init.d/S45wifi-ap restart >/dev/null 2>&1 &"

static lv_obj_t *wf_status, *wf_list;
static lv_timer_t *wf_timer;
static uint32_t wf_scan_until;	/* results are read each second until then */
static struct { char ssid[33]; int len, signal; bool secure; } wf_net[16];
static int wf_count, wf_pick;

static bool wifi_client(void)
{
	char m[16] = "";
	FILE *f = fopen(WIFI_MODE, "r");

	if (f) {
		if (!fgets(m, sizeof(m), f))
			*m = 0;
		fclose(f);
	}
	return !strncmp(m, "client", 6);
}

/* wpa_cli prints SSIDs escaped (\\, \", \xHH, ...); returns the length */
static int ssid_decode(const char *s, char *out, int max)
{
	int n = 0;

	while (*s && n < max) {
		if (s[0] == '\\' && s[1] == 'x' && isxdigit((unsigned char)s[2]) &&
		    isxdigit((unsigned char)s[3])) {
			char h[3] = { s[2], s[3], 0 };

			out[n++] = (char)strtol(h, NULL, 16);
			s += 4;
		} else if (s[0] == '\\' && s[1]) {
			char c = s[1];

			out[n++] = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c == 'e' ? 033 : c;
			s += 2;
		} else {
			out[n++] = *s++;
		}
	}
	out[n] = 0;
	return n;
}

/* networks from the last scan, strongest first, one entry per name */
static void wifi_read_scan(void)
{
	char l[256];
	FILE *p = popen("wpa_cli -i wlan0 scan_results 2>/dev/null", "r");

	wf_count = 0;
	while (p && fgets(l, sizeof(l), p)) {
		char *f[5], raw[33];
		int k, len, sig, i;

		l[strcspn(l, "\n")] = 0;
		f[0] = l;
		for (k = 1; k < 5 && (f[k] = strchr(f[k - 1], '\t')); k++)
			*f[k]++ = 0;
		if (k < 5 || strstr(f[3], "EAP") || strstr(f[3], "WEP"))
			continue;	/* header, enterprise or WEP networks */
		if (!(len = ssid_decode(f[4], raw, 32)))
			continue;	/* hidden */
		sig = atoi(f[2]);
		for (i = 0; i < wf_count; i++)
			if (wf_net[i].len == len && !memcmp(wf_net[i].ssid, raw, len))
				break;
		if (i == wf_count) {
			if (wf_count == 16)
				continue;
			wf_count++;
			memcpy(wf_net[i].ssid, raw, len + 1);
			wf_net[i].len = len;
			wf_net[i].signal = -1000;
		}
		if (sig > wf_net[i].signal) {
			wf_net[i].signal = sig;
			wf_net[i].secure = strstr(f[3], "WPA") || strstr(f[3], "RSN") || strstr(f[3], "SAE");
		}
	}
	if (p)
		pclose(p);
	for (int i = 1; i < wf_count; i++)	/* insertion sort by signal */
		for (int j = i; j > 0 && wf_net[j].signal > wf_net[j - 1].signal; j--) {
			typeof(wf_net[0]) t = wf_net[j];

			wf_net[j] = wf_net[j - 1];
			wf_net[j - 1] = t;
		}
}

/* WPA_CONF for the picked network: SSID as hex (any bytes), the passphrase
 * quoted (wpa_supplicant takes up to the last quote, so quotes inside work) */
static void wifi_connect(const char *pw)
{
	int fd = open(WPA_CONF ".new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	FILE *f = fd < 0 ? NULL : fdopen(fd, "w");

	if (!f) {
		if (fd >= 0)
			close(fd);
		return;
	}
	fprintf(f, "ctrl_interface=/var/run/wpa_supplicant\nnetwork={\n\tssid=");
	for (int i = 0; i < wf_net[wf_pick].len; i++)
		fprintf(f, "%02x", (unsigned char)wf_net[wf_pick].ssid[i]);
	if (*pw)
		fprintf(f, "\n\tpsk=\"%s\"\n}\n", pw);
	else
		fprintf(f, "\n\tkey_mgmt=NONE\n}\n");
	fclose(f);
	rename(WPA_CONF ".new", WPA_CONF);
	sync();
	run(WIFI_RESTART);
	if (wf_status)
		lv_label_set_text(wf_status, "Connecting ...");
}

static bool wifi_pw_done(const char *pw)
{
	size_t n = strlen(pw);

	if (n < 8 || n > 63) {
		lv_label_set_text(ed_msg, "A WPA password has 8 to 63 characters.");
		return false;
	}
	wifi_connect(pw);
	return true;
}

static void wifi_net_cb(lv_event_t *e)
{
	char title[64];

	wf_pick = (int)(uintptr_t)lv_event_get_user_data(e);
	if (!wf_net[wf_pick].secure) {
		wifi_connect("");
		return;
	}
	snprintf(title, sizeof(title), "Password for %s", wf_net[wf_pick].ssid);
	text_edit(title, "8 to 63 characters. aA: capitals, #+=: symbols.", "", 63, true, wifi_pw_done);
}

static void wifi_list(void)
{
	lv_obj_clean(wf_list);
	if (!wf_count)
		lv_obj_set_pos(label(wf_list, "No network found yet.", f_small, MUTED), 8, 14);
	for (int i = 0; i < wf_count && i < 4; i++) {
		lv_obj_t *b = s_button(wf_list, 0, i * 52, PANE_W - 16, 52), *l;

		line(b);
		l = label(b, wf_net[i].ssid, f_s22, TEXT);
		lv_obj_set_width(l, 480);
		lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
		if (wf_net[i].secure)
			lv_obj_align(label(b, fa(0xF023), f_back, MUTED), LV_ALIGN_RIGHT_MID, -12, 0);	/* lock */
		lv_obj_add_event_cb(b, wifi_net_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
	}
}

static void wifi_tick(lv_timer_t *t)
{
	char l[160], state[40] = "", ssid[100] = "", ip[40] = "", name[33], text[160];
	FILE *p;

	(void)t;
	if (!wf_status)
		return;
	p = popen("wpa_cli -i wlan0 status 2>/dev/null", "r");
	while (p && fgets(l, sizeof(l), p)) {
		l[strcspn(l, "\n")] = 0;
		if (!strncmp(l, "wpa_state=", 10))
			snprintf(state, sizeof(state), "%s", l + 10);
		else if (!strncmp(l, "ssid=", 5))
			snprintf(ssid, sizeof(ssid), "%s", l + 5);
		else if (!strncmp(l, "ip_address=", 11))
			snprintf(ip, sizeof(ip), "%s", l + 11);
	}
	if (p)
		pclose(p);
	ssid_decode(ssid, name, 32);
	if (!*state)
		snprintf(text, sizeof(text), "Starting ...");
	else if (!strcmp(state, "COMPLETED") && *ip)
		snprintf(text, sizeof(text), "%s, %s", name, ip);
	else if (!strcmp(state, "COMPLETED"))
		snprintf(text, sizeof(text), "%s, waiting for an address", name);
	else if (!strcmp(state, "DISCONNECTED") || !strcmp(state, "INACTIVE") || !strcmp(state, "SCANNING"))
		snprintf(text, sizeof(text), "Not connected");
	else
		snprintf(text, sizeof(text), "Connecting ...");
	if (strcmp(lv_label_get_text(wf_status), text))
		lv_label_set_text(wf_status, text);
	if (wf_scan_until) {
		int before = wf_count;

		if ((int32_t)(tick_ms() - wf_scan_until) >= 0)
			wf_scan_until = 0;
		wifi_read_scan();
		if (wf_count != before)
			wifi_list();	/* not every second: a row may be under a finger */
	}
}

static void wifi_scan(void)
{
	/* a 2.4 + 5 GHz scan takes ~6 s */
	run("wpa_cli -i wlan0 scan >/dev/null 2>&1");
	wf_scan_until = tick_ms() + 12000;
}

static void wifi_scan_cb(lv_event_t *e) { (void)e; wifi_scan(); }

static void wifi_gone(lv_event_t *e)
{
	(void)e;
	if (wf_timer)
		lv_timer_delete(wf_timer);
	wf_timer = NULL;
	wf_status = wf_list = NULL;
}

static void wifi_mode_cb(lv_event_t *e)
{
	FILE *f = fopen(WIFI_MODE ".new", "w");

	if (f) {
		fputs(toggled(e) ? "client\n" : "ap\n", f);
		fclose(f);
		rename(WIFI_MODE ".new", WIFI_MODE);
		sync();
	}
	run(WIFI_RESTART);
	lv_async_call(reselect, (void *)(uintptr_t)C_WIFI);
}

static void wifi_pane(void)
{
	bool client = wifi_client();
	lv_obj_t *r, *b;

	s_toggle("Connect to a local network", 0, client, wifi_mode_cb);
	if (!client) {
		char ssid[40], psk[80];

		conf_str("/etc/default/wifi-ap", "SSID", ssid, sizeof(ssid));
		value_row("Access point", 1, *ssid ? ssid : "HZ-B500");
		psk[0] = 0;
		{
			FILE *f = fopen("/data/wifi-ap.psk", "r");

			if (f) {
				if (!fgets(psk, sizeof(psk), f))
					*psk = 0;
				fclose(f);
			}
		}
		value_row("Password", 2, *psk ? psk : "set up at the next start");
		value_row("Address", 3, "192.168.43.1");
#ifdef HZ_AA
		note("Access point for wireless Android Auto. A PC that joins it\n"
		     "reaches ADB with: adb connect 192.168.43.1:5555\n"
		     "Switch on to join a local network instead (no wireless\n"
		     "Android Auto meanwhile).", 290);
#else
		note("A PC that joins this access point reaches ADB with:\n"
		     "adb connect 192.168.43.1:5555\n"
		     "Switch on to join a local network instead.", 290);
#endif
		return;
	}
	r = s_row("Status", 76, 66);
	wf_status = label(r, "", f_small, MUTED);
	lv_obj_set_width(wf_status, 400);
	lv_obj_set_style_text_align(wf_status, LV_TEXT_ALIGN_RIGHT, 0);
	lv_label_set_long_mode(wf_status, LV_LABEL_LONG_DOT);
	lv_obj_align(wf_status, LV_ALIGN_RIGHT_MID, -8, 0);
	lv_obj_add_event_cb(wf_status, wifi_gone, LV_EVENT_DELETE, NULL);
	r = s_row("Networks", 150, 62);
	b = s_button(r, 0, 0, 110, 42);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x262626), 0);
	lv_obj_set_style_radius(b, 6, 0);
	lv_obj_align(b, LV_ALIGN_RIGHT_MID, -10, 0);
	lv_obj_center(label(b, "Search", f_s17, TEXT));
	lv_obj_add_event_cb(b, wifi_scan_cb, LV_EVENT_CLICKED, NULL);
	wf_list = box(s_pane, 0, 216, PANE_W - 16, 4 * 52);
#ifdef HZ_AA
	note("ADB from a PC here: adb connect <address>:5555 (no login).\n"
	     "Wireless Android Auto needs the access point: switch off.", 438);
#else
	note("ADB from a PC here: adb connect <address>:5555 (no login).", 438);
#endif
	wifi_read_scan();
	wifi_list();
	wifi_scan();
	wf_timer = lv_timer_create(wifi_tick, 1000, NULL);
	wifi_tick(NULL);
}


/*
 * Picture (as Tina's Settings > Picture): brightness, contrast, hue and
 * saturation 0..100, 50 neutral, saved in UI_CONF (pic_bright, ...). One RGB
 * matrix for the TCON colour enhancement unit (kernel patch 0009, sysfs
 * "ceu"), so UI, video and Android Auto all follow: contrast around mid grey,
 * saturation and hue as the luma-preserving CSS saturate/hue-rotate matrices,
 * brightness as an offset of up to +-64 levels.
 */
static const char *const pic_key[] = { "pic_bright", "pic_contrast", "pic_hue", "pic_saturation" };
static const char *const pic_name[] = { "Brightness", "Contrast", "Hue", "Saturation" };
static int pic[4] = { 50, 50, 50, 50 };

static void pic_apply(void)
{
	static char path[128];
	double b = (pic[0] - 50) * 64 / 50.0, c = 1 + (pic[1] - 50) / 100.0;
	double a = (pic[2] - 50) * 3.6 * M_PI / 180, sa = pic[3] / 50.0, co = cos(a), si = sin(a);
	double h[3][3] = {
		{ .213 + co * .787 - si * .213, .715 - co * .715 - si * .715, .072 - co * .072 + si * .928 },
		{ .213 - co * .213 + si * .143, .715 + co * .285 + si * .140, .072 - co * .072 - si * .283 },
		{ .213 - co * .213 - si * .787, .715 - co * .715 + si * .715, .072 + co * .928 + si * .072 } };
	double sm[3][3] = {
		{ .213 + .787 * sa, .715 - .715 * sa, .072 - .072 * sa },
		{ .213 - .213 * sa, .715 + .285 * sa, .072 - .072 * sa },
		{ .213 - .213 * sa, .715 - .715 * sa, .072 + .928 * sa } };
	char line[160];
	int n = 0;
	FILE *f;

	if (!*path) {
		glob_t g;

		if (glob("/sys/bus/platform/drivers/sun4i-tcon/*/ceu", 0, NULL, &g) || !g.gl_pathc) {
			fprintf(stderr, "hz-ui: no TCON ceu attribute (kernel patch 0009)\n");
			return;
		}
		snprintf(path, sizeof(path), "%s", g.gl_pathv[0]);
		globfree(&g);
	}
	if (pic[0] == 50 && pic[1] == 50 && pic[2] == 50 && pic[3] == 50) {
		snprintf(line, sizeof(line), "off\n");
	} else {
		for (int r = 0; r < 3; r++) {
			for (int k = 0; k < 3; k++) {
				double m = 0;

				for (int j = 0; j < 3; j++)
					m += sm[r][j] * h[j][k];
				n += snprintf(line + n, sizeof(line) - n, "%ld ", lround(c * m * 256));
			}
			n += snprintf(line + n, sizeof(line) - n, "%ld ", lround((128 * (1 - c) + b) * 16));
		}
		line[n - 1] = '\n';
	}
	if (!(f = fopen(path, "w")))
		return;
	fputs(line, f);
	fclose(f);
}

static void pic_load(void)
{
	for (int i = 0; i < 4; i++)
		pic[i] = file_get(UI_CONF, pic_key[i], 50);
	pic_apply();
}

static void pic_cb(lv_event_t *e)
{
	lv_obj_t *s = lv_event_get_target_obj(e);
	int i = (int)(intptr_t)lv_obj_get_user_data(s);

	pic[i] = lv_slider_get_value(s);
	lv_label_set_text(lv_event_get_user_data(e), fmt_int(pic[i]));
	pic_apply();
	if (lv_event_get_code(e) == LV_EVENT_RELEASED)
		conf_set(pic_key[i], pic[i]);
}

static void select_category(enum category c);

static void pic_reset(void *p)
{
	(void)p;
	for (int i = 0; i < 4; i++) {
		pic[i] = 50;
		conf_set(pic_key[i], 50);
	}
	pic_apply();
	select_category(C_PICTURE);
}

static void pic_reset_cb(lv_event_t *e)
{
	(void)e;
	lv_async_call(pic_reset, NULL);
}

static void picture_pane(void)
{
	static const uint32_t ramp[] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
	static const uint8_t level[] = { 0x00, 0x0d, 0x1a, 0xe6, 0xf2, 0xff };
	static const char *const cap[] = { "0", "5", "10", "90", "95", "100" };
	const int w = PANE_W - 16;
	lv_obj_t *b;

	for (int i = 0; i < 4; i++) {
		lv_obj_t *r = s_row(pic_name[i], i * 66, 66), *v, *s;

		v = label(r, fmt_int(pic[i]), f_s22, S_ACCENT);
		lv_obj_align(v, LV_ALIGN_RIGHT_MID, -8, 0);
		s = lv_slider_create(r);
		lv_obj_set_size(s, 300, 12);
		lv_obj_align(s, LV_ALIGN_RIGHT_MID, -70, 0);
		lv_slider_set_range(s, 0, 100);
		lv_slider_set_value(s, pic[i], LV_ANIM_OFF);
		lv_obj_set_ext_click_area(s, 24);
		lv_obj_set_style_bg_color(s, lv_color_hex(LINE), LV_PART_MAIN);
		lv_obj_set_style_bg_color(s, lv_color_hex(S_ACCENT), LV_PART_INDICATOR);
		lv_obj_set_style_bg_color(s, lv_color_hex(TEXT), LV_PART_KNOB);
		lv_obj_set_user_data(s, (void *)(intptr_t)i);
		lv_obj_add_event_cb(s, pic_cb, LV_EVENT_VALUE_CHANGED, v);
		lv_obj_add_event_cb(s, pic_cb, LV_EVENT_RELEASED, v);
	}
	/* test pattern, as Tina: black-to-colour ramps (hue, saturation,
	 * clipping), black (0/5/10 %) and white (90/95/100 %) squares */
	for (int i = 0; i < 4; i++) {
		lv_obj_t *r = box(s_pane, 8, 280 + i * 30, w - 8, 26);

		lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(r, lv_color_black(), 0);
		lv_obj_set_style_bg_grad_color(r, lv_color_hex(ramp[i]), 0);
		lv_obj_set_style_bg_grad_dir(r, LV_GRAD_DIR_HOR, 0);
	}
	for (int i = 0; i < 6; i++) {
		lv_obj_t *q = box(s_pane, 8 + i * ((w - 8) / 6), 404, (w - 8) / 6 - 8, 40);

		lv_obj_set_style_bg_opa(q, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(q, lv_color_make(level[i], level[i], level[i]), 0);
		lv_obj_center(label(q, cap[i], f_s17, i < 3 ? 0x808080 : 0x404040));
	}
	b = s_button(s_pane, w - 160, 450, 160, 40);
	lv_obj_set_style_border_color(b, lv_color_hex(LINE), 0);
	lv_obj_set_style_border_width(b, 1, 0);
	lv_obj_center(label(b, "Reset", f_small, TEXT));
	lv_obj_add_event_cb(b, pic_reset_cb, LV_EVENT_CLICKED, NULL);
}

/*
 * Bluetooth is off unless an app needs it (Android Auto, BT Music); the
 * Phones page switches it on while shown, so a new phone can pair and be
 * confirmed there, and off again when left (not under a running Android Auto).
 */
static enum { AA_OFF, AA_WAIT, AA_SHOWN, AA_STOPPING } aa_state;
static bool s_bt_on;
static enum category s_cur;	/* the settings page shown */
static void ab_cmd(const char *cmd);

static void s_bluetooth(bool on)
{
	if (on == s_bt_on)
		return;
	s_bt_on = on;
	if (on)
		ab_cmd("bluetooth on\n");
	else if (aa_state == AA_OFF)
		ab_cmd("bluetooth off\n");
}

static void settings_left(lv_event_t *e)
{
	(void)e;
	s_bluetooth(false);
	s_cur = C_COUNT;		/* no settings page shown */
}

static void select_category(enum category c)
{
	s_bluetooth(c == C_PHONES);
	s_cur = c;
	lv_obj_clean(s_pane);
	lv_label_set_text(s_heading, cat_title[c]);
	for (int i = 0; i < C_COUNT; i++)
		if (i == (int)c)
			lv_obj_add_state(s_nav[i], LV_STATE_CHECKED);
		else
			lv_obj_remove_state(s_nav[i], LV_STATE_CHECKED);

	switch (c) {
	case C_SOUND:
		ab_read();
		s_slider("Volume", 0, 0, 20, ab.volume, vol_cb, fmt_int);
		s_output(170);
		s_toggle("Mute", 252, ab.mute, mute_cb);
		if (ab.fm)
			s_slider("FM frequency", 334, 875, 1080, ab.fm_freq / 10, fm_freq_cb, fmt_mhz);
		else
#ifdef HZ_AA
			note("Line out always plays. Car Bluetooth: once Android Auto shows, this\n"
			     "unit drops Bluetooth and the phone plays media and calls through the\n"
			     "car (from the next Android Auto start).", 344);
#else
			note("Line out always plays.", 344);
#endif
		break;
	case C_PHONES:
		phones_pane();
		break;
	case C_WIFI:
		wifi_pane();
		break;
	case C_BACKLIGHT:
		s_slider("Brightness", 0, 16, 255, bl_day, bl_cb, fmt_bl);
#ifdef HZ_VEHICLE
		s_slider("Dimmed brightness (headlights on)", 150, 16, 255, bl_dimmed, bl_dim_cb, fmt_bl);
		note(bl_night ? "Headlights are on: the dimmed brightness is active."
			      : "Headlights are off: the normal brightness is active.", 300);
		note("Switches automatically with the car's headlights (CAN). Without\n"
		     "CAN data the last setting stays. A slider shows its value while\n"
		     "moved and 1 s after, then the active brightness returns.", 340);
#endif
		break;
	case C_PICTURE:
		picture_pane();
		break;
	case C_ABOUT: {
		struct utsname u;
		struct sysinfo si;
		struct statvfs fs;
		char b[4][64];

		value_row("Device", 0, "HZ-B500");
		value_row("Processor", 1, "Allwinner F133-B (D1s), 64 MB");
		value_row("Linux kernel", 2, uname(&u) ? "?" : u.release);
		snprintf(b[0], sizeof(b[0]), "LVGL %d.%d.%d", LVGL_VERSION_MAJOR,
			 LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
		value_row("Graphics", 3, b[0]);
		if (!sysinfo(&si)) {
			/* MemAvailable: free plus what the kernel can reclaim (cache) */
			int avail = 0;
			FILE *mi = fopen("/proc/meminfo", "r");
			char l[64];

			while (mi && fgets(l, sizeof(l), mi))
				if (sscanf(l, "MemAvailable: %d kB", &avail) == 1)
					break;
			if (mi)
				fclose(mi);
			snprintf(b[1], sizeof(b[1]), "%d MB available of %lu MB", avail >> 10,
				 (unsigned long)(si.totalram * si.mem_unit >> 20));
			value_row("Memory", 4, b[1]);
			snprintf(b[2], sizeof(b[2]), "%ld h %02ld min", si.uptime / 3600,
				 si.uptime / 60 % 60);
			value_row("Running for", 5, b[2]);
		}
		if (!statvfs("/", &fs)) {
			snprintf(b[3], sizeof(b[3]), "%lu MB free",
				 (unsigned long)((uint64_t)fs.f_bavail * fs.f_frsize >> 20));
			value_row("Storage", 6, b[3]);
		}
		break;
	}
	default:
		break;
	}
}

static void nav_cb(lv_event_t *e)
{
	select_category((enum category)(uintptr_t)lv_event_get_user_data(e));
}

static void open_settings(lv_event_t *e)
{
	lv_obj_t *scr = screen(), *bar, *b, *side, *ctx;
	static const struct { const char *name; int y; } groups[] = {
		{ "Equipment", 16 }, { "System", 314 } };
	static const int nav_y[C_COUNT] = { 48, 112, 176, 240, 346, 410 };

	(void)e;
	/* header: home, category, "Settings" */
	bar = box(scr, 0, 0, 1024, 64);
	line(bar);
	b = s_button(bar, 12, 6, 64, 50);
	lv_obj_center(label(b, fa(0xF015), f_back, TEXT));		/* home */
	lv_obj_add_event_cb(b, back_cb, LV_EVENT_CLICKED, NULL);
	s_heading = label(bar, "", f_text, TEXT);
	lv_obj_set_width(s_heading, 600);
	lv_obj_set_style_text_align(s_heading, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_center(s_heading);
	ctx = label(bar, "Settings", f_small, MUTED);
	lv_obj_align(ctx, LV_ALIGN_RIGHT_MID, -24, 0);

	/* sidebar */
	side = box(scr, 0, 64, 352, 536);
	lv_obj_set_style_border_color(side, lv_color_hex(LINE), 0);
	lv_obj_set_style_border_width(side, 1, 0);
	lv_obj_set_style_border_side(side, LV_BORDER_SIDE_RIGHT, 0);
	for (unsigned i = 0; i < sizeof(groups) / sizeof(groups[0]); i++)
		lv_obj_set_pos(label(side, groups[i].name, f_small, MUTED), 24, groups[i].y);
	for (int i = 0; i < C_COUNT; i++) {
		s_nav[i] = s_button(side, 0, nav_y[i], 335, 58);
		line(s_nav[i]);
		lv_obj_align(label(s_nav[i], fa(cat_icon[i]), f_back, TEXT), LV_ALIGN_LEFT_MID, 26, 0);
		lv_obj_align(label(s_nav[i], cat_title[i], f_s22, TEXT), LV_ALIGN_LEFT_MID, 82, 0);
		lv_obj_add_event_cb(s_nav[i], nav_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
	}

	s_pane = box(scr, 376, 90, PANE_W, 490);
	select_category(C_SOUND);
	lv_obj_add_event_cb(scr, settings_left, LV_EVENT_SCREEN_UNLOADED, NULL);
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}

/* ------------------------------------------------------------ home */

/*
 * Vehicle panel (the Tina HMI's, BMW E90 body at 1.8x): doors swing open,
 * the trunk is marked red, low/high beam in front, indicators
 * flash; below the car one line: speed (large) and engine speed. A component: every panel (home, BT Music, Music) reads
 * the vehicled state (VEHICLE_STATE) by its own timer, released with it.
 * Signals vehicled has not seen recently are missing there: unknown.
 */
static void set_text(lv_obj_t *l, const char *text);

#ifdef HZ_VEHICLE
enum { VP_BODY, VP_FULL, VP_LF, VP_RF, VP_LR, VP_RR, VP_LOW, VP_HIGH, VP_LEFT, VP_RIGHT, VP_COUNT };
static const struct { const char *name; int w, x, y; } vp_art[VP_COUNT] = {
	{ "body", 75, 123, 60 }, { "body_full", 75, 123, 60 },
	{ "door_lf", 15, 123, 115 }, { "door_rf", 15, 183, 115 },
	{ "door_lr", 11, 127, 153 }, { "door_rr", 10, 183, 153 },
	{ "low_beam", 173, 74, 0 }, { "full_beam", 109, 106, 0 },
	{ "turn_left", 34, 113, 58 }, { "turn_right", 34, 174, 58 },
};
struct vpanel {
	lv_obj_t *img[VP_COUNT], *trunk, *speed, *rpm;
	lv_timer_t *timer;
};

static int vp_scaled(int v) { return (v * 461 + 128) / 256; }	/* 1.8x */

static void vp_show(lv_obj_t *o, bool on)
{
	if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
		if (on)
			lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
}

static void vp_update(lv_timer_t *t)
{
	struct vpanel *vp = lv_timer_get_user_data(t);
	bool connected = file_get(VEHICLE_STATE, "connected", 0) == 1;
	int doors = connected ? file_get(VEHICLE_STATE, "doors_open", -1) : -1;
	int lights = connected ? file_get(VEHICLE_STATE, "lights", -1) : -1;
	bool flash = lv_tick_get() / 500 % 2 == 0, any = doors > 0 && (doors & 15);

	/* closed (or unknown): the full body; a door open: body + doors */
	vp_show(vp->img[VP_FULL], !any);
	vp_show(vp->img[VP_BODY], any);
	for (int i = 0; i < 4; i++) {
		lv_obj_t *d = vp->img[VP_LF + i];
		bool open = doors > 0 && (doors & 1 << i);
		int angle = open ? (i % 2 ? 3200 : 400) : 0;	/* left doors swing left */

		vp_show(d, any);
		if (lv_image_get_rotation(d) != angle)
			lv_image_set_rotation(d, angle);
	}
	vp_show(vp->trunk, doors > 0 && (doors & 16));
	vp_show(vp->img[VP_LOW], lights == 1);
	vp_show(vp->img[VP_HIGH], lights == 2);
	vp_show(vp->img[VP_LEFT], connected && file_get(VEHICLE_STATE, "turn_left", 0) == 1 && flash);
	vp_show(vp->img[VP_RIGHT], connected && file_get(VEHICLE_STATE, "turn_right", 0) == 1 && flash);
	{
		int kph = connected ? file_get(VEHICLE_STATE, "speed_kph", -1) : -1;
		int rpm = connected ? file_get(VEHICLE_STATE, "engine_rpm", -1) : -1;
		char t[24];

		if (kph >= 0)
			snprintf(t, sizeof(t), "%d km/h", kph);
		else
			*t = 0;
		set_text(vp->speed, t);
		if (rpm >= 0)
			snprintf(t, sizeof(t), "%d rpm", rpm);
		else
			*t = 0;
		set_text(vp->rpm, t);
	}

}

static void vp_delete(lv_event_t *e)
{
	struct vpanel *vp = lv_event_get_user_data(e);

	lv_timer_delete(vp->timer);
	free(vp);
}

static void vehicle_panel(lv_obj_t *parent)
{
	lv_obj_t *panel = lv_obj_create(parent);
	struct vpanel *vp = calloc(1, sizeof(*vp));
	char path[96];

	lv_obj_remove_style_all(panel);
	lv_obj_set_pos(panel, 16, 84);
	lv_obj_set_size(panel, 336, 484);
	lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	if (!vp)
		return;
	for (int i = 0; i < VP_COUNT; i++) {
		lv_obj_t *o = vp->img[i] = lv_image_create(panel);
		int pivot = i >= VP_LF && i <= VP_RR ? vp_art[i].w / 2 : 0;	/* doors: hinge */

		snprintf(path, sizeof(path), "A:" SHARE "vehicle/%s.png", vp_art[i].name);
		lv_image_set_src(o, path);
		lv_image_set_pivot(o, pivot, 0);
		lv_image_set_scale(o, 461);
		lv_obj_set_pos(o, vp_scaled(vp_art[i].x - 70) + vp_scaled(pivot) - pivot, 20 + vp_scaled(vp_art[i].y));
		lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
	/* trunk: Tina's polygon (body x 15..59, y 146..163) as a rounded area */
	vp->trunk = lv_obj_create(panel);
	lv_obj_remove_style_all(vp->trunk);
	lv_obj_set_pos(vp->trunk, vp_scaled(123 - 70 + 15), 20 + vp_scaled(60 + 146));
	lv_obj_set_size(vp->trunk, vp_scaled(44), vp_scaled(17));
	lv_obj_set_style_radius(vp->trunk, 8, 0);
	lv_obj_set_style_bg_color(vp->trunk, lv_color_hex(0xff3c3c), 0);
	lv_obj_set_style_bg_opa(vp->trunk, LV_OPA_70, 0);
	lv_obj_add_flag(vp->trunk, LV_OBJ_FLAG_HIDDEN);
	{
		/* one line below the car: "80 km/h  845 rpm" */
		lv_obj_t *row = lv_obj_create(panel);

		lv_obj_remove_style_all(row);
		lv_obj_set_size(row, 336, 44);
		lv_obj_set_pos(row, 0, 436);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
		lv_obj_set_style_pad_column(row, 22, 0);
		lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		vp->speed = label(row, "", f_title, 0xffffff);
		vp->rpm = label(row, "", f_small, MUTED);
		lv_obj_set_style_pad_bottom(vp->rpm, 3, 0);	/* baseline next to the larger font */
	}
	vp->timer = lv_timer_create(vp_update, 250, vp);
	lv_obj_add_event_cb(panel, vp_delete, LV_EVENT_DELETE, vp);
	vp_update(vp->timer);
}
#endif

/*
 * Bluetooth follows the app, as with the stock unit's wired-only mode plus:
 * off at boot (ab5301b BT_POWER=0: AT#CD/CB, not connectable, no reconnect);
 * Android Auto and BT Music switch it on (AT#CA + AT#CC, the paired phone
 * reconnects) and off again when left.
 */
static void ab_cmd(const char *cmd)
{
	char reply[160];

	if (ab_request(cmd, reply, sizeof(reply)))
		fprintf(stderr, "hz-ui: ab5301b %s", cmd);
}

/* ------------------------------------------------ Android Auto */
/*
 * The receiver runs in the background and writes AA_VISIBLE while the
 * phone's picture is shown. Its video plane lies below the UI plane
 * (ARGB8888 fbdev), so the UI then shows a transparent screen with a
 * movable round button (position saved after a drag) that opens Home,
 * Light and Speaker; Light and Speaker open a slider. The areas of these
 * controls go to AA_EXCLUDE: the receiver keeps those touches from the
 * phone. Bluetooth is on only while Android Auto runs.
 */
#define AA_WIRELESS "/data/android-auto-wireless.conf"
#define AA_VISIBLE "/var/run/android-auto/visible"
#define AA_EXCLUDE "/var/run/android-auto/exclude"
#define BUBBLE 76
static lv_obj_t *pdc_panel;

/*
 * PDC overlay (the Tina HMI's, Melis geometry): opaque, full screen on the
 * top layer while vehicled reports pdc_active=1, over every page, Android
 * Auto and films included. The side-view car in the middle (front right),
 * per sensor four arc bands around (512,300), outer radius 315..420, 35 px
 * wide: red up to 10 cm, yellow up to 50, green below 100 and 200 cm.
 */
#ifdef HZ_VEHICLE
static const char *const pdc_key[8] = {
	"pdc_front_left_cm", "pdc_front_middle_left_cm", "pdc_front_middle_right_cm", "pdc_front_right_cm",
	"pdc_rear_right_cm", "pdc_rear_middle_right_cm", "pdc_rear_middle_left_cm", "pdc_rear_left_cm" };
static const int pdc_angle[8] = { 330, 345, 0, 15, 150, 165, 180, 195 };	/* 0 = right, clockwise */
static lv_obj_t *pdc_arc[8][4];
static int pdc_cm[8];

static uint32_t pdc_color(int cm, int band)
{
	if (cm < 0)
		return 0;
	if (band == 0)
		return cm <= 10 ? 0xff0000 : 0;
	if (band == 1)
		return cm <= 50 ? 0xffff00 : 0;
	return cm < (band == 2 ? 100 : 200) ? 0x008000 : 0;
}

static void pdc_tick(lv_timer_t *t)
{
	bool connected = file_get(VEHICLE_STATE, "connected", 0) == 1;
	int active = connected ? file_get(VEHICLE_STATE, "pdc_active", -1) : -1;

	(void)t;
	vp_show(pdc_panel, active == 1);
	if (active != 1)
		return;
	for (int s = 0; s < 8; s++) {
		int cm = file_get(VEHICLE_STATE, pdc_key[s], 255);

		if (cm >= 255)
			cm = -1;	/* nothing in range */
		if (cm == pdc_cm[s])
			continue;
		pdc_cm[s] = cm;
		for (int b = 0; b < 4; b++) {
			uint32_t c = pdc_color(cm, b);

			vp_show(pdc_arc[s][b], c != 0);
			if (c)
				lv_obj_set_style_arc_color(pdc_arc[s][b], lv_color_hex(c), 0);
		}
	}
}

static void pdc_build(void)
{
	lv_obj_t *car;

	pdc_panel = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(pdc_panel);
	lv_obj_set_size(pdc_panel, 1024, 600);
	lv_obj_set_style_bg_color(pdc_panel, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(pdc_panel, LV_OPA_COVER, 0);
	lv_obj_remove_flag(pdc_panel, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(pdc_panel, LV_OBJ_FLAG_CLICKABLE);	/* nothing below gets touches */
	for (int s = 0; s < 8; s++) {
		pdc_cm[s] = -1;
		for (int b = 0; b < 4; b++) {
			lv_obj_t *a = pdc_arc[s][b] = lv_arc_create(pdc_panel);
			int r = 315 + b * 35;

			lv_obj_remove_style_all(a);
			lv_obj_set_size(a, 2 * r, 2 * r);
			lv_obj_set_pos(a, 512 - r, 300 - r);
			lv_arc_set_bg_angles(a, pdc_angle[s], pdc_angle[s] + 15);
			lv_obj_set_style_arc_width(a, 35, 0);
			lv_obj_set_style_arc_rounded(a, false, 0);
			lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
			lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
			lv_obj_add_flag(a, LV_OBJ_FLAG_HIDDEN);
		}
	}
	car = lv_image_create(pdc_panel);
	lv_image_set_src(car, "A:" SHARE "vehicle/pdc-car.png");
	lv_obj_center(car);
	lv_obj_add_flag(pdc_panel, LV_OBJ_FLAG_HIDDEN);
	lv_timer_create(pdc_tick, 200, NULL);
}
#endif

static lv_obj_t *pair_dlg;
#ifdef HZ_AA
static lv_obj_t *aa_wait, *aa_scr, *aa_bubble, *aa_menu, *aa_popup;
static bool aa_car_bt;		/* this session: sound via the car's Bluetooth */
static uint32_t aa_popup_until, aa_stop_at;
static bool aa_dragged;
static char aa_excl[160];

/* a process with this name runs (scans /proc) */
static bool proc_running(const char *name)
{
	DIR *d = opendir("/proc");
	struct dirent *de;
	bool found = false;

	while (d && !found && (de = readdir(d))) {
		char path[64], comm[32] = "";
		FILE *f;

		if (de->d_name[0] < '1' || de->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (fgets(comm, sizeof(comm), f))
			comm[strcspn(comm, "\n")] = 0;
		fclose(f);
		found = !strcmp(comm, name);
	}
	if (d)
		closedir(d);
	return found;
}

/* the areas of the controls (and a pairing dialog, the PDC overlay) for the receiver's touch filter */
static void aa_publish(void)
{
	lv_obj_t *const objs[] = { aa_bubble, aa_menu, aa_popup, pair_dlg, pdc_panel };
	char text[sizeof(aa_excl)] = "";
	FILE *f;

	for (unsigned i = 0; aa_state == AA_SHOWN && i < 5; i++) {
		lv_area_t a;
		size_t n = strlen(text);

		if (!objs[i] || lv_obj_has_flag(objs[i], LV_OBJ_FLAG_HIDDEN))
			continue;
		lv_obj_update_layout(objs[i]);
		lv_obj_get_coords(objs[i], &a);
		snprintf(text + n, sizeof(text) - n, "%d %d %d %d\n", (int)a.x1, (int)a.y1,
			 (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
	}
	if (!strcmp(text, aa_excl))
		return;
	strcpy(aa_excl, text);
	if ((f = fopen(AA_EXCLUDE ".new", "w"))) {
		fputs(text, f);
		fclose(f);
		rename(AA_EXCLUDE ".new", AA_EXCLUDE);
	}
}

#endif

static lv_obj_t *round_button(lv_obj_t *parent, int size, uint32_t icon)
{
	lv_obj_t *b = lv_button_create(parent);

	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, size, size);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x202020), 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_80, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x505050), LV_STATE_PRESSED);
	lv_obj_set_style_border_color(b, lv_color_white(), 0);
	lv_obj_set_style_border_width(b, 2, 0);
	lv_obj_set_style_border_opa(b, LV_OPA_60, 0);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_center(label(b, fa(icon), f_tile, 0xffffff));
	return b;
}

#ifdef HZ_AA
static void aa_close_popup(void)
{
	if (aa_popup) {
		lv_obj_delete(aa_popup);
		aa_popup = NULL;
	}
}

/* the menu next to the button, on the side with more room */
static void aa_place_menu(void)
{
	if (lv_obj_get_x(aa_bubble) > 1024 / 2)
		lv_obj_align_to(aa_menu, aa_bubble, LV_ALIGN_OUT_LEFT_MID, -12, 0);
	else
		lv_obj_align_to(aa_menu, aa_bubble, LV_ALIGN_OUT_RIGHT_MID, 12, 0);
}

static void aa_hide_menu(void)
{
	lv_obj_add_flag(aa_menu, LV_OBJ_FLAG_HIDDEN);
	aa_close_popup();
}

/* back to home (also from the waiting page); the screen left is deleted */
static void aa_home_screen(void)
{
	lv_obj_t *cur = lv_screen_active();

	if (cur == aa_wait)
		aa_wait = NULL;
	if (cur != home)
		lv_screen_load_anim(home, LV_SCR_LOAD_ANIM_NONE, 0, 0, cur != aa_scr);
	lv_obj_invalidate(home);
}

/* end Android Auto: SIGINT lets the receiver end the session with the phone */
static void aa_stop(void)
{
	run("killall -INT aa-headunit 2>/dev/null");
	aa_state = AA_STOPPING;
	aa_stop_at = tick_ms();
	aa_publish();		/* nothing excluded */
	aa_home_screen();
}

static void aa_slider_moved(void)
{
	aa_popup_until = tick_ms() + 6000;
}

static void aa_vol_cb(lv_event_t *e)
{
	int v = lv_slider_get_value(lv_event_get_target_obj(e));
	char cmd[24];

	lv_label_set_text(lv_event_get_user_data(e), fmt_int(v));
	snprintf(cmd, sizeof(cmd), "volume %d\n", v);
	ab_cmd(cmd);
	if (lv_event_get_code(e) == LV_EVENT_RELEASED)
		ab_save("VOLUME", v);
	aa_slider_moved();
}

/* the active preset: dimmed with the headlights on */
static void aa_bl_cb(lv_event_t *e)
{
	if (bl_night)
		bl_dim_cb(e);
	else
		bl_cb(e);
	aa_slider_moved();
}

/* a slider panel at the bottom centre; closes 6 s after the last change */
static void aa_open_popup(uint32_t icon, int min, int max, int val, lv_event_cb_t cb,
			  const char *(*fmt)(int))
{
	lv_obj_t *s, *v;

	aa_close_popup();
	aa_popup = lv_obj_create(aa_scr);
	lv_obj_remove_style_all(aa_popup);
	lv_obj_set_size(aa_popup, 620, 96);
	lv_obj_align(aa_popup, LV_ALIGN_BOTTOM_MID, 0, -24);
	lv_obj_set_style_radius(aa_popup, 48, 0);
	lv_obj_set_style_bg_color(aa_popup, lv_color_hex(0x202020), 0);
	lv_obj_set_style_bg_opa(aa_popup, LV_OPA_90, 0);
	lv_obj_remove_flag(aa_popup, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(label(aa_popup, fa(icon), f_tile, 0xffffff), LV_ALIGN_LEFT_MID, 32, 0);
	v = label(aa_popup, fmt(val), f_s22, 0xffffff);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -30, 0);
	s = lv_slider_create(aa_popup);
	lv_obj_set_size(s, 400, 12);
	lv_obj_align(s, LV_ALIGN_CENTER, 0, 0);
	lv_slider_set_range(s, min, max);
	lv_slider_set_value(s, val, LV_ANIM_OFF);
	lv_obj_set_ext_click_area(s, 30);
	lv_obj_set_style_bg_color(s, lv_color_hex(LINE), LV_PART_MAIN);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_KNOB);
	lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, v);
	lv_obj_add_event_cb(s, cb, LV_EVENT_RELEASED, v);
	aa_slider_moved();
	aa_publish();
}

static void aa_home_cb(lv_event_t *e) { (void)e; aa_stop(); }

static void aa_light_cb(lv_event_t *e)
{
	(void)e;
	aa_open_popup(0xF185, 16, 255, bl_night ? bl_dimmed : bl_day, aa_bl_cb, fmt_bl);
}

static void aa_speaker_cb(lv_event_t *e)
{
	(void)e;
	ab_read();
	aa_open_popup(0xF028, 0, 20, ab.volume, aa_vol_cb, fmt_int);
}

static void aa_bubble_cb(lv_event_t *e)
{
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *in = lv_indev_active();

	if (code == LV_EVENT_PRESSED) {
		aa_dragged = false;
	} else if (code == LV_EVENT_PRESSING && in) {
		lv_point_t v;

		lv_indev_get_vect(in, &v);
		if (!v.x && !v.y)
			return;
		aa_dragged = true;
		lv_obj_set_pos(aa_bubble, LV_CLAMP(0, lv_obj_get_x(aa_bubble) + v.x, 1024 - BUBBLE),
			       LV_CLAMP(0, lv_obj_get_y(aa_bubble) + v.y, 600 - BUBBLE));
		aa_place_menu();
	} else if (code == LV_EVENT_RELEASED) {
		if (aa_dragged) {
			/* keep the place the user chose, also across restarts */
			conf_set("aa_button_x", lv_obj_get_x(aa_bubble));
			conf_set("aa_button_y", lv_obj_get_y(aa_bubble));
		}
		aa_publish();
	} else if (code == LV_EVENT_CLICKED && !aa_dragged) {
		if (lv_obj_has_flag(aa_menu, LV_OBJ_FLAG_HIDDEN)) {
			lv_obj_remove_flag(aa_menu, LV_OBJ_FLAG_HIDDEN);
			aa_place_menu();
		} else
			aa_hide_menu();
		aa_publish();
	}
}

static void aa_build(void)
{
	static const struct { uint32_t icon; lv_event_cb_t cb; } items[] = {
		{ 0xF015, aa_home_cb }, { 0xF185, aa_light_cb }, { 0xF028, aa_speaker_cb } };

	aa_scr = lv_obj_create(NULL);
	lv_obj_remove_style_all(aa_scr);
	lv_obj_set_style_bg_opa(aa_scr, LV_OPA_TRANSP, 0);	/* the phone's picture */
	lv_obj_remove_flag(aa_scr, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	aa_menu = lv_obj_create(aa_scr);
	lv_obj_remove_style_all(aa_menu);
	lv_obj_set_size(aa_menu, 3 * 72 + 2 * 12, 72);
	lv_obj_set_flex_flow(aa_menu, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(aa_menu, 12, 0);
	lv_obj_remove_flag(aa_menu, LV_OBJ_FLAG_SCROLLABLE);
	for (unsigned i = 0; i < 3; i++)
		lv_obj_add_event_cb(round_button(aa_menu, 72, items[i].icon), items[i].cb,
				    LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(aa_menu, LV_OBJ_FLAG_HIDDEN);

	aa_bubble = round_button(aa_scr, BUBBLE, 0xF0C9);	/* bars */
	lv_obj_set_pos(aa_bubble,
		       LV_CLAMP(0, file_get(UI_CONF, "aa_button_x", 1024 - BUBBLE - 16), 1024 - BUBBLE),
		       LV_CLAMP(0, file_get(UI_CONF, "aa_button_y", 600 / 2 - BUBBLE / 2), 600 - BUBBLE));
	lv_obj_add_event_cb(aa_bubble, aa_bubble_cb, LV_EVENT_ALL, NULL);
}

/* follow the receiver: picture shown -> overlay; gone -> home, Bluetooth off */
static void aa_poll(lv_timer_t *t)
{
	bool running, vis;

	(void)t;
	if (aa_state == AA_OFF)
		return;
	running = proc_running("aa-headunit");
	vis = running && read_int(AA_VISIBLE, 0) == 1;
	if (!running) {
		aa_state = AA_OFF;
		ab_cmd("bluetooth off\n");
		aa_publish();
		aa_home_screen();
	} else if (aa_state == AA_STOPPING) {
		if (tick_ms() - aa_stop_at > 5000)
			run("killall -KILL aa-headunit 2>/dev/null");
	} else if (aa_state == AA_WAIT && vis) {
		lv_obj_t *wait = aa_wait;

		aa_hide_menu();
		aa_state = AA_SHOWN;
		aa_wait = NULL;
		lv_screen_load(aa_scr);
		if (aa_car_bt)		/* the picture is up: Bluetooth to the car */
			ab_cmd("bluetooth off\n");
		if (wait)
			lv_obj_delete_async(wait);
	} else if (aa_state == AA_SHOWN && !vis) {
		aa_stop();		/* the phone left Android Auto */
	} else if (aa_state == AA_SHOWN) {
		if (aa_popup && (int32_t)(tick_ms() - aa_popup_until) > 0)
			aa_close_popup();
		aa_publish();	/* also a pairing dialog coming or going */
	}
}

/* Back on the waiting page (after its slide-out, so it can go now) */
static void aa_wait_left(lv_event_t *e)
{
	if (aa_state != AA_WAIT)
		return;
	run("killall -INT aa-headunit 2>/dev/null");
	aa_state = AA_STOPPING;
	aa_stop_at = tick_ms();
	lv_obj_delete_async(lv_event_get_target_obj(e));
	aa_wait = NULL;
}

static void open_android_auto(lv_event_t *e)
{
	lv_obj_t *o;

	(void)e;
	if (aa_state != AA_OFF)
		return;
	aa_wait = page("Android Auto");
	if (wifi_client()) {
		/* the radio is a station on a local network, no access point */
		o = label(aa_wait, "Waiting for the phone: USB cable", f_text, TEXT);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, -40);
		o = label(aa_wait, "Wi-Fi is connected to a local network, so only wired Android Auto\n"
			  "works. For wireless Android Auto, switch off \"Connect to a local\n"
			  "network\" in Settings > Wi-Fi.", f_small, MUTED);
		lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, 30);
		o = label(aa_wait, "Back cancels.", f_small, MUTED);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, 110);
	} else {
		o = label(aa_wait, "Waiting for the phone: USB cable or wireless (Bluetooth)", f_text, TEXT);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, -20);
		o = label(aa_wait, "Back cancels.", f_small, MUTED);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, 24);
	}
	lv_obj_add_event_cb(aa_wait, aa_wait_left, LV_EVENT_SCREEN_UNLOADED, NULL);
	lv_screen_load_anim(aa_wait, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);

	ab_cmd("source sd\n");
	ab_cmd("bluetooth on\n");
	unlink(AA_VISIBLE);
	unlink(AA_EXCLUDE);
	*aa_excl = 0;
	aa_car_bt = file_get(UI_CONF, "car_bt", 0) == 1;
	if (run("aa-headunit %s%s > /tmp/aa.log 2>&1 &",
		access(AA_WIRELESS, R_OK) || wifi_client() ? "--transport usb" :
		"--transport auto --wireless-config " AA_WIRELESS, aa_car_bt ? " --no-audio" : ""))
		fprintf(stderr, "hz-ui: cannot start aa-headunit\n");
	aa_state = AA_WAIT;
}
#endif

/* BT Music: AB5301B A2DP/AVRCP, metadata and state from "ab5301b bt" */
static lv_obj_t *btm_phone, *btm_title, *btm_artist, *btm_info, *btm_play;
static lv_timer_t *btm_timer;
static bool btm_playing;
static uint32_t btm_hold_until;	/* after a tap: the icon waits for the phone's report */

/* value of "\tkey=" in an "ab5301b bt" reply (tab-separated fields) */
static void bt_field_get(const char *reply, const char *key, char *out, size_t n)
{
	const char *p = strstr(reply, key);
	size_t k = 0;

	if (p)
		for (p += strlen(key); *p && *p != '\t' && *p != '\n' && k < n - 1; p++)
			out[k++] = *p;
	out[k] = 0;
}

/* set only on a change: a new text restarts the marquee and redraws (glow) */
static void set_text(lv_obj_t *l, const char *text)
{
	if (strcmp(lv_label_get_text(l), text))
		lv_label_set_text(l, text);
}

/* the play/pause symbol of a player key: the triangle looks centred a little
 * to the right, the pause bars exactly in the middle */
static void play_icon(lv_obj_t *l, bool pause)
{
	set_text(l, fa(pause ? 0xF04C : 0xF04B));
	lv_obj_align(l, LV_ALIGN_CENTER, pause ? 0 : 3, 0);
}

static void btm_tick(lv_timer_t *t)
{
	char reply[512], phone[64], title[100], artist[100], album[100], state[16], len[12];

	(void)t;
	if (ab_request("bt\n", reply, sizeof(reply)))
		return;
	bt_field_get(reply, "state=", state, sizeof(state));
	bt_field_get(reply, "\tphone=", phone, sizeof(phone));
	bt_field_get(reply, "\ttitle=", title, sizeof(title));
	bt_field_get(reply, "\tartist=", artist, sizeof(artist));
	bt_field_get(reply, "\talbum=", album, sizeof(album));
	bt_field_get(reply, "\tlength=", len, sizeof(len));
	set_text(btm_phone, *phone ? phone : "Waiting for the phone (pair it with D-B500 once)");
	set_text(btm_title, *title ? title : "Bluetooth audio");
	char line[220];

	if (*album && strcmp(album, artist))
		snprintf(line, sizeof(line), "%s  -  %s", artist, album);
	else
		snprintf(line, sizeof(line), "%s", artist);
	set_text(btm_artist, line);
	if (atoi(len) > 0)
		snprintf(line, sizeof(line), "%d:%02d", atoi(len) / 60, atoi(len) % 60);
	else
		*line = 0;
	set_text(btm_info, line);
	/* the phone reports a new state ~1 s after a tap: until then (or 2 s)
	 * only a report confirming the tapped state ends the wait */
	if (btm_hold_until && (int32_t)(lv_tick_get() - btm_hold_until) < 0 &&
	    !strcmp(state, "playing") != btm_playing)
		return;
	btm_hold_until = 0;
	btm_playing = !strcmp(state, "playing");
	play_icon(btm_play, btm_playing);
}

static void btm_button(lv_event_t *e)
{
	const char *cmd = lv_event_get_user_data(e);

	if (!cmd) {	/* play/pause toggles */
		cmd = btm_playing ? "bt pause\n" : "bt play\n";
		btm_playing = !btm_playing;
		btm_hold_until = lv_tick_get() + 2000;
		play_icon(btm_play, btm_playing);
	}
	ab_cmd(cmd);
}

static void btm_leave(lv_event_t *e)
{
	(void)e;
	if (btm_timer)
		lv_timer_delete(btm_timer);
	btm_timer = NULL;
	ab_cmd("bt pause\n");
	ab_cmd("source sd\n");
	ab_cmd("bluetooth off\n");
}

/* round player button: dark skip keys, glowing blue play key */
static lv_obj_t *btm_key(lv_obj_t *card, uint32_t icon, int x, int size, bool play,
			 lv_event_cb_t cb, const char *cmd)
{
	lv_obj_t *b = lv_button_create(card), *l;

	lv_obj_set_size(b, size, size);
	lv_obj_align(b, LV_ALIGN_TOP_MID, x, 358 - size / 2);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	if (play) {
		lv_obj_set_style_bg_color(b, lv_color_hex(0x0d2a52), 0);
		lv_obj_set_style_border_color(b, lv_color_hex(0x29a9ff), 0);
		lv_obj_set_style_border_width(b, 5, 0);
		lv_obj_set_style_shadow_color(b, lv_color_hex(0x1e90ff), 0);
		lv_obj_set_style_shadow_width(b, 27, 0);
		lv_obj_set_style_shadow_spread(b, 1, 0);
		lv_obj_set_style_shadow_opa(b, LV_OPA_70, 0);
	} else {
		lv_obj_set_style_bg_color(b, lv_color_hex(0x343b4a), 0);
		lv_obj_set_style_bg_grad_color(b, lv_color_hex(0x161b25), 0);
		lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
		lv_obj_set_style_border_color(b, lv_color_hex(0x59627a), 0);
		lv_obj_set_style_border_width(b, 2, 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
	}
	lv_obj_set_style_bg_color(b, lv_color_hex(play ? 0x16407a : 0x4a5366), LV_STATE_PRESSED);
	l = label(b, fa(icon), play ? (size < 110 ? f_play_s : f_play) : (size < 90 ? f_skip_s : f_skip), 0xffffff);
	lv_obj_center(l);
	if (play)
		play_icon(l, icon == 0xF04C);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)cmd);
	return l;
}

/*
 * BT Music: car panel on the left as on home, player card in the area
 * aligned with it (x 368..1008, y 84..568 = 640 x 484).
 */
static void open_bt_music(lv_event_t *e)
{
	lv_obj_t *scr = page("BT Music"), *card, *box;

	(void)e;
	ab_cmd("bluetooth on\n");
	ab_cmd("source bt-music\n");
	card = lv_obj_create(scr);
#ifdef HZ_VEHICLE
	vehicle_panel(scr);
	lv_obj_set_pos(card, 368, 84);
#else
	lv_obj_set_pos(card, (1024 - 640) / 2, 84);
#endif
	lv_obj_set_size(card, 640, 484);
	lv_obj_set_style_radius(card, 28, 0);
	lv_obj_set_style_bg_color(card, lv_color_hex(0x111a2a), 0);
	lv_obj_set_style_bg_grad_color(card, lv_color_hex(0x04070d), 0);
	lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_border_color(card, lv_color_hex(0x2a5aa8), 0);
	lv_obj_set_style_border_width(card, 2, 0);
	lv_obj_set_style_pad_all(card, 0, 0);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

	box = lv_obj_create(card);
	lv_obj_set_size(box, 568, 172);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 61);
	lv_obj_set_style_radius(box, 30, 0);
	lv_obj_set_style_bg_color(box, lv_color_hex(0x05080f), 0);
	lv_obj_set_style_border_color(box, lv_color_hex(0x2f6fd6), 0);
	lv_obj_set_style_border_width(box, 2, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

	btm_phone = label(box, "", f_s17, MUTED);
	lv_obj_align(btm_phone, LV_ALIGN_TOP_MID, 0, 16);
	btm_title = label(box, "", f_track, 0xffffff);
	lv_obj_set_width(btm_title, 520);
	lv_obj_set_style_text_align(btm_title, LV_TEXT_ALIGN_CENTER, 0);
	/* one line; a title wider than the box scrolls round as a marquee */
	lv_label_set_long_mode(btm_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
	lv_obj_set_height(btm_title, lv_font_get_line_height(f_track));
	/* 25 px/s (default 40): the strip is redrawn only per pixel moved, and
	 * each redraw renders the whole title (~35% CPU at the default speed) */
	lv_obj_set_style_anim_duration(btm_title, lv_anim_speed_clamped(25, 300, 30000), 0);
	/* opaque in the box colour: a frame redraws only the label, not the
	 * rounded box/card and gradient behind it */
	lv_obj_set_style_bg_color(btm_title, lv_color_hex(0x05080f), 0);
	lv_obj_set_style_bg_opa(btm_title, LV_OPA_COVER, 0);
	lv_obj_align(btm_title, LV_ALIGN_CENTER, 0, -10);
	btm_artist = label(box, "", f_small, TEXT);
	lv_obj_set_width(btm_artist, 520);
	lv_obj_set_style_text_align(btm_artist, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(btm_artist, LV_LABEL_LONG_DOT);
	lv_obj_set_height(btm_artist, lv_font_get_line_height(f_small));
	lv_obj_align(btm_artist, LV_ALIGN_BOTTOM_MID, 0, -40);
	btm_info = label(box, "", f_s17, MUTED);
	lv_obj_align(btm_info, LV_ALIGN_BOTTOM_MID, 0, -14);

	btm_key(card, 0xF049, -170, 102, false, btm_button, "bt prev\n");	/* fast-backward */
	btm_play = btm_key(card, 0xF04B, 0, 130, true, btm_button, NULL);		/* play/pause */
	btm_key(card, 0xF050, 170, 102, false, btm_button, "bt next\n");	/* fast-forward */

	lv_obj_add_event_cb(scr, btm_leave, LV_EVENT_SCREEN_UNLOAD_START, NULL);
	btm_timer = lv_timer_create(btm_tick, 1000, NULL);
	btm_tick(NULL);
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}

/* ------------------------------------------------ USB stick and music */
/*
 * The USB stick (sda1, else sda) is mounted read-only at /media/usb when a
 * media app opens (FAT32/exFAT, UTF-8 names): pulling it out is harmless.
 * Music: the stick's audio files in a list, played by a GStreamer playbin
 * (mpg123, faad, wav) to ALSA; tags show title/artist/album. Playback ends
 * when the page is left, as with BT Music.
 */
#define USB_DIR "/media/usb"

static bool usb_mount(void)
{
	DIR *d;

	/* still mounted and readable (a pulled stick fails readdir): keep it */
	if (!access("/dev/sda", F_OK) && !run("mountpoint -q " USB_DIR) && (d = opendir(USB_DIR))) {
		bool ok = readdir(d) != NULL;

		closedir(d);
		if (ok)
			return true;
	}
	run("umount -l " USB_DIR " 2>/dev/null; "
	    "mount -o ro /dev/sda1 " USB_DIR " 2>/dev/null || mount -o ro /dev/sda " USB_DIR " 2>/dev/null");
	return !run("mountpoint -q " USB_DIR);
}

/*
 * Folder browser (Music and Video): the current folder's subfolders, then
 * its files with a matching extension, each sorted; hidden entries and
 * "System Volume Information" are left out. A folder row opens it, the top
 * row goes up again (not above the stick).
 */
#define MAX_ENTRIES 1000
static char br_dir[512];		/* the folder shown */
static char *br_name[MAX_ENTRIES];	/* folders first (br_dirs), then files */
static int br_dirs, br_count, br_row0;	/* br_row0: list row of the first file */
static const char *const *br_exts;
static lv_obj_t *br_list;
static lv_event_cb_t br_pick;		/* a file tapped; user data = file index */
static const char *br_empty;
static char *br_saved;			/* the app's last folder */
static void (*br_after)(void);		/* after a refill (music: highlight) */

static int br_cmp(const void *a, const void *b)
{
	return strcasecmp(*(char *const *)a, *(char *const *)b);
}

static bool br_match(const char *name)
{
	const char *dot = strrchr(name, '.');

	for (const char *const *e = br_exts; dot && *e; e++)
		if (!strcasecmp(dot + 1, *e))
			return true;
	return false;
}

static void br_read(void)
{
	DIR *d = opendir(br_dir);
	struct dirent *de;
	char *files[MAX_ENTRIES];
	int nf = 0;

	for (int i = 0; i < br_count; i++)
		free(br_name[i]);
	br_count = br_dirs = 0;
	while (d && (de = readdir(d)) && br_dirs + nf < MAX_ENTRIES) {
		bool dir = de->d_type == DT_DIR;

		if (de->d_name[0] == '.' || !strcmp(de->d_name, "System Volume Information"))
			continue;
		if (de->d_type == DT_UNKNOWN) {
			char path[800];
			struct stat st;

			snprintf(path, sizeof(path), "%s/%s", br_dir, de->d_name);
			dir = !stat(path, &st) && S_ISDIR(st.st_mode);
		}
		if (dir)
			br_name[br_dirs++] = strdup(de->d_name);
		else if (br_match(de->d_name))
			files[nf++] = strdup(de->d_name);
	}
	if (d)
		closedir(d);
	qsort(br_name, br_dirs, sizeof(*br_name), br_cmp);
	qsort(files, nf, sizeof(*files), br_cmp);
	memcpy(br_name + br_dirs, files, nf * sizeof(*files));
	br_count = br_dirs + nf;
}

/* the path of file i of the folder shown */
static const char *br_file(int i, char *b, size_t n)
{
	snprintf(b, n, "%s/%s", br_dir, br_name[br_dirs + i]);
	return b;
}

/* "dir/Artist - Song.mp3" -> "Artist - Song" */
static const char *base_name(const char *path, char *b, size_t n)
{
	const char *s = strrchr(path, '/');
	char *dot;

	snprintf(b, n, "%s", s ? s + 1 : path);
	if ((dot = strrchr(b, '.')))
		*dot = 0;
	return b;
}

static lv_obj_t *br_row(uint32_t icon, const char *text, uint32_t col)
{
	lv_obj_t *b = s_button(br_list, 0, 0, 404, 56), *l;

	lv_obj_add_flag(b, LV_OBJ_FLAG_EVENT_BUBBLE);	/* presses reach the list (timeouts) */
	line(b);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x0d2a52), LV_STATE_CHECKED);
	lv_obj_set_style_border_color(b, lv_color_hex(0x29a9ff), LV_STATE_CHECKED);
	if (icon)
		lv_obj_align(label(b, fa(icon), f_back, col), LV_ALIGN_LEFT_MID, 12, 0);
	l = label(b, text, f_s22, TEXT);
	lv_obj_set_width(l, icon ? 340 : 380);
	lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
	lv_obj_set_height(l, lv_font_get_line_height(f_s22));	/* one line, "..." */
	lv_obj_align(l, LV_ALIGN_LEFT_MID, icon ? 54 : 12, 0);
	return b;
}

static void br_fill(void);

/* folder changes after the tap's event: the tapped row is deleted */
static void br_refresh(void *p)
{
	(void)p;
	if (!br_list || !lv_obj_is_valid(br_list))
		return;
	br_read();
	br_fill();
	if (br_saved)
		strcpy(br_saved, br_dir);
}

static void br_up_cb(lv_event_t *e)
{
	char *slash = strrchr(br_dir, '/');

	(void)e;
	if (slash && strcmp(br_dir, USB_DIR))
		*slash = 0;
	lv_async_call(br_refresh, NULL);
}

static void br_dir_cb(lv_event_t *e)
{
	size_t n = strlen(br_dir);

	snprintf(br_dir + n, sizeof(br_dir) - n, "/%s", br_name[(int)(uintptr_t)lv_event_get_user_data(e)]);
	lv_async_call(br_refresh, NULL);
}

static void br_fill(void)
{
	char name[200];
	lv_obj_t *b;

	lv_obj_clean(br_list);
	br_row0 = 0;
	if (strcmp(br_dir, USB_DIR)) {		/* up: shows the folder it leaves */
		b = br_row(0xF148, strrchr(br_dir, '/') + 1, 0x29a9ff);	/* level-up */
		lv_obj_add_event_cb(b, br_up_cb, LV_EVENT_CLICKED, NULL);
		br_row0++;
	}
	for (int i = 0; i < br_dirs; i++, br_row0++) {
		b = br_row(0xF07B, br_name[i], 0xffc94a);			/* folder */
		lv_obj_add_event_cb(b, br_dir_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
	}
	for (int i = 0; i < br_count - br_dirs; i++) {
		b = br_row(0, base_name(br_name[br_dirs + i], name, sizeof(name)), 0);
		lv_obj_add_event_cb(b, br_pick, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
	}
	if (!br_count) {
		lv_obj_t *l = label(br_list, br_empty, f_small, MUTED);

		lv_obj_set_width(l, 400);
		lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	}
	lv_obj_scroll_to_y(br_list, 0, LV_ANIM_OFF);
	if (br_after)
		br_after();
}

/* the browser list (x 16..436, from y) in the app's last folder, else the stick's top */
static lv_obj_t *file_list(lv_obj_t *parent, int y, bool stick, const char *const *exts, char *saved,
			   lv_event_cb_t pick, void (*after)(void), const char *empty)
{
	DIR *d;

	br_list = lv_obj_create(parent);
	lv_obj_remove_style_all(br_list);
	lv_obj_set_pos(br_list, 16, y);
	lv_obj_set_size(br_list, 420, 484);
	lv_obj_set_flex_flow(br_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(br_list, LV_DIR_VER);
	br_exts = exts;
	br_pick = pick;
	br_after = after;
	br_empty = empty;
	br_saved = saved;
	snprintf(br_dir, sizeof(br_dir), "%s", USB_DIR);
	if (*saved && stick && (d = opendir(saved))) {
		closedir(d);
		snprintf(br_dir, sizeof(br_dir), "%s", saved);
	}
	if (stick)
		br_read();
	else
		br_count = br_dirs = 0;
	br_fill();
	return br_list;
}

/* Music playlist: the files of the folder a track was picked in */
static char *pl_path[MAX_ENTRIES], pl_dir[512];
static int pl_count, mu_cur = -1;

static GstElement *mu_pipe;
static lv_obj_t *mu_list, *mu_title, *mu_artist, *mu_info, *mu_bar, *mu_len, *mu_play;
static lv_timer_t *mu_timer;
static bool mu_playing, mu_seeking;	/* mu_seeking: the position slider is held */
/* the file browser lies over the car panel: shown by the folder key, hidden
 * 3 s after the last touch on it */
static lv_obj_t *mu_browser;
static uint32_t mu_br_hide_at;

static void mu_br_show(bool on)
{
	if (on) {
		lv_obj_remove_flag(mu_browser, LV_OBJ_FLAG_HIDDEN);
		mu_br_hide_at = tick_ms() + 3000;
	} else {
		lv_obj_add_flag(mu_browser, LV_OBJ_FLAG_HIDDEN);
	}
}

static void mu_br_touch(lv_event_t *e)
{
	(void)e;
	mu_br_hide_at = tick_ms() + 3000;
}

static void mu_br_toggle(lv_event_t *e)
{
	(void)e;
	mu_br_show(lv_obj_has_flag(mu_browser, LV_OBJ_FLAG_HIDDEN));
}

static const char *fmt_time(gint64 ns, char *b, size_t n)
{
	int s = ns > 0 ? (int)(ns / GST_SECOND) : 0;

	if (s >= 3600)
		snprintf(b, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(b, n, "%d:%02d", s / 60, s % 60);
	return b;
}

static void mu_set_play(bool playing)
{
	mu_playing = playing;
	play_icon(mu_play, playing);
}

/* the playing track, when its folder is shown */
static void mu_highlight(void)
{
	int row = mu_cur >= 0 && !strcmp(br_dir, pl_dir) ? br_row0 + mu_cur : -1;

	for (int i = 0; i < (int)lv_obj_get_child_count(br_list); i++) {
		lv_obj_t *b = lv_obj_get_child(br_list, i);

		if (i == row) {
			lv_obj_add_state(b, LV_STATE_CHECKED);
			lv_obj_scroll_to_view(b, LV_ANIM_ON);
		} else {
			lv_obj_remove_state(b, LV_STATE_CHECKED);
		}
	}
}

/*
 * Album art: the image in the tags (ID3 APIC: GST_TAG_IMAGE), else the first
 * JPEG in the track's folder (cover/folder/front preferred). Decoded once per
 * track straight into a 140x140 square (centre crop, nearest pixel): baseline
 * JPEG by TJPGD in its block callback, without a full-size buffer.
 * ponytail: no PNG (LVGL 9.2's modified lodepng crashed in
 * postProcessScanlines on an RGB PNG); add through lv_image_decoder if needed.
 */
#define ART 140
static uint32_t art_px[ART * ART];
static lv_image_dsc_t art_dsc = {
	.header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
		    .w = ART, .h = ART, .stride = ART * 4 },
	.data_size = sizeof(art_px), .data = (const uint8_t *)art_px,
};
static lv_obj_t *mu_art, *mu_art_none;
static bool mu_art_tag;			/* this track's tag image is shown */
static uint16_t art_sx[ART], art_sy[ART];	/* source column/row of each target pixel */

struct art_src { const uint8_t *p; size_t len, pos; };

/* the square crop of a w x h image, sampled at the centre of each target pixel */
static void art_map(unsigned w, unsigned h)
{
	unsigned side = w < h ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;

	for (int i = 0; i < ART; i++) {
		art_sx[i] = ox + (2 * i + 1) * side / (2 * ART);
		art_sy[i] = oy + (2 * i + 1) * side / (2 * ART);
	}
}

static size_t art_in(JDEC *jd, uint8_t *buf, size_t n)
{
	struct art_src *s = jd->device;

	if (n > s->len - s->pos)
		n = s->len - s->pos;
	if (buf)
		memcpy(buf, s->p + s->pos, n);
	s->pos += n;
	return n;
}

/* a decoded block (B, G, R bytes: LVGL's TJPGD): the target pixels whose
 * source lies in it */
static int art_out(JDEC *jd, void *bitmap, JRECT *r)
{
	const uint8_t *px = bitmap;
	unsigned bw = r->right - r->left + 1;
	int ty = 0, tx0 = 0;

	(void)jd;
	while (tx0 < ART && art_sx[tx0] < r->left)
		tx0++;
	while (ty < ART && art_sy[ty] < r->top)
		ty++;
	for (; ty < ART && art_sy[ty] <= r->bottom; ty++)
		for (int tx = tx0; tx < ART && art_sx[tx] <= r->right; tx++) {
			const uint8_t *s = px + ((art_sy[ty] - r->top) * bw + art_sx[tx] - r->left) * 3;

			art_px[ty * ART + tx] = 0xff000000u | s[2] << 16 | s[1] << 8 | s[0];
		}
	return 1;
}

/* show an encoded image (baseline JPEG); false if it cannot be decoded */
static bool art_set(const uint8_t *data, size_t len)
{
	bool ok = false;

	if (len > 4 && data[0] == 0xff && data[1] == 0xd8) {
		static uint8_t work[4096];
		struct art_src src = { data, len, 0 };
		JDEC jd;

		if (jd_prepare(&jd, art_in, work, sizeof(work), &src) == JDR_OK) {
			art_map(jd.width, jd.height);
			ok = jd_decomp(&jd, art_out, 0) == JDR_OK;
		}
	}
	if (ok) {
		lv_image_cache_drop(&art_dsc);
		lv_image_set_src(mu_art, &art_dsc);
		lv_obj_remove_flag(mu_art, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(mu_art_none, LV_OBJ_FLAG_HIDDEN);
	}
	return ok;
}

static void art_clear(void)
{
	lv_obj_add_flag(mu_art, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(mu_art_none, LV_OBJ_FLAG_HIDDEN);
	mu_art_tag = false;
}

/* a cover image file next to the track */
static void art_from_folder(const char *track)
{
	char dir[512], path[800], best[256] = "";
	const char *slash = strrchr(track, '/');
	DIR *d;
	struct dirent *de;

	snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - track) : 0, track);
	if (!(d = opendir(dir)))
		return;
	while ((de = readdir(d))) {
		const char *dot = strrchr(de->d_name, '.');

		if (de->d_name[0] == '.' || !dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg")))
			continue;
		if (!*best || strcasestr(de->d_name, "cover") || strcasestr(de->d_name, "folder") ||
		    strcasestr(de->d_name, "front"))
			snprintf(best, sizeof(best), "%s", de->d_name);
	}
	closedir(d);
	if (*best) {
		FILE *f;
		long n;
		uint8_t *buf;

		snprintf(path, sizeof(path), "%s/%s", dir, best);
		if ((f = fopen(path, "rb"))) {
			fseek(f, 0, SEEK_END);
			n = ftell(f);
			rewind(f);
			if (n > 0 && n <= 4 * 1024 * 1024 && (buf = malloc(n))) {
				if (fread(buf, 1, n, f) == (size_t)n)
					art_set(buf, n);
				free(buf);
			}
			fclose(f);
		}
	}
}

static void mu_start(int i)
{
	char name[160], info[48];
	gchar *uri;

	if (!pl_count)
		return;
	mu_cur = (i % pl_count + pl_count) % pl_count;
	gst_element_set_state(mu_pipe, GST_STATE_READY);
	uri = gst_filename_to_uri(pl_path[mu_cur], NULL);
	g_object_set(mu_pipe, "uri", uri, NULL);
	g_free(uri);
	lv_label_set_text(mu_title, base_name(pl_path[mu_cur], name, sizeof(name)));
	lv_label_set_text(mu_artist, "");
	art_clear();
	art_from_folder(pl_path[mu_cur]);
	snprintf(info, sizeof(info), "%d / %d", mu_cur + 1, pl_count);
	lv_label_set_text(mu_info, info);
	lv_slider_set_value(mu_bar, 0, LV_ANIM_OFF);
	gst_element_set_state(mu_pipe, GST_STATE_PLAYING);
	mu_set_play(true);
	mu_highlight();
}

static void mu_tags(GstTagList *tags)
{
	gchar *title = NULL, *artist = NULL, *album = NULL;
	char line[200];
	GstSample *img = NULL;

	/* the embedded image wins over a folder image, decoded once */
	if (!mu_art_tag && (gst_tag_list_get_sample(tags, GST_TAG_IMAGE, &img) ||
			    gst_tag_list_get_sample(tags, GST_TAG_PREVIEW_IMAGE, &img))) {
		GstMapInfo m;
		GstBuffer *buf = gst_sample_get_buffer(img);

		if (buf && gst_buffer_map(buf, &m, GST_MAP_READ)) {
			mu_art_tag = art_set(m.data, m.size);
			gst_buffer_unmap(buf, &m);
		}
		gst_sample_unref(img);
	}

	/* set_text: only on a change; FLAC repeats its tags while playing (bitrate)
	 * and every new text restarts the title marquee */
	if (gst_tag_list_get_string(tags, GST_TAG_TITLE, &title) && *title)
		set_text(mu_title, title);
	gst_tag_list_get_string(tags, GST_TAG_ARTIST, &artist);
	gst_tag_list_get_string(tags, GST_TAG_ALBUM, &album);
	if (artist && album && *album)
		snprintf(line, sizeof(line), "%s  -  %s", artist, album);
	else
		snprintf(line, sizeof(line), "%s", artist ? artist : album ? album : "");
	if (*line)
		set_text(mu_artist, line);
	g_free(title);
	g_free(artist);
	g_free(album);
}

static void mu_tick(lv_timer_t *t)
{
	GstBus *bus = gst_element_get_bus(mu_pipe);
	GstMessage *m;
	gint64 pos = 0, len = 0;
	char b[16];

	(void)t;
	while ((m = gst_bus_pop(bus))) {
		if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS) {
			mu_start(mu_cur + 1);
		} else if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
			GError *e = NULL;

			gst_message_parse_error(m, &e, NULL);
			fprintf(stderr, "hz-ui: music: %s: %s\n", pl_path[mu_cur], e ? e->message : "?");
			g_clear_error(&e);
			gst_element_set_state(mu_pipe, GST_STATE_READY);
			lv_label_set_text(mu_artist, "Cannot play this file");
			mu_set_play(false);
		} else if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_TAG) {
			GstTagList *tags = NULL;

			gst_message_parse_tag(m, &tags);
			mu_tags(tags);
			gst_tag_list_unref(tags);
		}
		gst_message_unref(m);
	}
	gst_object_unref(bus);
	if (mu_browser && !lv_obj_has_flag(mu_browser, LV_OBJ_FLAG_HIDDEN) &&
	    (int32_t)(tick_ms() - mu_br_hide_at) > 0)
		mu_br_show(false);
	if (mu_cur < 0)
		return;
	gst_element_query_position(mu_pipe, GST_FORMAT_TIME, &pos);
	gst_element_query_duration(mu_pipe, GST_FORMAT_TIME, &len);
	if (!mu_seeking)
		lv_slider_set_value(mu_bar, len > 0 ? (int)(pos * 1000 / len) : 0, LV_ANIM_OFF);
	set_text(mu_len, fmt_time(len, b, sizeof(b)));
}

static void mu_button(lv_event_t *e)
{
	const char *cmd = lv_event_get_user_data(e);
	gint64 pos = 0;

	if (mu_cur < 0) {
		mu_start(0);
	} else if (!cmd) {	/* play/pause */
		gst_element_set_state(mu_pipe, mu_playing ? GST_STATE_PAUSED : GST_STATE_PLAYING);
		mu_set_play(!mu_playing);
	} else if (*cmd == 'n') {
		mu_start(mu_cur + 1);
	} else {		/* previous, or this one again after 3 s */
		gst_element_query_position(mu_pipe, GST_FORMAT_TIME, &pos);
		mu_start(pos > 3 * GST_SECOND ? mu_cur : mu_cur - 1);
	}
}

/* a track picked: its folder becomes the playlist */
/* position slider: seek on release (tap or drag) */
static void mu_seek_cb(lv_event_t *e)
{
	gint64 len = 0;

	if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
		mu_seeking = true;
		return;
	}
	mu_seeking = false;
	if (mu_cur >= 0 && gst_element_query_duration(mu_pipe, GST_FORMAT_TIME, &len) && len > 0)
		gst_element_seek_simple(mu_pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH,
					len / 1000 * lv_slider_get_value(mu_bar));
}

static void mu_pick(lv_event_t *e)
{
	char path[800];

	for (int i = 0; i < pl_count; i++)
		free(pl_path[i]);
	for (pl_count = 0; pl_count < br_count - br_dirs; pl_count++)
		pl_path[pl_count] = strdup(br_file(pl_count, path, sizeof(path)));
	snprintf(pl_dir, sizeof(pl_dir), "%s", br_dir);
	mu_start((int)(uintptr_t)lv_event_get_user_data(e));
}

static void mu_leave(lv_event_t *e)
{
	(void)e;
	if (mu_timer)
		lv_timer_delete(mu_timer);
	mu_timer = NULL;
	mu_browser = NULL;
	if (mu_pipe) {
		gst_element_set_state(mu_pipe, GST_STATE_NULL);
		gst_object_unref(mu_pipe);
	}
	mu_pipe = NULL;
}

/* the dark player card of BT Music */
static lv_obj_t *player_card(lv_obj_t *scr, int x, int w)
{
	lv_obj_t *card = lv_obj_create(scr);

	lv_obj_set_pos(card, x, 84);
	lv_obj_set_size(card, w, 484);
	lv_obj_set_style_radius(card, 28, 0);
	lv_obj_set_style_bg_color(card, lv_color_hex(0x111a2a), 0);
	lv_obj_set_style_bg_grad_color(card, lv_color_hex(0x04070d), 0);
	lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_border_color(card, lv_color_hex(0x2a5aa8), 0);
	lv_obj_set_style_border_width(card, 2, 0);
	lv_obj_set_style_pad_all(card, 0, 0);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	return card;
}

static void open_music(lv_event_t *e)
{
	static const char *const exts[] = { "mp3", "flac", "m4a", "aac", "wav", NULL };
	static char mu_saved[512];
	lv_obj_t *scr = page("Music"), *card, *box;
	GstElement *sink;
	uint32_t t0 = tick_ms(), t1, t2;
	bool stick = usb_mount();

	(void)e;
	ab_cmd("source sd\n");
	mu_cur = -1;
	pl_count = 0;
	t1 = tick_ms();
#ifdef HZ_VEHICLE
	vehicle_panel(scr);			/* as on the home view */
#endif
	mu_browser = lv_obj_create(scr);	/* over it: the file browser */
	lv_obj_remove_style_all(mu_browser);
	lv_obj_set_pos(mu_browser, 0, 64);
	lv_obj_set_size(mu_browser, 444, 536);
	lv_obj_set_style_bg_color(mu_browser, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(mu_browser, LV_OPA_COVER, 0);
	lv_obj_remove_flag(mu_browser, LV_OBJ_FLAG_SCROLLABLE);
	{
		lv_obj_t *k = lv_button_create(scr);	/* folder key in the header */

		lv_obj_set_size(k, 72, 48);
		lv_obj_set_pos(k, 940, 8);
		lv_obj_set_style_bg_color(k, lv_color_hex(0x2a2a38), 0);
		lv_obj_set_style_radius(k, 14, 0);
		lv_obj_set_style_shadow_width(k, 0, 0);
		lv_obj_center(label(k, fa(0xF07C), f_back, 0xffffff));	/* folder-open */
		lv_obj_add_event_cb(k, mu_br_toggle, LV_EVENT_CLICKED, NULL);
	}
	mu_list = file_list(mu_browser, 20, stick, exts, mu_saved, mu_pick, mu_highlight,
			    stick ? "No music (MP3, FLAC, M4A, WAV) or folders here."
				  : "Insert a USB stick with music (MP3, FLAC, M4A, WAV).");
	t2 = tick_ms();

	card = player_card(scr, 452, 556);
	box = lv_obj_create(card);
	lv_obj_set_size(box, 492, 172);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 40);
	lv_obj_set_style_radius(box, 30, 0);
	lv_obj_set_style_bg_color(box, lv_color_hex(0x05080f), 0);
	lv_obj_set_style_border_color(box, lv_color_hex(0x2f6fd6), 0);
	lv_obj_set_style_border_width(box, 2, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	/* album art (or a note) on the left, text on the right */
	mu_art_none = lv_obj_create(box);
	lv_obj_remove_style_all(mu_art_none);
	lv_obj_set_size(mu_art_none, ART, ART);
	lv_obj_align(mu_art_none, LV_ALIGN_LEFT_MID, 14, 0);
	lv_obj_set_style_radius(mu_art_none, 18, 0);
	lv_obj_set_style_bg_color(mu_art_none, lv_color_hex(0x16233a), 0);
	lv_obj_set_style_bg_opa(mu_art_none, LV_OPA_COVER, 0);
	lv_obj_center(label(mu_art_none, fa(0xF001), f_play, 0x2f6fd6));	/* music */
	mu_art = lv_image_create(box);
	lv_obj_align(mu_art, LV_ALIGN_LEFT_MID, 14, 0);
	lv_obj_add_flag(mu_art, LV_OBJ_FLAG_HIDDEN);
	mu_title = label(box, "Choose a track", f_track, 0xffffff);
	lv_obj_set_width(mu_title, 310);
	lv_obj_set_style_text_align(mu_title, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(mu_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
	lv_obj_set_height(mu_title, lv_font_get_line_height(f_track));
	lv_obj_set_style_anim_duration(mu_title, lv_anim_speed_clamped(25, 300, 30000), 0);
	lv_obj_set_style_bg_color(mu_title, lv_color_hex(0x05080f), 0);
	lv_obj_set_style_bg_opa(mu_title, LV_OPA_COVER, 0);
	lv_obj_align(mu_title, LV_ALIGN_LEFT_MID, 168, -18);
	mu_artist = label(box, "", f_small, TEXT);
	lv_obj_set_width(mu_artist, 310);
	lv_obj_set_style_text_align(mu_artist, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(mu_artist, LV_LABEL_LONG_DOT);
	lv_obj_set_height(mu_artist, lv_font_get_line_height(f_small));
	lv_obj_align(mu_artist, LV_ALIGN_BOTTOM_LEFT, 168, -40);
	mu_info = label(box, "", f_s17, MUTED);
	lv_obj_set_width(mu_info, 310);
	lv_obj_set_style_text_align(mu_info, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(mu_info, LV_ALIGN_BOTTOM_LEFT, 168, -14);

	mu_bar = lv_slider_create(card);	/* position: tap or drag to seek */
	lv_obj_set_size(mu_bar, 410, 12);
	lv_obj_align(mu_bar, LV_ALIGN_TOP_LEFT, 38, 239);
	lv_slider_set_range(mu_bar, 0, 1000);
	lv_obj_set_ext_click_area(mu_bar, 24);
	lv_obj_set_style_bg_color(mu_bar, lv_color_hex(0x2a3446), LV_PART_MAIN);
	lv_obj_set_style_bg_color(mu_bar, lv_color_hex(0x29a9ff), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(mu_bar, lv_color_white(), LV_PART_KNOB);
	lv_obj_set_style_pad_all(mu_bar, 5, LV_PART_KNOB);	/* knob 22 px */
	lv_obj_add_event_cb(mu_bar, mu_seek_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(mu_bar, mu_seek_cb, LV_EVENT_RELEASED, NULL);
	mu_len = label(card, "0:00", f_s17, MUTED);
	lv_obj_align(mu_len, LV_ALIGN_TOP_RIGHT, -32, 230);

	btm_key(card, 0xF049, -130, 76, false, mu_button, "prev");
	mu_play = btm_key(card, 0xF04B, 0, 96, true, mu_button, NULL);
	btm_key(card, 0xF050, 130, 76, false, mu_button, "next");

	gst_init(NULL, NULL);
	mu_pipe = gst_element_factory_make("playbin", NULL);
	sink = gst_element_factory_make("alsasink", NULL);
	if (mu_pipe && sink)
		g_object_set(mu_pipe, "audio-sink", sink, "flags", 0x2 /* audio only */, NULL);
	if (!mu_pipe) {
		lv_label_set_text(mu_artist, "GStreamer playbin missing");
	} else {
		mu_timer = lv_timer_create(mu_tick, 500, NULL);
		lv_obj_add_event_cb(scr, mu_leave, LV_EVENT_SCREEN_UNLOAD_START, NULL);
	}
	mu_playing = false;
	lv_obj_add_event_cb(mu_list, mu_br_touch, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(mu_list, mu_br_touch, LV_EVENT_SCROLL, NULL);
	mu_br_show(true);			/* open with the browser: pick something */
	fprintf(stderr, "hz-ui: music: %d entries, mount %u ms, list %u ms, player %u ms\n",
		br_count, t1 - t0, t2 - t1, tick_ms() - t2);
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}

/* ------------------------------------------------ video */
/*
 * Films (MP4/MOV, H.264) from the USB stick: Cedrus (v4l2slh264dec) to
 * kmssink on the mixer's video plane below the UI plane, the first audio
 * track through decodebin (AAC: faad) to ALSA; about 20% CPU. While a film
 * plays the UI shows a transparent screen; a tap brings up a control bar
 * (back, play/pause, time, seek) that hides after 4 s. No deinterlacing
 * (too heavy for the C906).
 *
 * Not playbin or decodebin for the video: the decoder decides at the first
 * SPS whether it may hand its buffers on (GstVideoMeta downstream) and
 * otherwise copies every frame out of uncached CMA memory, ~80% CPU for a
 * 720x436 film. Decodebin links the decoder to the sink only afterwards
 * (and playsink drops the meta), so the decoder is linked from the start.
 */
/*
 * 64 MB RAM: qtdemux already holds a 2 h film's sample tables (~10 MB), and
 * after a seek the default queues (10 MB each) refilled while the decoder
 * restarted: one or two seeks and the OOM killer ended hz-ui.
 */
#define VI_QUEUE "max-size-bytes=1048576 max-size-buffers=100 max-size-time=0"

static GstElement *vi_pipe;
static lv_obj_t *vi_list_scr, *vi_scr, *vi_bar, *vi_play, *vi_time, *vi_seek, *vi_msg, *vi_audio_btn;
static lv_timer_t *vi_timer;
static uint32_t vi_hide_at;
static bool vi_playing, vi_seeking;
/* audio tracks: qtdemux (patched, HZ_QTDEMUX_FIRST_TRACKS) reads only track
 * vi_audio and posts the languages of all ("hz-audio-tracks") */
static char vi_path[800];
static int vi_audio, vi_audio_count;
static char vi_langs[64];
/* tracks skipped in a row because their codec has no decoder (e.g. DTS) */
static int vi_skipped;

static void vi_show_bar(bool on)
{
	if (on) {
		lv_obj_remove_flag(vi_bar, LV_OBJ_FLAG_HIDDEN);
		vi_hide_at = tick_ms() + 4000;
	} else {
		lv_obj_add_flag(vi_bar, LV_OBJ_FLAG_HIDDEN);
	}
}

static void vi_stop(void)
{
	if (vi_timer)
		lv_timer_delete(vi_timer);
	vi_timer = NULL;
	if (vi_pipe) {
		gst_element_set_state(vi_pipe, GST_STATE_NULL);
		gst_object_unref(vi_pipe);
	}
	vi_pipe = NULL;
}

/* back to the list (end of the film, an error or the back key) */
static void vi_exit(const char *msg)
{
	vi_stop();
	if (msg)
		lv_label_set_text(vi_msg, msg);
	lv_screen_load(vi_list_scr);
	lv_obj_delete_async(vi_scr);
	vi_scr = NULL;
}

static void vi_audio_label(void);
static void vi_audio_cb(lv_event_t *e);

static void vi_tick(lv_timer_t *t)
{
	GstBus *bus = gst_element_get_bus(vi_pipe);
	GstMessage *m;
	gint64 pos = 0, len = 0;
	char a[16], b[16], line[40];
	bool no_codec = false;

	(void)t;
	while ((m = gst_bus_pop(bus))) {
		GstMessageType type = GST_MESSAGE_TYPE(m);

		if (type == GST_MESSAGE_ERROR) {
			GError *e = NULL;

			gst_message_parse_error(m, &e, NULL);
			fprintf(stderr, "hz-ui: video: %s\n", e ? e->message : "?");
			no_codec = e && (g_error_matches(e, GST_CORE_ERROR, GST_CORE_ERROR_MISSING_PLUGIN) ||
					 g_error_matches(e, GST_STREAM_ERROR, GST_STREAM_ERROR_CODEC_NOT_FOUND));
			g_clear_error(&e);
		} else if (type == GST_MESSAGE_ELEMENT &&
			   gst_message_has_name(m, "hz-audio-tracks")) {
			const GstStructure *st = gst_message_get_structure(m);
			guint n = 0;

			gst_structure_get_uint(st, "count", &n);
			snprintf(vi_langs, sizeof(vi_langs), "%s",
				 gst_structure_get_string(st, "languages") ?: "");
			vi_audio_count = n;
			vi_audio_label();
		}
		gst_message_unref(m);
		/* an audio track without a decoder: the next track, not the end */
		if (no_codec && vi_skipped < vi_audio_count - 1) {
			gst_object_unref(bus);
			vi_skipped++;
			fprintf(stderr, "hz-ui: video: audio track %d not supported, next\n", vi_audio + 1);
			vi_audio_cb(NULL);
			return;
		}
		if (type == GST_MESSAGE_EOS || type == GST_MESSAGE_ERROR) {
			gst_object_unref(bus);
			vi_exit(type == GST_MESSAGE_ERROR ? "Cannot play this film." : NULL);
			return;
		}
	}
	gst_object_unref(bus);
	if (!vi_seeking && gst_element_query_position(vi_pipe, GST_FORMAT_TIME, &pos) &&
	    gst_element_query_duration(vi_pipe, GST_FORMAT_TIME, &len) && len > 0) {
		lv_slider_set_value(vi_seek, (int)(pos * 1000 / len), LV_ANIM_OFF);
		snprintf(line, sizeof(line), "%s / %s", fmt_time(pos, a, sizeof(a)), fmt_time(len, b, sizeof(b)));
		set_text(vi_time, line);
	}
	if (vi_playing && !lv_obj_has_flag(vi_bar, LV_OBJ_FLAG_HIDDEN) &&
	    (int32_t)(tick_ms() - vi_hide_at) > 0)
		vi_show_bar(false);
}

static void vi_tap(lv_event_t *e)
{
	(void)e;
	vi_show_bar(lv_obj_has_flag(vi_bar, LV_OBJ_FLAG_HIDDEN));
}

static void vi_back(lv_event_t *e)
{
	(void)e;
	vi_exit(NULL);
}

static void vi_play_cb(lv_event_t *e)
{
	(void)e;
	vi_playing = !vi_playing;
	gst_element_set_state(vi_pipe, vi_playing ? GST_STATE_PLAYING : GST_STATE_PAUSED);
	lv_label_set_text(lv_obj_get_child(vi_play, 0), fa(vi_playing ? 0xF04C : 0xF04B));
	vi_show_bar(true);
}

static void vi_seek_cb(lv_event_t *e)
{
	gint64 len = 0;

	if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
		vi_seeking = true;
	} else {
		vi_seeking = false;
		if (gst_element_query_duration(vi_pipe, GST_FORMAT_TIME, &len) && len > 0)
			gst_element_seek_simple(vi_pipe, GST_FORMAT_TIME,
						GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
						len / 1000 * lv_slider_get_value(vi_seek));
	}
	vi_show_bar(true);
}

/* the language of the current track on the audio key, hidden with one track */
static void vi_audio_label(void)
{
	char lang[8] = "";
	const char *p = vi_langs;

	for (int i = 0; i < vi_audio && p; i++)
		if ((p = strchr(p, ',')))
			p++;
	if (p)
		snprintf(lang, sizeof(lang), "%.3s", p);
	for (char *c = lang; *c; c++)
		*c = (char)toupper((unsigned char)*c);
	lv_label_set_text(lv_obj_get_child(vi_audio_btn, 0), *lang ? lang : "?");
	if (vi_audio_count > 1)
		lv_obj_remove_flag(vi_audio_btn, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(vi_audio_btn, LV_OBJ_FLAG_HIDDEN);
}

static GstElement *vi_pipeline(const char *path, int audio, char *err_text, size_t n)
{
	GError *err = NULL;
	GstElement *pipe, *src;
	char track[12];

	/* read by qtdemux when it parses the moov (patch: only this audio track) */
	snprintf(track, sizeof(track), "%d", audio);
	g_setenv("HZ_QTDEMUX_AUDIO_TRACK", track, TRUE);
	pipe = gst_parse_launch("filesrc name=src ! qtdemux name=d "
				"d.video_0 ! queue " VI_QUEUE " ! h264parse ! v4l2slh264dec ! kmssink "
				"d.audio_0 ! queue " VI_QUEUE " ! decodebin ! audioconvert ! audioresample ! alsasink",
				&err);
	if (!pipe) {
		snprintf(err_text, n, "%s", err ? err->message : "Cannot build the video pipeline.");
		g_clear_error(&err);
		return NULL;
	}
	g_clear_error(&err);	/* a warning, if any */
	src = gst_bin_get_by_name(GST_BIN(pipe), "src");
	g_object_set(src, "location", path, NULL);
	gst_object_unref(src);
	return pipe;
}

/* next audio track: a new pipeline at the same position (qtdemux holds only
 * one audio track's tables) */
static void vi_audio_cb(lv_event_t *e)
{
	gint64 pos = 0;
	char err[96];

	if (e)			/* the user's choice, not a skip */
		vi_skipped = 0;
	if (vi_audio_count < 2)
		return;
	gst_element_query_position(vi_pipe, GST_FORMAT_TIME, &pos);
	vi_audio = (vi_audio + 1) % vi_audio_count;
	vi_audio_label();
	lv_refr_now(NULL);
	gst_element_set_state(vi_pipe, GST_STATE_NULL);
	gst_object_unref(vi_pipe);
	vi_pipe = vi_pipeline(vi_path, vi_audio, err, sizeof(err));
	if (!vi_pipe) {
		vi_exit(err);
		return;
	}
	/* preroll (reads the moov, ~1 s for a 2 h film), then back to pos */
	gst_element_set_state(vi_pipe, GST_STATE_PAUSED);
	gst_element_get_state(vi_pipe, NULL, NULL, 10 * GST_SECOND);
	gst_element_seek_simple(vi_pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, pos);
	gst_element_set_state(vi_pipe, vi_playing ? GST_STATE_PLAYING : GST_STATE_PAUSED);
	vi_show_bar(true);
}

static void vi_start(int i)
{
	char err[96];
	lv_obj_t *b;

	br_file(i, vi_path, sizeof(vi_path));
	vi_audio = 0;
	vi_skipped = 0;
	vi_audio_count = 0;
	*vi_langs = 0;
	vi_pipe = vi_pipeline(vi_path, 0, err, sizeof(err));
	if (!vi_pipe) {
		lv_label_set_text(vi_msg, err);
		return;
	}

	vi_scr = lv_obj_create(NULL);
	lv_obj_remove_style_all(vi_scr);
	lv_obj_set_style_bg_opa(vi_scr, LV_OPA_TRANSP, 0);	/* the film */
	lv_obj_remove_flag(vi_scr, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(vi_scr, vi_tap, LV_EVENT_CLICKED, NULL);

	vi_bar = lv_obj_create(vi_scr);
	lv_obj_remove_style_all(vi_bar);
	lv_obj_set_size(vi_bar, 1024, 112);
	lv_obj_align(vi_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_set_style_bg_color(vi_bar, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(vi_bar, LV_OPA_70, 0);
	lv_obj_remove_flag(vi_bar, LV_OBJ_FLAG_SCROLLABLE);
	b = round_button(vi_bar, 72, 0xF053);	/* back */
	lv_obj_align(b, LV_ALIGN_LEFT_MID, 24, 0);
	lv_obj_add_event_cb(b, vi_back, LV_EVENT_CLICKED, NULL);
	vi_play = round_button(vi_bar, 72, 0xF04C);
	lv_obj_align(vi_play, LV_ALIGN_LEFT_MID, 112, 0);
	lv_obj_add_event_cb(vi_play, vi_play_cb, LV_EVENT_CLICKED, NULL);
	vi_audio_btn = lv_button_create(vi_bar);	/* audio track: language code */
	lv_obj_remove_style_all(vi_audio_btn);
	lv_obj_set_size(vi_audio_btn, 92, 56);
	lv_obj_align(vi_audio_btn, LV_ALIGN_LEFT_MID, 200, 0);
	lv_obj_set_style_radius(vi_audio_btn, 28, 0);
	lv_obj_set_style_bg_color(vi_audio_btn, lv_color_hex(0x202020), 0);
	lv_obj_set_style_bg_opa(vi_audio_btn, LV_OPA_80, 0);
	lv_obj_set_style_bg_color(vi_audio_btn, lv_color_hex(0x505050), LV_STATE_PRESSED);
	lv_obj_set_style_border_color(vi_audio_btn, lv_color_white(), 0);
	lv_obj_set_style_border_width(vi_audio_btn, 2, 0);
	lv_obj_set_style_border_opa(vi_audio_btn, LV_OPA_60, 0);
	lv_obj_center(label(vi_audio_btn, "", f_s22, 0xffffff));
	lv_obj_add_event_cb(vi_audio_btn, vi_audio_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(vi_audio_btn, LV_OBJ_FLAG_HIDDEN);
	vi_seek = lv_slider_create(vi_bar);
	lv_obj_set_size(vi_seek, 470, 10);
	lv_obj_align(vi_seek, LV_ALIGN_LEFT_MID, 316, 0);
	lv_slider_set_range(vi_seek, 0, 1000);
	lv_obj_set_ext_click_area(vi_seek, 30);
	lv_obj_set_style_bg_color(vi_seek, lv_color_hex(0x2a3446), LV_PART_MAIN);
	lv_obj_set_style_bg_color(vi_seek, lv_color_hex(0x29a9ff), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(vi_seek, lv_color_white(), LV_PART_KNOB);
	lv_obj_add_event_cb(vi_seek, vi_seek_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(vi_seek, vi_seek_cb, LV_EVENT_RELEASED, NULL);
	vi_time = label(vi_bar, "0:00 / 0:00", f_small, 0xffffff);
	lv_obj_align(vi_time, LV_ALIGN_RIGHT_MID, -24, 0);

	lv_screen_load(vi_scr);
	gst_element_set_state(vi_pipe, GST_STATE_PLAYING);
	vi_playing = true;
	vi_seeking = false;
	vi_show_bar(true);
	vi_timer = lv_timer_create(vi_tick, 250, NULL);
}

static void vi_pick(lv_event_t *e)
{
	if (!vi_pipe)
		vi_start((int)(uintptr_t)lv_event_get_user_data(e));
}

static void open_video(lv_event_t *e)
{
	static const char *const exts[] = { "mp4", "m4v", "mov", NULL };
	static char vi_saved[512];
	lv_obj_t *scr = page("Video"), *card;
	bool stick = usb_mount();

	(void)e;
	ab_cmd("source sd\n");
	file_list(scr, 84, stick, exts, vi_saved, vi_pick, NULL,
		  stick ? "No films (MP4, MOV with H.264) or folders here."
			: "Insert a USB stick with films (MP4, MOV with H.264).");
	card = player_card(scr, 452, 556);
	lv_obj_center(label(card, fa(0xF008), f_play, 0x29a9ff));	/* film */
	lv_obj_align(lv_obj_get_child(card, 0), LV_ALIGN_CENTER, 0, -60);
	vi_msg = label(card, "Choose a film. During playback, tap the\npicture for the controls.",
		       f_small, MUTED);
	lv_obj_set_style_text_align(vi_msg, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(vi_msg, LV_ALIGN_CENTER, 0, 30);
	gst_init(NULL, NULL);
	vi_list_scr = scr;
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}

/* ------------------------------------------------ dashboard */
/* the instrument cluster (dashboard.c) below the header, fed from vehicled */
#ifdef HZ_VEHICLE
static lv_timer_t *db_timer;

static void db_tick(lv_timer_t *t)
{
	bool c = file_get(VEHICLE_STATE, "connected", 0) == 1;
	bool flash = lv_tick_get() / 500 % 2 == 0;

	(void)t;
	dashboard_set_speed(c ? file_get(VEHICLE_STATE, "speed_kph", -1) : -1);
	dashboard_set_rpm(c ? file_get(VEHICLE_STATE, "engine_rpm", -1) : -1);
	dashboard_set_fuel(c ? file_get(VEHICLE_STATE, "fuel_percent", 0) : 0);
	dashboard_set_temperature(c ? file_get(VEHICLE_STATE, "coolant_c", 50) : 50);
	dashboard_set_left_indicator(c && file_get(VEHICLE_STATE, "turn_left", 0) == 1 && flash);
	dashboard_set_right_indicator(c && file_get(VEHICLE_STATE, "turn_right", 0) == 1 && flash);
	dashboard_set_highbeam(c && file_get(VEHICLE_STATE, "lights", 0) == 2);
	dashboard_set_lowbeam(c && file_get(VEHICLE_STATE, "lights", 0) == 1);
	dashboard_set_gear(c ? file_get(VEHICLE_STATE, "manual_gear", -1) : -1);
	dashboard_set_odometer(c ? file_get(VEHICLE_STATE, "odometer_km", -1) : -1);
}

static void db_gone(lv_event_t *e)
{
	(void)e;
	lv_timer_delete(db_timer);
	db_timer = NULL;
}

static void open_dashboard(lv_event_t *e)
{
	lv_obj_t *scr = page("Dashboard"), *area = lv_obj_create(scr);

	(void)e;
	lv_obj_remove_style_all(area);
	lv_obj_set_pos(area, 0, 64);
	lv_obj_set_size(area, 1024, 536);
	lv_obj_remove_flag(area, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	dashboard_create(area);
	db_timer = lv_timer_create(db_tick, 150, NULL);
	lv_obj_add_event_cb(area, db_gone, LV_EVENT_DELETE, NULL);
	db_tick(NULL);
	lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, SLIDE_MS, 0, false);
}
#endif

static const struct {
	const char *name;
	uint32_t icon, col;
	lv_event_cb_t open;
} tiles[] = {
#ifdef HZ_VEHICLE
	{ "Dashboard", 0xF0E4, 0xff9500, open_dashboard },		/* dashboard */
#endif
	{ "Music", 0xF001, 0xaf52de, open_music },		/* music */
	{ "Video", 0xF04B, 0xeb2846, open_video },		/* play */
	{ "BT Music", 0xF293, 0x30b0c7, open_bt_music },	/* bluetooth */
#ifdef HZ_AA
	{ "Android Auto", 0xF1B9, 0x34c759, open_android_auto },	/* car */
#endif
	{ "Settings", 0xF013, 0x1e82ff, open_settings },	/* cog */
};

static void clock_tick(lv_timer_t *t)
{
	time_t now = time(NULL);
	struct tm tm;

	(void)t;
	localtime_r(&now, &tm);
	/* no RTC: the clock is only shown once something has set it */
	if (tm.tm_year + 1900 >= 2025)
		lv_label_set_text_fmt(clock_lbl, "%02d:%02d", tm.tm_hour, tm.tm_min);
	else
		lv_label_set_text(clock_lbl, "--:--");
}

/*
 * New-phone confirmation: ab5301b holds an unknown phone ("bt pending") and
 * disconnects it after 30 s unless allowed here.
 */
static lv_obj_t *pair_dlg, *pair_left;

static void pair_answer(lv_event_t *e)
{
	char reply[64];

	ab_request(lv_event_get_user_data(e), reply, sizeof(reply));
	lv_obj_delete(pair_dlg);
	pair_dlg = NULL;
	if (s_cur == C_PHONES)		/* list the new phone (reselect checks the page) */
		lv_async_call(reselect, (void *)(uintptr_t)C_PHONES);
}

static lv_obj_t *dlg_button(lv_obj_t *box, const char *txt, uint32_t col, const char *req)
{
	lv_obj_t *b = lv_button_create(box);

	lv_obj_set_size(b, 200, 60);
	lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
	lv_obj_set_style_radius(b, 12, 0);
	lv_obj_center(label(b, txt, f_text, TEXT));
	lv_obj_add_event_cb(b, pair_answer, LV_EVENT_CLICKED, (void *)req);
	return b;
}

static void pair_tick(lv_timer_t *t)
{
	char reply[160], addr[18] = "", name[64] = "";
	int left = 0;
	lv_obj_t *box, *o;

	(void)t;
	if (ab_request("bt pending\n", reply, sizeof(reply)) ||
	    sscanf(reply, "OK address=%17[0-9A-Fa-f]\tseconds=%d\tname=%63[^\n]", addr, &left, name) < 2) {
		if (pair_dlg) {
			lv_obj_delete(pair_dlg);	/* answered, timed out or gone */
			pair_dlg = NULL;
		}
		return;
	}
	if (!pair_dlg) {
		pair_dlg = lv_obj_create(lv_layer_top());	/* dimmed, blocks the UI below */
		lv_obj_remove_style_all(pair_dlg);
		lv_obj_set_size(pair_dlg, 1024, 600);
		lv_obj_set_style_bg_color(pair_dlg, lv_color_black(), 0);
		lv_obj_set_style_bg_opa(pair_dlg, LV_OPA_70, 0);
		lv_obj_add_flag(pair_dlg, LV_OBJ_FLAG_CLICKABLE);

		box = lv_obj_create(pair_dlg);
		lv_obj_set_size(box, 600, 340);
		lv_obj_center(box);
		lv_obj_set_style_bg_color(box, lv_color_hex(0x202020), 0);
		lv_obj_set_style_border_color(box, lv_color_hex(LINE), 0);
		lv_obj_set_style_radius(box, 16, 0);
		lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_align(label(box, fa(0xF10B), f_back, TEXT), LV_ALIGN_TOP_MID, 0, 4);
		lv_obj_align(label(box, "Allow this phone?", f_title, TEXT), LV_ALIGN_TOP_MID, 0, 44);
		o = label(box, *name ? name : "Unknown phone", f_text, TEXT);
		lv_obj_align(o, LV_ALIGN_TOP_MID, 0, 98);
		lv_obj_align(label(box, fmt_addr(addr), f_small, MUTED), LV_ALIGN_TOP_MID, 0, 134);
		pair_left = label(box, "", f_s17, MUTED);
		lv_obj_align(pair_left, LV_ALIGN_TOP_MID, 0, 172);
		lv_obj_align(dlg_button(box, "Reject", 0x505050, "bt deny\n"), LV_ALIGN_BOTTOM_LEFT, 30, -10);
		lv_obj_align(dlg_button(box, "Allow", 0x1e82ff, "bt allow\n"), LV_ALIGN_BOTTOM_RIGHT, -30, -10);
	}
	lv_label_set_text_fmt(pair_left, "Paired over Bluetooth. Disconnected in %d s unless allowed.", left);
}

static void build_home(void)
{
	/* app tiles, 3 x 2, centered in the area right of the vehicle */
	/* 3 x 3 grid (6 apps so far, the last row is free) */
	const int size = 104, gx = 80, gy = 24, lh = 40, cols = 3, rows = 3;
#ifdef HZ_VEHICLE
	const int x0 = 360 + (664 - (cols * size + (cols - 1) * gx)) / 2;
#else
	const int x0 = (1024 - (cols * size + (cols - 1) * gx)) / 2;	/* full width */
#endif
	const int y0 = 64 + (536 - (rows * (size + lh) + (rows - 1) * gy)) / 2;

	home = screen();
	header(home, "Home");
	clock_lbl = label(home, "--:--", f_text, TEXT);
	lv_obj_align(clock_lbl, LV_ALIGN_TOP_RIGHT, -24, 18);
#ifdef HZ_VEHICLE
	vehicle_panel(home);
#endif

	for (unsigned i = 0; i < sizeof(tiles) / sizeof(tiles[0]); i++) {
		int x = x0 + (i % cols) * (size + gx), y = y0 + (i / cols) * (size + lh + gy);
		lv_obj_t *cell = lv_obj_create(home), *b, *disc, *name;

		lv_obj_remove_style_all(cell);
		lv_obj_set_size(cell, size + gx, size + lh);
		lv_obj_set_pos(cell, x - gx / 2, y);

		b = lv_button_create(cell);
		lv_obj_set_size(b, size, size);
		lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 0);
		lv_obj_set_style_radius(b, size / 4, 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(tiles[i].col), 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_style_transform_scale(b, 235, LV_STATE_PRESSED);
		lv_obj_set_style_transform_pivot_x(b, size / 2, 0);
		lv_obj_set_style_transform_pivot_y(b, size / 2, 0);

		disc = lv_obj_create(b);
		lv_obj_remove_style_all(disc);
		lv_obj_set_size(disc, size * 2 / 3, size * 2 / 3);
		lv_obj_center(disc);
		lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(disc, lv_color_white(), 0);
		lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
		lv_obj_remove_flag(disc, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_center(label(disc, fa(tiles[i].icon), f_tile, tiles[i].col));

		name = label(cell, tiles[i].name, f_small, TEXT);
		lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, 0);
		lv_obj_add_event_cb(b, tiles[i].open, LV_EVENT_CLICKED, (void *)tiles[i].name);
	}
	lv_timer_create(clock_tick, 1000, NULL);
	clock_tick(NULL);
	lv_timer_create(pair_tick, 1000, NULL);
	pic_load();		/* picture adjustment (TCON CEU) */
#ifdef HZ_VEHICLE
	lv_timer_create(night_tick, 1000, NULL);
	pdc_build();
#endif
#ifdef HZ_AA
	aa_build();
	lv_timer_create(aa_poll, 200, NULL);
	/* a receiver left over from a previous hz-ui (restart, crash) would
	 * hold the phone and run next to a new one from the tile */
	if (proc_running("aa-headunit")) {
		run("killall -INT aa-headunit 2>/dev/null");
		ab_cmd("bluetooth off\n");
	}
#endif
	lv_screen_load(home);
}

/* ------------------------------------------------------- benchmark */
/*
 * "hz-ui transition": the Home -> Settings slide with forced refreshes;
 * frame time split into LVGL rendering and the fbdev flush (copy into
 * /dev/fb0), plus the raw copy speed into RAM and into the framebuffer.
 */
static lv_display_flush_cb_t real_flush;
static uint64_t flush_us;
static unsigned flushes;

static uint64_t now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

static void timed_flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
	uint64_t t0 = now_us();

	real_flush(disp, area, px);
	flush_us += now_us() - t0;
	flushes++;
}

/* MB/s of a full-frame memcpy into dst (10 frames) */
static unsigned copy_speed(void *dst, const void *src, size_t len)
{
	uint64_t t0 = now_us();

	for (int i = 0; i < 10; i++)
		memcpy(dst, src, len);
	return (unsigned)(10ull * len / (now_us() - t0 + 1));
}

static void benchmark(lv_display_t *disp)
{
	const size_t len = 1024 * 600 * 4;
	uint64_t t0, last, worst = 0, frames = 0, total;
	unsigned before;
	void *ram = malloc(len), *ram2 = malloc(len), *fb;
	int fd;

	real_flush = disp->flush_cb;
	disp->flush_cb = timed_flush;
	lv_refr_now(disp);
	open_settings(NULL);			/* starts the 250 ms slide */
	flush_us = 0;
	t0 = last = now_us();
	/* only while the slide runs, only frames that drew something */
	while (lv_anim_count_running()) {
		before = flushes;
		lv_timer_handler();
		lv_refr_now(disp);
		if (flushes != before) {
			if (now_us() - last > worst)
				worst = now_us() - last;
			frames++;
		}
		last = now_us();
	}
	total = now_us() - t0;
	if (!frames)
		frames = 1;
	printf("transition: %llu frames in %llu ms (%.0f fps), worst frame %llu ms\n",
	       (unsigned long long)frames, (unsigned long long)total / 1000,
	       frames * 1e6 / total, (unsigned long long)worst / 1000);
	printf("per frame: %.1f ms render, %.1f ms flush (copy to /dev/fb0)\n",
	       (total - flush_us) / 1000.0 / frames, flush_us / 1000.0 / frames);

	fd = open("/dev/fb0", O_RDWR);
	fb = fd < 0 ? MAP_FAILED : mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (ram && ram2 && fb != MAP_FAILED) {
		memset(ram, 0x55, len);
		printf("memcpy 2.4 MB frame: RAM -> RAM %u MB/s, RAM -> fb0 %u MB/s\n",
		       copy_speed(ram2, ram, len), copy_speed(fb, ram, len));
	}
	if (fb != MAP_FAILED)
		munmap(fb, len);
	if (fd >= 0)
		close(fd);
	free(ram);
	free(ram2);
}

/* ------------------------------------------------------------ main */

/* FreeType with the font's own hinting: sharp text, like the Tina UI */
static lv_font_t *ttf(const char *file, int size)
{
	char path[128];

	snprintf(path, sizeof(path), SHARE "%s", file);
	return lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, size,
				       LV_FREETYPE_FONT_STYLE_NORMAL);
}

/* the touch screen: an event device named like "Goodix ..." */
static int find_touch(char *path, size_t len)
{
	for (int i = 0; i < 32; i++) {
		char name[128] = "";
		int fd;

		snprintf(path, len, "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		close(fd);
		if (strcasestr(name, "goodix") || strcasestr(name, "touch"))
			return 0;
	}
	return -1;
}

int main(int argc, char **argv)
{
	char path[32];
	lv_display_t *disp;

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	lv_init();
	lv_tick_set_cb(tick_ms);
	disp = lv_linux_fbdev_create();
	if (!disp) {
		fprintf(stderr, "hz-ui: no frame buffer\n");
		return 1;
	}
	lv_linux_fbdev_set_file(disp, "/dev/fb0");
	/* ARGB8888 fbdev: transparent pixels show the video plane below */
	lv_display_set_color_format(disp, LV_COLOR_FORMAT_ARGB8888);
	ui_disp = disp;
	if (!find_touch(path, sizeof(path))) {
		snprintf(touch_path, sizeof(touch_path), "%s", path);
		touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, path);
		lv_indev_set_display(touch, disp);
	} else
		fprintf(stderr, "hz-ui: no touch screen\n");

	f_text = ttf("NotoSans-Regular.ttf", 24);
	f_title = ttf("NotoSans-Regular.ttf", 28);
	f_small = ttf("NotoSans-Regular.ttf", 20);
	f_tile = ttf("fontawesome-webfont.ttf", 34);
	f_back = ttf("fontawesome-webfont.ttf", 26);
	f_s22 = ttf("NotoSans-Regular.ttf", 22);
	f_s17 = ttf("NotoSans-Regular.ttf", 17);
	f_track = ttf("NotoSans-Regular.ttf", 44);
	f_play = ttf("fontawesome-webfont.ttf", 45);
	f_skip = ttf("fontawesome-webfont.ttf", 30);
	f_play_s = ttf("fontawesome-webfont.ttf", 34);
	f_skip_s = ttf("fontawesome-webfont.ttf", 22);
	if (!f_text || !f_title || !f_small || !f_tile || !f_back || !f_s22 || !f_s17 ||
	    !f_track || !f_play || !f_skip || !f_play_s || !f_skip_s) {
		fprintf(stderr, "hz-ui: cannot load the fonts from %s\n", SHARE);
		return 1;
	}
	bl_day = file_get(UI_CONF, "brightness", 255);
	bl_dimmed = file_get(UI_CONF, "dimmed_brightness", 64);
	bl_day = bl_day < 16 ? 16 : bl_day > 255 ? 255 : bl_day;
	bl_dimmed = bl_dimmed < 16 ? 16 : bl_dimmed > 255 ? 255 : bl_dimmed;
#ifdef HZ_VEHICLE
	bl_night = read_int(VEHICLE_NIGHT, 0) == 1;
#endif
	bl_apply();
	build_home();
	if (argc > 1 && !strcmp(argv[1], "transition")) {
		benchmark(disp);
		return 0;
	}

	while (!quit) {
		uint32_t d = lv_timer_handler();

		usleep((d > 0 && d < 20 ? d : 5) * 1000);
	}
	return 0;
}
