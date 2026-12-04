/*
 * H.264 sink on mainline Linux (HZ-B500): GStreamer with the Cedrus stateless
 * decoder (v4l2slh264dec) and kmssink on the display mixer's video plane.
 * Same C interface as the Tina CedarC sink (cedar_sink.h), so the Rust side
 * is unchanged.
 *
 *   appsrc ! h264parse ! v4l2slh264dec ! videocrop ! kmssink
 *
 * The DRM device is opened here and handed to kmssink, so this process stays
 * DRM master and keeps the planes ordered: the video plane below the UI
 * (fbdev, ARGB8888) plane, which hz-ui makes transparent over the video.
 */
#define _GNU_SOURCE
#include "cedar_sink.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>

struct aa_cedar {
	GstElement *pipeline, *src;
	GstBus *bus;
	int drm;
	uint32_t video_plane, ui_plane;
	size_t max_packet;
	volatile int faulted, failed;	/* failed: set on a streaming thread */
};

static int fail(char *error, size_t size, const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	vsnprintf(error, size, fmt, args);
	va_end(args);
	return -1;
}

static uint64_t plane_prop(int fd, uint32_t plane, const char *name, uint32_t *id)
{
	drmModeObjectProperties *props = drmModeObjectGetProperties(fd, plane, DRM_MODE_OBJECT_PLANE);
	uint64_t value = UINT64_MAX;

	for (uint32_t i = 0; props && i < props->count_props; i++) {
		drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);

		if (p && !strcmp(p->name, name)) {
			value = props->prop_values[i];
			if (id)
				*id = p->prop_id;
		}
		drmModeFreeProperty(p);
	}
	drmModeFreeObjectProperties(props);
	return value;
}

static void set_zpos(int fd, uint32_t plane, uint64_t zpos)
{
	uint32_t id = 0;

	if (plane_prop(fd, plane, "zpos", &id) != UINT64_MAX && id)
		drmModeObjectSetProperty(fd, plane, DRM_MODE_OBJECT_PLANE, id, zpos);
}

/* the first CRTC's primary (UI) plane and an overlay plane that takes NV12 */
static int find_planes(struct aa_cedar *s)
{
	drmModePlaneRes *res = drmModeGetPlaneResources(s->drm);

	for (uint32_t i = 0; res && i < res->count_planes; i++) {
		drmModePlane *p = drmModeGetPlane(s->drm, res->planes[i]);
		uint64_t type = plane_prop(s->drm, res->planes[i], "type", NULL);

		if (p && (p->possible_crtcs & 1)) {
			if (type == DRM_PLANE_TYPE_PRIMARY && !s->ui_plane)
				s->ui_plane = p->plane_id;
			for (uint32_t f = 0; type == DRM_PLANE_TYPE_OVERLAY && f < p->count_formats; f++)
				if (p->formats[f] == DRM_FORMAT_NV12 && !s->video_plane)
					s->video_plane = p->plane_id;
		}
		drmModeFreePlane(p);
	}
	drmModeFreePlaneResources(res);
	return s->video_plane && s->ui_plane ? 0 : -1;
}

/*
 * The UI (fbdev, ARGB8888) stays above the video: hz-ui shows a transparent
 * screen with its Android Auto controls while the video is visible, and an
 * opaque one when it is hidden.
 */
static void show(struct aa_cedar *s, int visible)
{
	(void)visible;
	set_zpos(s->drm, s->ui_plane, 1);
	set_zpos(s->drm, s->video_plane, 0);
}

/*
 * On an error, unblock a push waiting on the full appsrc queue (block=true):
 * the dead pipeline would never drain it. Runs on the posting thread.
 */
static GstBusSyncReply on_message(GstBus *bus, GstMessage *m, gpointer data)
{
	struct aa_cedar *s = data;

	(void)bus;
	if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR && !s->failed) {
		s->failed = 1;
		gst_element_send_event(s->src, gst_event_new_flush_start());
	}
	return GST_BUS_PASS;
}

/* fail on a pipeline error posted since the last call */
static int bus_error(struct aa_cedar *s, char *error, size_t size)
{
	GstMessage *m = gst_bus_pop_filtered(s->bus, GST_MESSAGE_ERROR);
	GError *e = NULL;

	if (!m)
		return 0;
	gst_message_parse_error(m, &e, NULL);
	fail(error, size, "video pipeline: %s", e ? e->message : "unknown error");
	g_clear_error(&e);
	gst_message_unref(m);
	return -1;
}

int aa_cedar_display_size(unsigned screen, uint32_t *width, uint32_t *height, char *error, size_t size)
{
	FILE *f = fopen("/sys/class/graphics/fb0/virtual_size", "r");
	unsigned w = 0, h = 0;

	if (screen)
		return fail(error, size, "only display 0");
	if (f) {
		if (fscanf(f, "%u,%u", &w, &h) != 2)
			w = h = 0;
		fclose(f);
	}
	if (!w || !h || w > 4096 || h > 4096)
		return fail(error, size, "cannot read the display size from fb0");
	*width = w;
	*height = h;
	return 0;
}

struct aa_cedar *aa_cedar_open(const struct aa_cedar_config *cfg, char *error, size_t size)
{
	struct aa_cedar *s;
	GstElement *crop, *sink;
	GError *e = NULL;
	gchar *desc;

	if (!cfg || cfg->screen || cfg->margin_width % 2 || cfg->margin_height % 2 ||
	    cfg->margin_width >= cfg->width || cfg->margin_height >= cfg->height) {
		fail(error, size, "invalid configuration (display 0, even margins inside the frame)");
		return NULL;
	}
	gst_init(NULL, NULL);
	s = calloc(1, sizeof(*s));
	if (!s) {
		fail(error, size, "allocate video sink");
		return NULL;
	}
	s->max_packet = cfg->vbv_bytes;
	s->drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (s->drm < 0) {
		fail(error, size, "open /dev/dri/card0: %s", strerror(errno));
		goto bad;
	}
	/* primary planes are only listed with universal planes enabled */
	drmSetClientCap(s->drm, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
	if (find_planes(s)) {
		fail(error, size, "no NV12 video plane / primary plane on CRTC 0");
		goto bad;
	}

	desc = g_strdup_printf("appsrc name=src is-live=true format=time block=true max-bytes=%u "
			       "caps=video/x-h264,stream-format=byte-stream ! h264parse ! "
			       "v4l2slh264dec ! videocrop name=crop ! kmssink name=sink sync=false",
			       cfg->vbv_bytes * 2);
	s->pipeline = gst_parse_launch(desc, &e);
	g_free(desc);
	if (!s->pipeline) {
		fail(error, size, "video pipeline: %s", e ? e->message : "parse failed");
		g_clear_error(&e);
		goto bad;
	}
	s->src = gst_bin_get_by_name(GST_BIN(s->pipeline), "src");
	crop = gst_bin_get_by_name(GST_BIN(s->pipeline), "crop");
	sink = gst_bin_get_by_name(GST_BIN(s->pipeline), "sink");
	/* the phone draws its UI into the centred area inside the margins */
	g_object_set(crop, "left", cfg->margin_width / 2, "right", cfg->margin_width / 2,
		     "top", cfg->margin_height / 2, "bottom", cfg->margin_height / 2, NULL);
	g_object_set(sink, "fd", s->drm, "plane-id", s->video_plane, NULL);
	gst_object_unref(crop);
	gst_object_unref(sink);
	s->bus = gst_element_get_bus(s->pipeline);
	gst_bus_set_sync_handler(s->bus, on_message, s, NULL);

	show(s, 1);
	if (gst_element_set_state(s->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE ||
	    bus_error(s, error, size)) {
		if (!*error)
			fail(error, size, "video pipeline does not start");
		goto bad;
	}
	return s;
bad:
	aa_cedar_close(s, NULL, 0);
	return NULL;
}

int aa_cedar_push(struct aa_cedar *s, const uint8_t *data, size_t len, int64_t pts, char *error, size_t size)
{
	GstBuffer *b;

	(void)pts;	/* displayed as soon as decoded (sync=false), as with CedarC */
	if (!s || s->faulted)
		return fail(error, size, "video sink is faulted/closed");
	if (!data || !len || len > s->max_packet)
		return fail(error, size, "invalid/oversized H.264 packet");
	b = gst_buffer_new_memdup(data, len);
	if (gst_app_src_push_buffer(GST_APP_SRC(s->src), b) != GST_FLOW_OK || bus_error(s, error, size) ||
	    s->failed) {
		if (!*error)
			fail(error, size, "video pipeline stopped");
		s->faulted = 1;
		return -1;
	}
	return 0;
}

int aa_cedar_set_visible(struct aa_cedar *s, int visible, char *error, size_t size)
{
	if (!s || s->faulted)
		return fail(error, size, "video sink is faulted/closed");
	show(s, visible);	/* hidden: hz-ui's opaque screen covers it, decoding goes on */
	return 0;
}

int aa_cedar_close(struct aa_cedar *s, char *error, size_t size)
{
	(void)error;
	(void)size;
	if (!s)
		return 0;
	if (s->pipeline) {
		if (s->bus)
			gst_bus_set_sync_handler(s->bus, NULL, NULL, NULL);
		gst_element_set_state(s->pipeline, GST_STATE_NULL);
		gst_object_unref(s->pipeline);
	}
	if (s->src)
		gst_object_unref(s->src);
	if (s->bus)
		gst_object_unref(s->bus);
	if (s->drm >= 0) {
		if (s->video_plane)
			drmModeSetPlane(s->drm, s->video_plane, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
		show(s, 0);
		close(s->drm);
	}
	free(s);
	return 0;
}
