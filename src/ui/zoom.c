/*
 * zoom.c: layout = canvas. The camera steps back from the plane and in
 * again: keys about the middle of the screen, the wheel (with mod, or any
 * wheel once zoomed out) and a pinch about the pointer. Zoomed out, every
 * window is a live copy where it lies on the plane, so apps keep drawing
 * and the focused one keeps the keyboard; a click on one comes back in to
 * it, a drag carries it, a drag on the empty plane moves the plane.
 */

/* scene.h must come first */
#include "scene.h"

#include "zoom.h"
#include "ipc.h"
#include "aro.h"
#include "core.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input-event-codes.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/log.h>

#define ZOOM_MS 240             /* one step, eased out */
#define ZOOM_STEP 1.25          /* a key press */
#define ZOOM_WHEEL 1.12         /* a wheel notch */
#define ZOOM_SNAP 0.97          /* this near 1 is 1 */
#define ZOOM_PINCH_HOME 0.9     /* a pinch let go above this comes all the way in */
#define ZOOM_FIT 0.6            /* zoom toggle stands at least this far back */
#define ZOOM_DRAG 5             /* px a press must move to become a drag */

static double clampd(double x, double lo, double hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

static bool meet(ly_box a, ly_box b, ly_box *out)
{
	const int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
	const int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	const int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
	*out = (ly_box){ x0, y0, x1 - x0, y1 - y0 };
	return x1 > x0 && y1 > y0;
}

static void middle(struct aro_output *o, double *cx, double *cy)
{
	const ly_box u = usable_area(o);
	*cx = u.x + u.w / 2.0;
	*cy = u.y + u.h / 2.0;
}

/* plane to screen at zoom z */
static ly_box shrink(struct aro_output *o, double z, ly_box b)
{
	double cx, cy;
	middle(o, &cx, &cy);
	const double x0 = cx + (b.x - cx) * z, y0 = cy + (b.y - cy) * z;
	const double x1 = cx + (b.x + b.w - cx) * z, y1 = cy + (b.y + b.h - cy) * z;
	const int ix = (int)lround(x0), iy = (int)lround(y0);
	return (ly_box){ ix, iy, (int)lround(x1) - ix, (int)lround(y1) - iy };
}

double zoom_level(struct aro_server *s, struct aro_output *o)
{
	return o && s->zoom.o == o ? s->zoom.z : 1.0;
}

ly_box zoom_view_area(struct aro_server *s, struct aro_output *o)
{
	const ly_box u = usable_area(o);
	const double z = zoom_level(s, o);
	if (z >= 1.0)
		return u;
	double cx, cy;
	middle(o, &cx, &cy);
	const double x0 = cx + (u.x - cx) / z, y0 = cy + (u.y - cy) / z;
	return (ly_box){ (int)floor(x0), (int)floor(y0), (int)ceil(u.w / z), (int)ceil(u.h / z) };
}

bool zoom_shown(struct aro_server *s, struct aro_output *o)
{
	return s->zoom.o && s->zoom.o == o;
}

static bool on_this_plane(struct aro_zoom *zm, struct aro_view *v)
{
	return view_on_plane(v) && !v->fullscreen && v->output == zm->o && v->workspace == zm->ws;
}

static bool fullscreen_here(struct aro_server *s, struct aro_output *o)
{
	struct aro_view *v;
	wl_list_for_each(v, &s->views, link)
		if (v->mapped && v->fullscreen && v->output == o && v->workspace == o->cur_ws)
			return true;
	return false;
}

/* o can step back now: a canvas, nothing over it that owns the screen */
static bool can_zoom(struct aro_server *s, struct aro_output *o)
{
	return o && ws_canvas(s, o, o->cur_ws) && !aro_locked(s) && !s->map.shown &&
	       !overview_active(s) && !sweep_active(s) && !fullscreen_here(s, o);
}

static void schedule(struct aro_zoom *zm)
{
	if (zm->o)
		wlr_output_schedule_frame(zm->o->wlr_output);
}

/* ── the copies ────────────────────────────────────────────────────────── */

static void item_free(struct zoom_item *it)
{
	if (it->tree)
		wlr_scene_node_destroy(&it->tree->node);        /* the snap goes with it */
	memset(it, 0, sizeof *it);
}

static struct zoom_item *item_add(struct aro_server *s, struct aro_view *v)
{
	struct aro_zoom *zm = &s->zoom;
	if (zm->n == zm->cap) {
		const int cap = zm->cap ? zm->cap * 2 : 16;
		struct zoom_item *items = realloc(zm->items, (size_t)cap * sizeof *items);
		if (!items)
			return NULL;
		zm->items = items;
		zm->cap = cap;
	}
	struct zoom_item *it = &zm->items[zm->n];
	memset(it, 0, sizeof *it);
	it->view = v;
	it->tree = wlr_scene_tree_create(zm->tree);
	if (!it->tree)
		return NULL;
	float col[4] = { 0, 0, 0, 0 };
	it->edge = wlr_scene_rect_create(it->tree, 1, 1, col);
	it->bg = wlr_scene_rect_create(it->tree, 1, 1, col);
	it->snap = ui_snap_create(it->tree, v, 0);      /* NULL until it has drawn */
	zm->n++;
	return it;
}

static int item_of(struct aro_zoom *zm, struct aro_view *v)
{
	for (int i = 0; i < zm->n; i++)
		if (zm->items[i].view == v)
			return i;
	return -1;
}

static void item_remove(struct aro_zoom *zm, int i)
{
	struct aro_view *v = zm->items[i].view;
	item_free(&zm->items[i]);
	memmove(&zm->items[i], &zm->items[i + 1], (size_t)(zm->n - i - 1) * sizeof *zm->items);
	zm->n--;
	if (v && v->mapped && v->frame_tree)
		view_set_visible(v, view_visible(v));   /* off this plane: itself again */
}

static void grid_alpha(struct aro_output *o, double z)
{
	/* the dots stay the plane's own size: they fade instead of shrinking */
	if (o && o->cam.grid)
		wlr_scene_buffer_set_opacity(o->cam.grid, (float)clampd((z - 0.85) / 0.15, 0, 1));
}

static void begin(struct aro_server *s, struct aro_output *o)
{
	struct aro_zoom *zm = &s->zoom;
	zm->o = o;
	zm->ws = o->cur_ws;
	zm->z = 1.0;
	zm->tree = wlr_scene_tree_create(s->l_overview);
	/* the camera holds still: a flight or a fling would fight the zoom */
	o->cam.flying = false;
	o->cam.vx = o->cam.vy = 0;
	if (zoom_active(s)) {
		wlr_seat_pointer_notify_clear_focus(s->seat);
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
	}
}

static double ease(double t)
{
	return 1.0 - pow(1.0 - t, 3.0);
}

/* ── the level, in a pill ──────────────────────────────────────────────── */

#define PILL_IN_MS 140          /* rising in */
#define PILL_HOLD_MS 900        /* shown after the last change */
#define PILL_OUT_MS 320         /* fading out */
#define PILL_LIFT 10            /* px it rises as it comes in */

static void pill_free(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	if (zm->pill.has_text)
		qtext_finish(&zm->pill.text);
	if (zm->pill.tree)
		wlr_scene_node_destroy(&zm->pill.tree->node);
	if (zm->pill.o)
		wlr_output_schedule_frame(zm->pill.o->wlr_output);
	memset(&zm->pill, 0, sizeof zm->pill);
}

/* the level on o is z now: say so, and stay a while */
static void pill_show(struct aro_server *s, struct aro_output *o, double z)
{
	struct aro_zoom *zm = &s->zoom;
	const struct q_theme *th = &s->cfg.theme;
	if (!s->cfg.zoom_popup || !o || !s->l_notify)
		return;
	if (zm->pill.o && zm->pill.o != o)
		pill_free(s);
	const uint32_t now = aro_now_ms();
	if (!zm->pill.tree) {
		zm->pill.tree = wlr_scene_tree_create(s->l_notify);
		if (!zm->pill.tree)
			return;
		float col[4] = { 0, 0, 0, 0 };
		zm->pill.edge = wlr_scene_rect_create(zm->pill.tree, 1, 1, col);
		zm->pill.bg = wlr_scene_rect_create(zm->pill.tree, 1, 1, col);
		zm->pill.has_text = qtext_init(&zm->pill.text, zm->pill.tree, th->font);
		if (!zm->pill.edge || !zm->pill.bg || !zm->pill.has_text) {
			pill_free(s);
			return;
		}
		zm->pill.o = o;
		zm->pill.pct = -1;
		zm->pill.born = now ? now : 1;
	}
	const int pct = (int)lround(z * 100);
	if (pct != zm->pill.pct) {
		char line[16];
		snprintf(line, sizeof line, "%d%%", pct);
		qtext_set(&zm->pill.text, line, th->ink, o->scale, 200);
		zm->pill.pct = pct;
	}
	/* fading out already: back up, not born again */
	zm->pill.changed = now;
	wlr_output_schedule_frame(o->wlr_output);
}

static void pill_color(struct wlr_scene_rect *r, uint32_t rgba, double a)
{
	float c[4];
	ui_color(rgba, c);
	for (int i = 0; i < 4; i++)
		c[i] *= (float)a;       /* premultiplied: every channel */
	wlr_scene_rect_set_color(r, c);
}

static bool pill_tick(struct aro_server *s, struct aro_output *o, uint32_t now)
{
	struct aro_zoom *zm = &s->zoom;
	const struct q_theme *th = &s->cfg.theme;
	if (!zm->pill.tree || zm->pill.o != o)
		return false;
	const double rest = (double)(now - zm->pill.changed);
	if (rest >= PILL_HOLD_MS + PILL_OUT_MS) {
		pill_free(s);
		return false;
	}
	const double in = clampd((double)(now - zm->pill.born) / PILL_IN_MS, 0, 1);
	const double out = rest <= PILL_HOLD_MS ? 1.0 : 1.0 - (rest - PILL_HOLD_MS) / PILL_OUT_MS;
	const double ein = ease(in);
	const double a = fmin(ein, out * out);

	/* a pill: the text with room round it, at the bottom middle of the usable screen */
	const struct qtext *t = &zm->pill.text;
	const int bw = th->border > 0 ? th->border : 1;
	const int h = t->h + th->text_pad + 2 * bw;
	int w = t->w + 2 * th->text_pad + h / 2 + 2 * bw;
	if (w < h * 2)
		w = h * 2;
	const ly_box u = usable_area(o);
	const int x = u.x + (u.w - w) / 2;
	const int y = u.y + u.h - th->outer_gap - 28 - h + (int)lround((1 - ein) * PILL_LIFT);
	wlr_scene_node_set_position(&zm->pill.tree->node, x, y);
	wlr_scene_rect_set_size(zm->pill.edge, w, h);
	wlr_scene_node_set_position(&zm->pill.bg->node, bw, bw);
	wlr_scene_rect_set_size(zm->pill.bg, w - 2 * bw, h - 2 * bw);
#ifdef ARO_EFFECTS
	wlr_scene_rect_set_corner_radius(zm->pill.edge, h / 2);
	wlr_scene_rect_set_corner_radius(zm->pill.bg, h / 2 - bw > 0 ? h / 2 - bw : 0);
#endif
	pill_color(zm->pill.edge, th->accent, a);
	pill_color(zm->pill.bg, th->notify_bg, a);
	qtext_move(&zm->pill.text, (w - t->w) / 2, (h - t->h) / 2);
	if (t->node)
		wlr_scene_buffer_set_opacity(t->node, (float)a);
	return true;
}

static void teardown(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = zm->o;
	if (!o)
		return;
	const bool grabbing = zm->dragging;
	if (zm->z < 1.0 && zm->pill.o == o)
		pill_free(s);           /* dropped, not zoomed: nothing to say */
	while (zm->n > 0)
		item_remove(zm, zm->n - 1);
	if (zm->tree)
		wlr_scene_node_destroy(&zm->tree->node);
	zm->tree = NULL;
	grid_alpha(o, 1.0);
	zm->o = NULL;
	zm->z = 1.0;
	zm->anim = zm->pressed = zm->dragging = zm->pinching = false;
	zm->held = NULL;
	if (grabbing)
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
	wlr_output_schedule_frame(o->wlr_output);
	aro_arrange(s);
	pointer_motion_common(s, aro_now_ms());
}

void zoom_drop(struct aro_server *s)
{
	teardown(s);
}

/* z now, keeping the screen point (ax, ay) where it is: the plane pans under it */
static void set_z(struct aro_server *s, double z)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = zm->o;
	if (!o || z == zm->z)
		return;
	double cx, cy;
	middle(o, &cx, &cy);
	const double k = 1.0 / z - 1.0 / zm->z;
	zm->z = z;
	canvas_pan(s, o, (zm->ax - cx) * k, (zm->ay - cy) * k);
	grid_alpha(o, z);
	pill_show(s, o, z);
	ipc_notify(s);
	wlr_output_schedule_frame(o->wlr_output);
}

/* ease to z about the screen point (x, y) */
static void go(struct aro_server *s, struct aro_output *o, double z, double x, double y)
{
	struct aro_zoom *zm = &s->zoom;
	z = clampd(z, ZOOM_MIN, 1.0);
	if (z > ZOOM_SNAP)
		z = 1.0;
	if (zm->o && zm->o != o)
		teardown(s);
	if (!zm->o) {
		if (z >= 1.0 || !can_zoom(s, o)) {
			if (z >= 1.0 && can_zoom(s, o))
				pill_show(s, o, 1.0);   /* in as far as it goes: say so */
			return;
		}
		begin(s, o);
	}
	if (z == zm->z)
		pill_show(s, o, z);     /* out as far as it goes */
	zm->ax = x;
	zm->ay = y;
	zm->z_from = zm->z;
	zm->z_to = z;
	zm->start = aro_now_ms();
	zm->anim = true;
	o->cam.flying = false;
	o->cam.vx = o->cam.vy = 0;
	schedule(zm);
}

void zoom_by(struct aro_server *s, struct aro_output *o, double factor, double x, double y)
{
	struct aro_zoom *zm = &s->zoom;
	if (!o || !ws_canvas(s, o, o->cur_ws))
		return;
	/* quick presses add up: from where the step under way is going */
	const double from = zm->o == o ? (zm->anim ? zm->z_to : zm->z) : 1.0;
	go(s, o, from * factor, x, y);
}

/* the windows of o's plane all in view: the box round them comes to the middle */
static void fit(struct aro_server *s, struct aro_output *o)
{
	if (!can_zoom(s, o))
		return;
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
	struct aro_view *v;
	wl_list_for_each(v, &s->views, link) {
		if (!view_on_plane(v) || v->fullscreen || v->output != o || v->workspace != o->cur_ws)
			continue;
		x0 = fmin(x0, v->fbox.x);
		y0 = fmin(y0, v->fbox.y);
		x1 = fmax(x1, v->fbox.x + v->fbox.w);
		y1 = fmax(y1, v->fbox.y + v->fbox.h);
	}
	double cx, cy;
	middle(o, &cx, &cy);
	if (!isfinite(x0)) {
		go(s, o, ZOOM_FIT, cx, cy);     /* an empty plane: just step back */
		return;
	}
	const ly_box u = usable_area(o);
	const double z0 = zoom_level(s, o);
	double z = fmin(u.w * 0.9 / (x1 - x0), u.h * 0.9 / (y1 - y0));
	z = clampd(fmin(z, ZOOM_FIT), ZOOM_MIN, 1.0);
	/* where the box's middle is on screen now, and the point to zoom about that brings it to c */
	const double px = cx + ((x0 + x1) / 2 - cx) * z0, py = cy + ((y0 + y1) / 2 - cy) * z0;
	const double r = z / z0;
	if (fabs(1 - r) < 1e-3) {
		go(s, o, z, cx, cy);
		return;
	}
	go(s, o, z, (cx - px * r) / (1 - r), (cy - py * r) / (1 - r));
}

void zoom_action(struct aro_server *s, int dir)
{
	struct aro_output *o = aro_focused_output(s);
	if (!o || !ws_canvas(s, o, o->cur_ws))
		return;
	struct aro_zoom *zm = &s->zoom;
	double cx, cy;
	middle(o, &cx, &cy);
	const bool out = zm->o == o && (zm->anim ? zm->z_to : zm->z) < 1.0;
	switch (dir) {
	case 1:
		zoom_by(s, o, ZOOM_STEP, cx, cy);
		break;
	case -1:
		zoom_by(s, o, 1.0 / ZOOM_STEP, cx, cy);
		break;
	case 2:
		if (out)
			go(s, o, 1.0, cx, cy);
		else
			fit(s, o);
		break;
	default:
		if (out)
			go(s, o, 1.0, cx, cy);
		break;
	}
}

/* ── every frame ───────────────────────────────────────────────────────── */

static void draw_item(struct aro_server *s, struct zoom_item *it)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_view *v = it->view;
	const struct q_theme *th = &s->cfg.theme;
	const double z = zm->z;

	/* the window itself stays hidden while its copy stands in */
	if (v->frame_tree->node.enabled)
		wlr_scene_node_set_enabled(&v->frame_tree->node, false);

	const ly_box b = view_target(v);
	const ly_box zb = shrink(zm->o, z, b);
	ly_box vis;
	if (zb.w < 1 || zb.h < 1 || !meet(zb, zm->o->box, &vis)) {
		wlr_scene_node_set_enabled(&it->tree->node, false);
		return;
	}
	wlr_scene_node_set_enabled(&it->tree->node, true);

	const bool focused = s->focused == v;
	const int border = ui_frame_border(v);
	const int bw = border > 0 ? (int)fmax(1.0, lround(border * z)) : 0;
	const int r = (int)lround(ui_frame_radius(v) * z);
	const int ir = r - bw > 0 ? r - bw : 0;
	float col[4];

	if (it->edge) {
		wlr_scene_node_set_enabled(&it->edge->node, bw > 0);
		ui_color(focused ? th->accent : th->line, col);
		wlr_scene_rect_set_color(it->edge, col);
		wlr_scene_node_set_position(&it->edge->node, vis.x, vis.y);
		wlr_scene_rect_set_size(it->edge, vis.w, vis.h);
#ifdef ARO_EFFECTS
		wlr_scene_rect_set_corner_radii(it->edge, ui_cut_radii(zb, vis, r));
#endif
	}
	const ly_box in = { zb.x + bw, zb.y + bw, zb.w - 2 * bw, zb.h - 2 * bw };
	ly_box cut;
	if (in.w < 1 || in.h < 1 || !meet(in, zm->o->box, &cut)) {
		if (it->bg)
			wlr_scene_node_set_enabled(&it->bg->node, false);
		if (it->snap)
			wlr_scene_node_set_enabled(ui_snap_node(it->snap), false);
		return;
	}
	if (it->bg) {
		wlr_scene_node_set_enabled(&it->bg->node, true);
		ui_color(focused ? th->frame_on : th->frame, col);
		wlr_scene_rect_set_color(it->bg, col);
		wlr_scene_node_set_position(&it->bg->node, cut.x, cut.y);
		wlr_scene_rect_set_size(it->bg, cut.w, cut.h);
#ifdef ARO_EFFECTS
		wlr_scene_rect_set_corner_radii(it->bg, ui_cut_radii(in, cut, ir));
#endif
	}
	if (it->snap) {
		ly_box cb;
		ui_frame_content_box(v, b, &cb);
		ui_snap_place_in(it->snap, shrink(zm->o, z, cb), cut, ir);
	}
}

static void draw(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	/* drop copies of windows that left this plane */
	for (int i = zm->n - 1; i >= 0; i--)
		if (!on_this_plane(zm, zm->items[i].view))
			item_remove(zm, i);
	/* oldest first, each raised over the last: the focused one ends on top */
	struct aro_view *v;
	wl_list_for_each_reverse(v, &s->views, link) {
		if (!on_this_plane(zm, v))
			continue;
		const int i = item_of(zm, v);
		struct zoom_item *it = i >= 0 ? &zm->items[i] : item_add(s, v);
		if (!it)
			continue;
		wlr_scene_node_raise_to_top(&it->tree->node);
	}
	for (int i = 0; i < zm->n; i++)
		draw_item(s, &zm->items[i]);
	const int f = s->focused ? item_of(zm, s->focused) : -1;
	if (f >= 0)
		wlr_scene_node_raise_to_top(&zm->items[f].tree->node);
}

bool zoom_tick(struct aro_server *s, struct aro_output *o, uint32_t now)
{
	struct aro_zoom *zm = &s->zoom;
	const bool pill = pill_tick(s, o, now);
	if (!zm->o || zm->o != o)
		return pill;
	/* the screen changed under it: back to 1 at once */
	if (o->cur_ws != zm->ws || !ws_canvas(s, o, o->cur_ws) || s->map.shown ||
	    overview_active(s) || fullscreen_here(s, o)) {
		teardown(s);
		return pill;
	}
	if (zm->anim) {
		double t = (double)(now - zm->start) / ZOOM_MS;
		t = clampd(t, 0, 1);
		/* even steps to the eye: through the ratio, not the difference */
		set_z(s, t >= 1 ? zm->z_to : zm->z_from * pow(zm->z_to / zm->z_from, ease(t)));
		if (t >= 1) {
			zm->anim = false;
			wlr_log(WLR_DEBUG, "zoom: %.3f", zm->z);
		}
	}
	if (zm->z >= 1.0 && !zm->anim && !zm->pinching) {
		teardown(s);
		return true;            /* the pill fades on */
	}
	draw(s);
	return zm->anim || pill;
}

static void send_done(struct wlr_surface *surface, int sx, int sy, void *data)
{
	(void)sx;
	(void)sy;
	wlr_surface_send_frame_done(surface, data);
}

/* hidden windows get no frame callbacks from the scene; their copies keep them drawing */
void zoom_frame_done(struct aro_server *s, struct aro_output *o, struct timespec *now)
{
	struct aro_zoom *zm = &s->zoom;
	if (zm->o != o || !o)
		return;
	for (int i = 0; i < zm->n; i++) {
		struct wlr_surface *surf = view_surface(zm->items[i].view);
		if (surf)
			wlr_surface_for_each_surface(surf, send_done, now);
	}
}

/* ── input ─────────────────────────────────────────────────────────────── */

bool zoom_active(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	if (!zm->o || aro_locked(s))
		return false;
	if (zm->pressed)
		return true;
	if (s->focused_layer)
		return false;           /* a launcher or a menu is up: it has the pointer */
	const ly_box u = usable_area(zm->o);
	const double x = s->cursor->x, y = s->cursor->y;
	return x >= u.x && y >= u.y && x < u.x + u.w && y < u.y + u.h;
}

static struct aro_view *view_under(struct aro_server *s, double x, double y)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_view *top = NULL;
	/* the one drawn on top wins: the focused one, else the newest */
	for (int i = 0; i < zm->n; i++) {
		struct aro_view *v = zm->items[i].view;
		const ly_box b = shrink(zm->o, zm->z, view_target(v));
		if (x < b.x || y < b.y || x >= b.x + b.w || y >= b.y + b.h)
			continue;
		if (v == s->focused)
			return v;
		top = v;
	}
	return top;
}

/* back in to v: it ends where it was under the pointer if it fits there, else nudged into view */
static void pick(struct aro_server *s, struct aro_view *v, double px, double py)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = zm->o;
	aro_focus(s, v);
	if (!zm->o)
		return;                 /* focusing it dropped the zoom */
	const double z0 = zm->z;
	const double r = 1.0 / z0;
	const ly_box u = usable_area(o);
	const ly_box b = view_target(v);
	const ly_box zb = shrink(o, z0, b);
	if (fabs(1 - r) < 1e-3) {
		go(s, o, 1.0, px, py);
		return;
	}
	/* where its corner lands, zooming about the pointer */
	double tx = px + (zb.x - px) * r, ty = py + (zb.y - py) * r;
	tx = b.w <= u.w ? clampd(tx, u.x, u.x + u.w - b.w) : u.x;
	ty = b.h <= u.h ? clampd(ty, u.y, u.y + u.h - b.h) : u.y;
	/* the one point that zooming about takes zb's corner to (tx, ty) */
	go(s, o, 1.0, (tx - zb.x * r) / (1 - r), (ty - zb.y * r) / (1 - r));
}

void zoom_pointer_motion(struct aro_server *s, double x, double y)
{
	struct aro_zoom *zm = &s->zoom;
	if (!zm->o)
		return;
	if (s->seat->pointer_state.focused_surface) {
		wlr_seat_pointer_notify_clear_focus(s->seat);
		if (!zm->dragging)
			wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
	}
	if (zm->pressed && !zm->dragging &&
	    (fabs(x - zm->press_x) > ZOOM_DRAG || fabs(y - zm->press_y) > ZOOM_DRAG)) {
		zm->dragging = true;
		zm->last_x = zm->press_x;
		zm->last_y = zm->press_y;
		if (zm->held)
			aro_focus(s, zm->held);
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "grabbing");
	}
	if (!zm->dragging || !zm->o)
		return;
	const double z = zm->z;
	/* whole plane pixels only; what is left over waits for the next motion */
	const int dx = (int)((x - zm->last_x) / z), dy = (int)((y - zm->last_y) / z);
	if (dx == 0 && dy == 0)
		return;
	zm->last_x += dx * z;
	zm->last_y += dy * z;
	struct aro_view *v = zm->held;
	if (v && on_this_plane(zm, v)) {
		v->fbox.x += dx;
		v->fbox.y += dy;
		v->float_follow = false;
		v->maxed = false;
		v->geo.from = v->geo.to = v->geo.cur = v->fbox;
	} else if (!v) {
		canvas_pan(s, zm->o, dx, dy);
	}
	schedule(zm);
}

void zoom_pointer_button(struct aro_server *s, uint32_t button, bool pressed)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = zm->o;
	if (!o)
		return;
	const double x = s->cursor->x, y = s->cursor->y;
	if (pressed) {
		if (zm->pressed)
			return;
		const bool drag_bound = canvas_drag_bound(s, button) != NULL;
		if (button == BTN_RIGHT && !drag_bound) {
			go(s, o, 1.0, x, y);    /* come back in, there */
			return;
		}
		if (button != BTN_LEFT && !drag_bound)
			return;
		zm->pressed = true;
		zm->button = button;
		zm->press_x = x;
		zm->press_y = y;
		/* a press `pan, drag` is bound to drags the plane, over a window too */
		zm->held = drag_bound ? NULL : view_under(s, x, y);
		return;
	}
	if (!zm->pressed || button != zm->button)
		return;
	struct aro_view *held = zm->held;
	const bool dragged = zm->dragging;
	zm->pressed = zm->dragging = false;
	zm->held = NULL;
	if (dragged) {
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
		aro_arrange(s);         /* the carried window tells its app where it is */
		return;
	}
	if (zm->button != BTN_LEFT)
		return;                 /* a pan-drag button let go where it went down */
	if (held && on_this_plane(zm, held))
		pick(s, held, x, y);
	else
		go(s, o, 1.0, x, y);    /* the empty plane: in, about that spot */
}

void zoom_pointer_axis(struct aro_server *s, bool horizontal, double delta, bool finger)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = zm->o;
	if (!o)
		return;
	if (finger) {
		/* two fingers move the plane, as they do at 1; on screen the same speed */
		const int d = (int)lround(-delta * 1.5 / zm->z);
		canvas_pan(s, o, horizontal ? d : 0, horizontal ? 0 : d);
		schedule(zm);
		return;
	}
	if (horizontal)
		return;
	/* a notch is 15; down steps back */
	zoom_by(s, o, pow(ZOOM_WHEEL, -delta / 15.0), s->cursor->x, s->cursor->y);
}

/* ── pinch ─────────────────────────────────────────────────────────────── */

bool zoom_pinch_begin(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	struct aro_output *o = output_at(s, s->cursor->x, s->cursor->y);
	if (!o || !can_zoom(s, o))
		return false;
	/* over an app a pinch is the app's (a page, a picture), unless mod is held
	 * or the screen is already zoomed out; over the empty desktop it is ours */
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(s->seat);
	const uint32_t m = kb ? wlr_keyboard_get_modifiers(kb) : 0;
	if (!zoom_shown(s, o) && !(m & s->cfg.modkey)) {
		struct wlr_surface *surface = NULL;
		double sx, sy;
		struct aro_view *v = view_at(s, s->cursor->x, s->cursor->y, &surface, &sx, &sy);
		if (v || !canvas_under_cursor(s, surface))
			return false;
	}
	if (zm->o && zm->o != o)
		teardown(s);
	zm->pinching = true;
	zm->anim = false;
	zm->pinch_z = zm->o ? zm->z : 1.0;
	return true;
}

void zoom_pinch_update(struct aro_server *s, double scale, double dx, double dy)
{
	struct aro_zoom *zm = &s->zoom;
	if (!zm->pinching)
		return;
	struct aro_output *o = zm->o ? zm->o : output_at(s, s->cursor->x, s->cursor->y);
	if (!o)
		return;
	const double z = clampd(zm->pinch_z * scale, ZOOM_MIN, 1.0);
	if (!zm->o) {
		if (z >= 1.0 || !can_zoom(s, o))
			return;
		begin(s, o);
		zm->pinching = true;
	}
	zm->ax = s->cursor->x;
	zm->ay = s->cursor->y;
	set_z(s, z);
	/* the fingers also slide the plane while they pinch */
	const int px = (int)lround(dx * 1.8 / zm->z), py = (int)lround(dy * 1.8 / zm->z);
	if (px || py)
		canvas_pan(s, o, px, py);
	schedule(zm);
}

void zoom_pinch_end(struct aro_server *s, bool cancelled)
{
	struct aro_zoom *zm = &s->zoom;
	(void)cancelled;
	if (!zm->pinching)
		return;
	zm->pinching = false;
	if (!zm->o)
		return;
	if (zm->z > ZOOM_PINCH_HOME)
		go(s, zm->o, 1.0, s->cursor->x, s->cursor->y);
	schedule(zm);
}

/* ── the world changing under it ───────────────────────────────────────── */

void zoom_view_commit(struct aro_server *s, struct aro_view *v)
{
	struct aro_zoom *zm = &s->zoom;
	if (!zm->o)
		return;
	const int i = item_of(zm, v);
	if (i < 0)
		return;
	struct zoom_item *it = &zm->items[i];
	if (it->snap)
		ui_snap_sync(it->snap, v);
	else
		it->snap = ui_snap_create(it->tree, v, 0);     /* its first buffer */
	schedule(zm);
}

void zoom_view_gone(struct aro_server *s, struct aro_view *v)
{
	struct aro_zoom *zm = &s->zoom;
	if (zm->held == v) {
		zm->held = NULL;
		zm->dragging = false;
	}
	const int i = item_of(zm, v);
	if (i < 0)
		return;
	item_free(&zm->items[i]);
	memmove(&zm->items[i], &zm->items[i + 1], (size_t)(zm->n - i - 1) * sizeof *zm->items);
	zm->n--;
	schedule(zm);
}

void zoom_output_gone(struct aro_server *s, struct aro_output *o)
{
	struct aro_zoom *zm = &s->zoom;
	if (zm->pill.o == o) {
		zm->pill.o = NULL;      /* no frame to schedule on a screen going away */
		pill_free(s);
	}
	if (zm->o != o)
		return;
	/* no arranging from here: the output is on its way out */
	while (zm->n > 0)
		item_free(&zm->items[--zm->n]);
	if (zm->tree)
		wlr_scene_node_destroy(&zm->tree->node);
	zm->tree = NULL;
	zm->o = NULL;
	zm->z = 1.0;
	zm->anim = zm->pressed = zm->dragging = zm->pinching = false;
	zm->held = NULL;
}

void zoom_finish(struct aro_server *s)
{
	struct aro_zoom *zm = &s->zoom;
	pill_free(s);
	free(zm->items);
	zm->items = NULL;
	zm->n = zm->cap = 0;
}
