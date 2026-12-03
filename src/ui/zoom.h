/* zoom.h: layout = canvas, the camera stepping back from the plane and in again */
#ifndef ARO_ZOOM_H
#define ARO_ZOOM_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "layout.h"
#include "text.h"

struct aro_server;
struct aro_output;
struct aro_view;
struct wlr_scene_tree;
struct wlr_scene_rect;

#define ZOOM_MIN 0.08

struct zoom_item {
	struct aro_view *view;
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *edge;    /* the window's border; the accent when focused */
	struct wlr_scene_rect *bg;      /* its frame's ground, under the header */
	struct ui_snap *snap;           /* the window, live */
};

/*
 * One screen at a time. At 1 nothing of this exists and the windows are
 * the windows. Below 1 they are hidden and drawn as live copies, shrunk
 * toward the middle of the usable screen: a window at plane box q is
 * shown at c + (q - c) * z. Zooming about a point other than c pans the
 * plane as it goes, so that point stays put.
 */
struct aro_zoom {
	struct aro_output *o;           /* NULL: at 1 everywhere */
	int ws;
	double z;                       /* now */
	double z_from, z_to;            /* an animated step */
	uint32_t start;
	bool anim;
	double ax, ay;                  /* the screen point that stays put */

	struct wlr_scene_tree *tree;
	struct zoom_item *items;
	int n, cap;

	bool pressed;
	uint32_t button;
	double press_x, press_y, last_x, last_y;
	bool dragging;
	struct aro_view *held;          /* a window carried while zoomed out; NULL: the plane */

	bool pinching;
	double pinch_z;                 /* where the pinch started */

	/* zoom_popup: the level in a pill at the bottom of the screen, fading out once it rests */
	struct {
		struct aro_output *o;   /* NULL: none shown */
		struct wlr_scene_tree *tree;
		struct wlr_scene_rect *edge, *bg;
		struct qtext text;
		bool has_text;
		int pct;                /* what it says */
		uint32_t changed;       /* the last change, ms */
		uint32_t born;          /* when it came up, ms */
	} pill;
};

void zoom_finish(struct aro_server *s);

/* how far back o's camera stands: 1 when not zoomed */
double zoom_level(struct aro_server *s, struct aro_output *o);
/* the usable screen of o in plane coordinates: bigger than it while zoomed out */
ly_box zoom_view_area(struct aro_server *s, struct aro_output *o);

/* keys: dir +1 in, -1 out, 0 back to 1, 2 everything in view or back */
void zoom_action(struct aro_server *s, int dir);
/* by factor about the screen point (x, y), animated */
void zoom_by(struct aro_server *s, struct aro_output *o, double factor, double x, double y);
/* back to 1 at once, no animation: a workspace switch, the map, a fullscreen window */
void zoom_drop(struct aro_server *s);

/* drawn zoomed out on o: true below 1 or while easing back */
bool zoom_shown(struct aro_server *s, struct aro_output *o);
/* the pointer is the zoom's: over a zoomed-out screen, or carrying something on it */
bool zoom_active(struct aro_server *s);
bool zoom_tick(struct aro_server *s, struct aro_output *o, uint32_t now);
void zoom_frame_done(struct aro_server *s, struct aro_output *o, struct timespec *now);

void zoom_pointer_motion(struct aro_server *s, double x, double y);
void zoom_pointer_button(struct aro_server *s, uint32_t button, bool pressed);
/* a wheel zooms; two fingers move the plane */
void zoom_pointer_axis(struct aro_server *s, bool horizontal, double delta, bool finger);

/* touchpad pinch on a canvas: true when aro takes it */
bool zoom_pinch_begin(struct aro_server *s);
void zoom_pinch_update(struct aro_server *s, double scale, double dx, double dy);
void zoom_pinch_end(struct aro_server *s, bool cancelled);

void zoom_view_commit(struct aro_server *s, struct aro_view *v);
void zoom_view_gone(struct aro_server *s, struct aro_view *v);
void zoom_output_gone(struct aro_server *s, struct aro_output *o);

#endif
