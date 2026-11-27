/* map.h: layout = canvas, mod+o: the plane drawn as a map, its windows joined by soft lines */
#ifndef ARO_MAP_H
#define ARO_MAP_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "layout.h"
#include "text.h"

struct aro_server;
struct aro_output;
struct aro_view;
struct wlr_scene_tree;
struct wlr_scene_rect;
struct wlr_scene_buffer;

struct map_item {
	struct aro_view *view;
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *edge;    /* the card's frame; the accent when chosen */
	struct ui_snap *snap;           /* the window, live */
	struct wlr_scene_rect *tag;     /* the title's ground, inside the card's foot */
	struct qtext label;
	ly_box at;                      /* its card, on the map */
};

struct aro_map {
	bool open;                      /* taking input */
	bool shown;                     /* drawn; also while closing */
	double p, p_from, p_to;         /* 0 the screen, 1 the map */
	uint32_t p_start;

	struct aro_output *o;
	int ws;
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *scrim;
	struct wlr_scene_buffer *art;   /* the dots and the connectors */
	struct qtext caption;           /* which workspace, how many windows */
	bool has_caption;
	struct map_item *items;
	int n;

	/* plane to map: empty stretches squeezed to a gap (sq), then m = o + (sq(b) - x0) * k */
	struct map_squeeze { int n; double src[2 * 64 + 4], dst[2 * 64 + 4]; } sx, sy;
	double k, ox, oy;
	double x0, y0;

	int sel;                        /* chosen card, or -1 */
	bool pressed;
	double press_x, press_y;
	bool dragging;                  /* the map held and moved, as the canvas is dragged */
	double drag_x, drag_y;          /* the pointer at the last motion */
	bool art_dirty;                 /* moved: the lines and dots drawn again next frame */
};

void map_init(struct aro_server *s);
void map_finish(struct aro_server *s);

/* whether mod+o shows the map here: the focused screen shows a canvas */
bool map_wants(struct aro_server *s);
void map_toggle(struct aro_server *s);
void map_close(struct aro_server *s);

bool map_active(struct aro_server *s);  /* open, taking input */
bool map_tick(struct aro_server *s, uint32_t now);

void map_pointer_motion(struct aro_server *s, double x, double y);
void map_pointer_button(struct aro_server *s, uint32_t button, bool pressed);
/* a wheel or two fingers move the map, as they move the canvas */
void map_pointer_axis(struct aro_server *s, bool horizontal, double delta);
void map_key(struct aro_server *s, uint32_t mods, xkb_keysym_t sym);

void map_view_commit(struct aro_server *s, struct aro_view *v);
void map_view_gone(struct aro_server *s, struct aro_view *v);
void map_output_gone(struct aro_server *s, struct aro_output *o);

#endif
