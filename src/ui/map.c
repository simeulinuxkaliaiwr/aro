/*
 * map.c: layout = canvas, mod+o. Instead of the overview, the plane as a
 * map: every window a live card where it lies, the cards joined by soft
 * connectors (the shortest tree through them). The windows fly out of their
 * places into the map and back. The map drags and scrolls as the canvas
 * does; a card takes you to its window, a click on empty map flies the
 * camera there.
 */

#define _DEFAULT_SOURCE /* M_PI */
/* scene.h must come first */
#include "scene.h"

#include "map.h"
#include "aro.h"
#include "core.h"
#include "theme.h"

#include <cairo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input-event-codes.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/util/log.h>

#define MAP_MAX 64
#define MAP_MARGIN 0.10         /* of the screen, round the map */
#define MAP_GAP 110.0           /* plane px: an empty stretch wider than this is squeezed to it */
#define MAP_RADIUS 12           /* a card's corners, with SceneFX */
#define MAP_DRAG 5              /* px a press must move to become a drag */
#define MAP_EDGE 2              /* a card's frame, px */
#define MAP_TAG_PAD 6           /* round a card's title, on its tag */

static ly_box lerp_box(ly_box a, ly_box b, double t)
{
	return (ly_box){ (int)lround(a.x + (b.x - a.x) * t), (int)lround(a.y + (b.y - a.y) * t),
	                 (int)lround(a.w + (b.w - a.w) * t), (int)lround(a.h + (b.h - a.h) * t) };
}

static bool meet(ly_box a, ly_box b, ly_box *out)
{
	const int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
	const int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	const int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
	*out = (ly_box){ x0, y0, x1 - x0, y1 - y0 };
	return x1 > x0 && y1 > y0;
}

static void schedule(struct aro_server *s)
{
	struct aro_output *o;
	wl_list_for_each(o, &s->outputs, link)
		wlr_output_schedule_frame(o->wlr_output);
}

static double ease(double t)
{
	return 1.0 - pow(1.0 - t, 3.0);
}

static void rgba(uint32_t c, double *r, double *g, double *b, double *a)
{
	*r = ((c >> 24) & 0xff) / 255.0;
	*g = ((c >> 16) & 0xff) / 255.0;
	*b = ((c >> 8) & 0xff) / 255.0;
	*a = (c & 0xff) / 255.0;
}

/* ── squeezing the empty plane ─────────────────────────────────────────
 * Along each axis, the stretches no window covers shrink to MAP_GAP: one
 * window far away does not make every card tiny, and the order (what lies
 * left of what, above what) stays as it is. Covered stretches keep their size. */

static int cmp_double(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

/* lo[i]..hi[i]: what the windows (and the screen) cover along this axis */
static void squeeze_build(struct map_squeeze *q, const double *lo, const double *hi, int n)
{
	double p[2 * MAP_MAX + 4];
	int np = 0;
	for (int i = 0; i < n; i++) {
		p[np++] = lo[i];
		p[np++] = hi[i];
	}
	qsort(p, np, sizeof *p, cmp_double);
	q->n = 0;
	double at = 0;
	for (int i = 0; i < np; i++) {
		if (q->n > 0 && p[i] == q->src[q->n - 1])
			continue;
		if (q->n > 0) {
			/* this stretch: covered by something, or empty */
			const double a = q->src[q->n - 1], b = p[i], mid = (a + b) / 2;
			bool covered = false;
			for (int k = 0; k < n && !covered; k++)
				covered = lo[k] <= mid && mid <= hi[k];
			at += covered ? b - a : fmin(b - a, MAP_GAP);
		}
		q->src[q->n] = p[i];
		q->dst[q->n] = at;
		q->n++;
	}
}

static double squeeze(const struct map_squeeze *q, double x)
{
	if (q->n == 0)
		return x;
	if (x <= q->src[0])
		return q->dst[0] + (x - q->src[0]);
	for (int i = 1; i < q->n; i++)
		if (x <= q->src[i]) {
			const double s = q->src[i] - q->src[i - 1];
			return q->dst[i - 1] + (s > 0 ? (x - q->src[i - 1]) / s * (q->dst[i] - q->dst[i - 1]) : 0);
		}
	return q->dst[q->n - 1] + (x - q->src[q->n - 1]);
}

static double unsqueeze(const struct map_squeeze *q, double y)
{
	if (q->n == 0)
		return y;
	if (y <= q->dst[0])
		return q->src[0] + (y - q->dst[0]);
	for (int i = 1; i < q->n; i++)
		if (y <= q->dst[i]) {
			const double d = q->dst[i] - q->dst[i - 1];
			return q->src[i - 1] + (d > 0 ? (y - q->dst[i - 1]) / d * (q->src[i] - q->src[i - 1]) : 0);
		}
	return q->src[q->n - 1] + (y - q->dst[q->n - 1]);
}

/* the map's ground: the background, lifted a little toward the text, so cards
 * the colour of the background (a terminal on a matching theme) still show */
static uint32_t ground(const struct q_theme *th)
{
	uint32_t out = 0xff;
	for (int sh = 24; sh >= 8; sh -= 8) {
		const int a = (th->bg >> sh) & 0xff, b = (th->ink >> sh) & 0xff;
		out |= (uint32_t)(a + (b - a) * 6 / 100) << sh;
	}
	return out;
}

static double lum(uint32_t c)
{
	return (0.299 * ((c >> 24) & 0xff) + 0.587 * ((c >> 16) & 0xff) + 0.114 * ((c >> 8) & 0xff)) / 255.0;
}

/* a card's frame: the border colour, unless it is lost on the ground; then dim text */
static uint32_t card_edge(const struct q_theme *th)
{
	return fabs(lum(th->line) - lum(ground(th))) > 0.08 ? th->line : (th->dim & 0xffffff00) | 0x90;
}

/* the plane's box as it lies on the map */
static ly_box to_map(const struct aro_map *m, ly_box b)
{
	const double x0 = squeeze(&m->sx, b.x), x1 = squeeze(&m->sx, b.x + b.w);
	const double y0 = squeeze(&m->sy, b.y), y1 = squeeze(&m->sy, b.y + b.h);
	const int x = (int)lround(m->ox + (x0 - m->x0) * m->k), y = (int)lround(m->oy + (y0 - m->y0) * m->k);
	return (ly_box){ x, y, (int)lround(m->ox + (x1 - m->x0) * m->k) - x,
	                 (int)lround(m->oy + (y1 - m->y0) * m->k) - y };
}

/* ── the art: dots, lines, the screen ──────────────────────────────────── */

/* a polyline whose bends are rounded off, radius r at most */
static void rounded_path(cairo_t *cr, const double *x, const double *y, int n, double r)
{
	cairo_move_to(cr, x[0], y[0]);
	for (int i = 1; i < n - 1; i++) {
		const double l0 = hypot(x[i] - x[i - 1], y[i] - y[i - 1]);
		const double l1 = hypot(x[i + 1] - x[i], y[i + 1] - y[i]);
		const double rr = fmin(r, fmin(l0, l1) / 2);
		if (rr < 0.5) {
			cairo_line_to(cr, x[i], y[i]);
			continue;
		}
		const double ax = x[i] - (x[i] - x[i - 1]) / l0 * rr, ay = y[i] - (y[i] - y[i - 1]) / l0 * rr;
		const double bx = x[i] + (x[i + 1] - x[i]) / l1 * rr, by = y[i] + (y[i + 1] - y[i]) / l1 * rr;
		cairo_line_to(cr, ax, ay);
		/* a quarter circle, near enough: control points 55 % of the way to the corner */
		cairo_curve_to(cr, ax + (x[i] - ax) * 0.55, ay + (y[i] - ay) * 0.55,
		               bx + (x[i] - bx) * 0.55, by + (y[i] - by) * 0.55, bx, by);
	}
	cairo_line_to(cr, x[n - 1], y[n - 1]);
}

/* the connector from card a to card b: out of the side facing b, square bends, into b */
static int elbow(ly_box a, ly_box b, double *x, double *y)
{
	const double acx = a.x + a.w / 2.0, acy = a.y + a.h / 2.0, bcx = b.x + b.w / 2.0, bcy = b.y + b.h / 2.0;
	const double gapx = fabs(bcx - acx) - (a.w + b.w) / 2.0, gapy = fabs(bcy - acy) - (a.h + b.h) / 2.0;
	const double out = 3;
	if (gapx >= gapy) {
		/* side by side: out of a's side, across, into b's side */
		const double sx = bcx > acx ? a.x + a.w + out : a.x - out;
		const double ex = bcx > acx ? b.x - out : b.x + b.w + out;
		const double mx = (sx + ex) / 2;
		x[0] = sx; y[0] = acy; x[1] = mx; y[1] = acy; x[2] = mx; y[2] = bcy; x[3] = ex; y[3] = bcy;
	} else {
		/* one over the other: out of a's top or bottom, along, into b's; under a card is its title */
		const double sy = bcy > acy ? a.y + a.h + out : a.y - out;
		const double ey = bcy > acy ? b.y - out : b.y + b.h + out;
		const double my = (sy + ey) / 2;
		x[0] = acx; y[0] = sy; x[1] = acx; y[1] = my; x[2] = bcx; y[2] = my; x[3] = bcx; y[3] = ey;
	}
	return 4;
}

static void draw_art(struct aro_server *s)
{
	struct aro_map *m = &s->map;
	struct aro_output *o = m->o;
	const struct q_theme *th = &s->cfg.theme;
	const float k = o->scale > 0 ? o->scale : 1.0f;
	const int w = o->box.w, h = o->box.h;
	cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(w * k + 0.5), (int)(h * k + 0.5));
	cairo_t *cr = cairo_create(surf);
	cairo_scale(cr, k, k);
	cairo_translate(cr, -o->box.x, -o->box.y);
	double r, g, b, a;

	/* the plane's grid, at the map's scale, faint */
	rgba(th->ink, &r, &g, &b, &a);
	const double step = 28.0;
	{
		cairo_set_source_rgba(cr, r, g, b, 0.08);
		const double sx = fmod(m->ox - o->box.x, step), sy = fmod(m->oy - o->box.y, step);
		for (double y = o->box.y + sy; y < o->box.y + h; y += step)
			for (double x = o->box.x + sx; x < o->box.x + w; x += step) {
				cairo_new_sub_path(cr);
				cairo_arc(cr, x, y, 1.2, 0, 2 * M_PI);
			}
		cairo_fill(cr);
	}

	/* the soft lines: the shortest tree through the cards' middles (Prim) */
	const int n = m->n;
	bool in[MAP_MAX] = { 0 };
	double best[MAP_MAX];
	int from[MAP_MAX];
	for (int i = 0; i < n; i++) {
		best[i] = INFINITY;
		from[i] = -1;
	}
	rgba(th->accent, &r, &g, &b, &a);
	if (n > 0)
		best[0] = 0;
	for (int step_i = 0; step_i < n; step_i++) {
		int u = -1;
		for (int i = 0; i < n; i++)
			if (!in[i] && (u < 0 || best[i] < best[u]))
				u = i;
		in[u] = true;
		if (from[u] >= 0) {
			const ly_box A = m->items[from[u]].at, B = m->items[u].at;
			double px[4], py[4];
			const int np = elbow(A, B, px, py);
			for (int pass = 0; pass < 2; pass++) {
				rounded_path(cr, px, py, np, 16);
				cairo_set_line_width(cr, pass ? 1.8 : 9.0);
				cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
				cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
				cairo_set_source_rgba(cr, r, g, b, pass ? 0.8 : 0.13);
				cairo_stroke(cr);
			}
			/* a small knot where the line meets each card */
			cairo_set_source_rgba(cr, r, g, b, 0.9);
			cairo_new_sub_path(cr);
			cairo_arc(cr, px[0], py[0], 3.0, 0, 2 * M_PI);
			cairo_new_sub_path(cr);
			cairo_arc(cr, px[np - 1], py[np - 1], 3.0, 0, 2 * M_PI);
			cairo_fill(cr);
		}
		for (int i = 0; i < n; i++) {
			if (in[i])
				continue;
			const ly_box A = m->items[u].at, B = m->items[i].at;
			const double d = hypot((A.x + A.w / 2.0) - (B.x + B.w / 2.0), (A.y + A.h / 2.0) - (B.y + B.h / 2.0));
			if (d < best[i]) {
				best[i] = d;
				from[i] = u;
			}
		}
	}

	cairo_destroy(cr);
	struct wlr_buffer *buf = ui_surface_buffer(surf);
	if (!buf)
		return;
	if (!m->art)
		m->art = wlr_scene_buffer_create(m->tree, buf);
	else
		wlr_scene_buffer_set_buffer(m->art, buf);
	wlr_buffer_drop(buf);
	if (m->art) {
		wlr_scene_node_set_position(&m->art->node, o->box.x, o->box.y);
		wlr_scene_buffer_set_dest_size(m->art, w, h);
		/* the cards go over the lines */
		wlr_scene_node_lower_to_bottom(&m->art->node);
		if (m->scrim)
			wlr_scene_node_lower_to_bottom(&m->scrim->node);
	}
}

/* ── building and taking down ──────────────────────────────────────────── */

static void item_finish(struct map_item *it)
{
	qtext_finish(&it->label);
	if (it->tree)
		wlr_scene_node_destroy(&it->tree->node);      /* takes the snap with it */
	it->tree = NULL;
	it->snap = NULL;
}

static void teardown(struct aro_server *s)
{
	struct aro_map *m = &s->map;
	for (int i = 0; i < m->n; i++)
		item_finish(&m->items[i]);
	free(m->items);
	m->items = NULL;
	m->n = 0;
	if (m->has_caption)
		qtext_finish(&m->caption);
	m->has_caption = false;
	if (m->tree)
		wlr_scene_node_destroy(&m->tree->node);
	m->tree = NULL;
	m->scrim = NULL;
	m->art = NULL;
	m->shown = m->open = false;
	m->o = NULL;
}

/* how far back the map stands for n windows: few get big cards, many small ones */
static double zoom_for(int n)
{
	return n <= 1 ? 0.66 : n <= 2 ? 0.58 : n <= 4 ? 0.5 : n <= 8 ? 0.4 : n <= 16 ? 0.3 : 0.24;
}

/* plane to map: the empty plane squeezed, then the windows fitted (the screen, with none) */
static void fit(struct aro_server *s)
{
	struct aro_map *m = &s->map;
	const ly_box u = usable_area(m->o);
	double lx[MAP_MAX + 1], hx[MAP_MAX + 1], ly_[MAP_MAX + 1], hy[MAP_MAX + 1];
	int n = 0;
	for (int i = 0; i < m->n; i++, n++) {
		const ly_box b = view_target(m->items[i].view);
		lx[n] = b.x; hx[n] = b.x + b.w;
		ly_[n] = b.y; hy[n] = b.y + b.h;
	}
	if (n == 0) {
		lx[n] = u.x; hx[n] = u.x + u.w; ly_[n] = u.y; hy[n] = u.y + u.h;
		n++;
	}
	squeeze_build(&m->sx, lx, hx, n);
	squeeze_build(&m->sy, ly_, hy, n);

	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
	for (int i = 0; i < n; i++) {
		x0 = fmin(x0, squeeze(&m->sx, lx[i]));
		x1 = fmax(x1, squeeze(&m->sx, hx[i]));
		y0 = fmin(y0, squeeze(&m->sy, ly_[i]));
		y1 = fmax(y1, squeeze(&m->sy, hy[i]));
	}
	const ly_box area = { u.x + (int)(u.w * MAP_MARGIN), u.y + (int)(u.h * MAP_MARGIN),
	                      (int)(u.w * (1 - 2 * MAP_MARGIN)), (int)(u.h * (1 - 2 * MAP_MARGIN)) };
	const double k = fmin(fmin(area.w / (x1 - x0), area.h / (y1 - y0)), zoom_for(m->n));
	m->k = k;
	m->x0 = x0;
	m->y0 = y0;
	m->ox = area.x + (area.w - (x1 - x0) * k) / 2.0;
	m->oy = area.y + (area.h - (y1 - y0) * k) / 2.0;
	for (int i = 0; i < m->n; i++)
		m->items[i].at = to_map(m, view_target(m->items[i].view));
}

static bool build(struct aro_server *s, struct aro_output *o)
{
	struct aro_map *m = &s->map;
	m->o = o;
	m->ws = o->cur_ws;
	m->tree = wlr_scene_tree_create(s->l_overview);
	if (!m->tree)
		return false;
	float col[4];
	ui_color(ground(&s->cfg.theme), col);
	col[3] = 0;
	m->scrim = wlr_scene_rect_create(m->tree, o->box.w, o->box.h, col);
	if (m->scrim)
		wlr_scene_node_set_position(&m->scrim->node, o->box.x, o->box.y);

	m->items = calloc(MAP_MAX, sizeof *m->items);
	if (!m->items)
		return false;
	struct aro_view *v;
	/* oldest first, so the newest card lies on top */
	wl_list_for_each_reverse(v, &s->views, link) {
		if (m->n == MAP_MAX)
			break;
		if (!view_on_plane(v) || v->fullscreen || v->output != o || v->workspace != o->cur_ws)
			continue;
		struct map_item *it = &m->items[m->n];
		it->view = v;
		it->tree = wlr_scene_tree_create(m->tree);
		if (!it->tree)
			continue;
		ui_color(card_edge(&s->cfg.theme), col);
		it->edge = wlr_scene_rect_create(it->tree, 1, 1, col);
		it->snap = ui_snap_create(it->tree, v, MAP_RADIUS - MAP_EDGE);
#ifdef ARO_EFFECTS
		if (it->edge)
			wlr_scene_rect_set_corner_radius(it->edge, MAP_RADIUS);
#endif
		/* the title sits on a tag inside the card's foot: neighbours never cover it */
		ui_color((ground(&s->cfg.theme) & 0xffffff00) | 0xd8, col);
		it->tag = wlr_scene_rect_create(it->tree, 1, 1, col);
		if (it->tag)
			wlr_scene_node_set_enabled(&it->tag->node, false);
#ifdef ARO_EFFECTS
		if (it->tag)
			wlr_scene_rect_set_corner_radius(it->tag, 6);
#endif
		if (qtext_init(&it->label, it->tree, s->cfg.theme.font_small)) {
			qtext_show(&it->label, false);
		}
		m->n++;
	}
	fit(s);
	/* in a corner, quietly: where this is */
	if (qtext_init(&m->caption, m->tree, s->cfg.theme.font)) {
		m->has_caption = true;
		char line[96];
		snprintf(line, sizeof line, "workspace %d  ·  %d window%s", o->cur_ws + 1, m->n, m->n == 1 ? "" : "s");
		qtext_set(&m->caption, line, s->cfg.theme.dim, o->scale, 600);
		const ly_box u = usable_area(o);
		qtext_move(&m->caption, u.x + 28, u.y + 22);
		qtext_show(&m->caption, false);
	}
	/* each title as wide as its card */
	for (int i = 0; i < m->n; i++) {
		const char *t = view_title(m->items[i].view), *app = view_app_id(m->items[i].view);
		const int room = m->items[i].at.w - 4 * MAP_TAG_PAD;
		qtext_set(&m->items[i].label, t && *t ? t : app ? app : "", s->cfg.theme.ink, o->scale,
		          room > 30 ? room : 30);
	}
	draw_art(s);
	return true;
}

/* ── open, close ───────────────────────────────────────────────────────── */

static void animate(struct aro_server *s, double to)
{
	struct aro_map *m = &s->map;
	m->p_from = m->p;
	m->p_to = to;
	m->p_start = aro_now_ms();
	schedule(s);
}

bool map_wants(struct aro_server *s)
{
	struct aro_output *o = aro_focused_output(s);
	return o && ws_canvas(s, o, o->cur_ws);
}

void map_init(struct aro_server *s)
{
	s->map = (struct aro_map){ .sel = -1 };
}

void map_finish(struct aro_server *s)
{
	teardown(s);
}

bool map_active(struct aro_server *s)
{
	return s->map.open;
}

void map_close(struct aro_server *s)
{
	struct aro_map *m = &s->map;
	if (!m->open)
		return;
	m->open = false;
	m->pressed = false;
	if (m->dragging)
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
	m->dragging = false;
	for (int i = 0; i < m->n; i++) {
		qtext_show(&m->items[i].label, false);
		if (m->items[i].tag)
			wlr_scene_node_set_enabled(&m->items[i].tag->node, false);
	}
	if (m->has_caption)
		qtext_show(&m->caption, false);
	animate(s, 0);
	pointer_motion_common(s, aro_now_ms());
}

void map_toggle(struct aro_server *s)
{
	struct aro_map *m = &s->map;
	if (m->open) {
		map_close(s);
		return;
	}
	struct aro_output *o = aro_focused_output(s);
	if (!o || !ws_canvas(s, o, o->cur_ws) || aro_locked(s))
		return;
	if (m->shown)
		teardown(s);            /* still closing: start again from here */
	if (!build(s, o)) {
		teardown(s);
		return;
	}
	m->shown = m->open = true;
	m->p = 0;
	/* the focused window starts chosen */
	m->sel = -1;
	for (int i = 0; i < m->n; i++)
		if (m->items[i].view == s->focused)
			m->sel = i;
	wlr_seat_pointer_notify_clear_focus(s->seat);
	animate(s, 1);
}

/* ── every frame ───────────────────────────────────────────────────────── */

bool map_tick(struct aro_server *s, uint32_t now)
{
	struct aro_map *m = &s->map;
	if (!m->shown)
		return false;
	const int dur = s->cfg.theme.overview_ms > 0 ? s->cfg.theme.overview_ms : 1;
	double t = (double)(now - m->p_start) / dur;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	m->p = m->p_from + (m->p_to - m->p_from) * ease(t);
	const double e = m->p;
	if (m->art_dirty && m->open) {
		m->art_dirty = false;
		draw_art(s);
	}

	float col[4];
	ui_color(ground(&s->cfg.theme), col);
	col[3] *= (float)e;          /* the map is its own surface: nothing shows through */
	if (m->scrim)
		wlr_scene_rect_set_color(m->scrim, col);
	if (m->art)
		wlr_scene_buffer_set_opacity(m->art, (float)(e * e));

	const ly_box screen = m->o->box;
	for (int i = 0; i < m->n; i++) {
		struct map_item *it = &m->items[i];
		/* from where the window is now (the camera may be flying) to its card */
		const ly_box b = lerp_box(view_target(it->view), it->at, e);
		const bool chosen = i == m->sel && m->open;
		ly_box vis;
		const bool on = meet(b, screen, &vis);
		wlr_scene_node_set_enabled(&it->tree->node, on);
		if (!on)
			continue;
		if (it->edge) {
			ui_color(chosen ? s->cfg.theme.accent : card_edge(&s->cfg.theme), col);
			wlr_scene_rect_set_color(it->edge, col);
			wlr_scene_node_set_position(&it->edge->node, vis.x, vis.y);
			wlr_scene_rect_set_size(it->edge, vis.w, vis.h);
		}
		const int bw = chosen ? MAP_EDGE + 1 : MAP_EDGE;
		const ly_box in = { b.x + bw, b.y + bw, b.w - 2 * bw, b.h - 2 * bw };
		if (it->snap && in.w > 0 && in.h > 0) {
			ly_box cut;
			if (meet(in, screen, &cut))
				ui_snap_place(it->snap, in, cut);
		}
		/* the title's tag, bottom left inside the card */
		const int lw = it->label.w, lh = it->label.h;
		const ly_box tag = { b.x + MAP_TAG_PAD, b.y + b.h - lh - 3 * MAP_TAG_PAD / 2 - MAP_EDGE,
		                     lw + 2 * MAP_TAG_PAD, lh + MAP_TAG_PAD };
		if (it->tag) {
			wlr_scene_node_set_position(&it->tag->node, tag.x, tag.y);
			wlr_scene_rect_set_size(it->tag, tag.w, tag.h);
		}
		qtext_move(&it->label, tag.x + MAP_TAG_PAD, tag.y + MAP_TAG_PAD / 2);
	}
	if (t >= 1 && m->p_to >= 1) {
		for (int i = 0; i < m->n; i++) {
			struct map_item *it = &m->items[i];
			/* a card too small to hold its title goes without */
			const bool fits = it->label.w + 4 * MAP_TAG_PAD <= it->at.w && it->label.h + 4 * MAP_TAG_PAD <= it->at.h;
			qtext_show(&it->label, fits);
			if (it->tag)
				wlr_scene_node_set_enabled(&it->tag->node, fits);
		}
		if (m->has_caption)
			qtext_show(&m->caption, true);
	}
	if (t >= 1 && m->p_to <= 0) {
		teardown(s);
		return false;
	}
	return t < 1;
}

/* ── input ─────────────────────────────────────────────────────────────── */

static int item_at(struct aro_map *m, double x, double y)
{
	for (int i = m->n - 1; i >= 0; i--) {
		const ly_box b = m->items[i].at;
		if (x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h)
			return i;
	}
	return -1;
}

/* go to v: the map folds back while the camera flies to it */
static void pick(struct aro_server *s, int i)
{
	struct aro_map *m = &s->map;
	if (i < 0 || i >= m->n)
		return;
	struct aro_view *v = m->items[i].view;
	map_close(s);
	aro_focus(s, v);
	int dx, dy;
	canvas_show(s, v, &dx, &dy);
	if (s->cfg.focus_follows_mouse)
		cursor_warp_to_box(s, view_target(v), dx, dy);
}

/* the whole map moves by dx, dy: cards, lines and dots together */
static void slide_map(struct aro_server *s, double dx, double dy)
{
	struct aro_map *m = &s->map;
	if (dx == 0 && dy == 0)
		return;
	m->ox += dx;
	m->oy += dy;
	for (int i = 0; i < m->n; i++)
		m->items[i].at = to_map(m, view_target(m->items[i].view));
	m->art_dirty = true;
	schedule(s);
}

void map_pointer_motion(struct aro_server *s, double x, double y)
{
	struct aro_map *m = &s->map;
	if (m->pressed && !m->dragging &&
	    (fabs(x - m->press_x) > MAP_DRAG || fabs(y - m->press_y) > MAP_DRAG)) {
		m->dragging = true;
		m->drag_x = m->press_x;
		m->drag_y = m->press_y;
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "grabbing");
	}
	if (m->dragging) {
		slide_map(s, x - m->drag_x, y - m->drag_y);
		m->drag_x = x;
		m->drag_y = y;
		return;
	}
	const int i = item_at(m, x, y);
	if (i >= 0 && i != m->sel) {
		m->sel = i;
		schedule(s);
	}
}

void map_pointer_button(struct aro_server *s, uint32_t button, bool pressed)
{
	struct aro_map *m = &s->map;
	if (button != BTN_LEFT) {
		if (pressed)
			map_close(s);
		return;
	}
	if (pressed) {
		m->pressed = true;
		m->press_x = s->cursor->x;
		m->press_y = s->cursor->y;
		return;
	}
	if (!m->pressed)
		return;
	m->pressed = false;
	if (m->dragging) {
		/* a drag only moved the map: nothing is picked */
		m->dragging = false;
		wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "default");
		return;
	}
	const double x = s->cursor->x, y = s->cursor->y;
	const int i = item_at(m, x, y);
	if (i >= 0) {
		pick(s, i);
		return;
	}
	/* empty map: the camera goes there */
	struct aro_output *o = m->o;
	const double px = unsqueeze(&m->sx, m->x0 + (x - m->ox) / m->k);
	const double py = unsqueeze(&m->sy, m->y0 + (y - m->oy) / m->k);
	map_close(s);
	canvas_look_at(s, o, px, py);
}

void map_pointer_axis(struct aro_server *s, bool horizontal, double delta)
{
	/* scrolling down shows what is below: the map moves up */
	const double d = -delta * 4.0;
	slide_map(s, horizontal ? d : 0, horizontal ? 0 : d);
}

void map_key(struct aro_server *s, uint32_t mods, xkb_keysym_t sym)
{
	struct aro_map *m = &s->map;
	/* the overview's own bind closes the map it stands in for */
	const uint32_t care = WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO;
	for (int i = 0; i < s->cfg.nbinds; i++) {
		const struct q_bind *b = &s->cfg.binds[i];
		if (b->action == Q_OVERVIEW && !b->button && b->sym == sym && b->mods == (mods & care)) {
			map_close(s);
			return;
		}
	}
	ly_edge e;
	switch (sym) {
	case XKB_KEY_Escape:
		map_close(s);
		return;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		pick(s, m->sel);
		return;
	case XKB_KEY_Left: case XKB_KEY_h: case XKB_KEY_a: e = LY_LEFT; break;
	case XKB_KEY_Right: case XKB_KEY_l: case XKB_KEY_d: e = LY_RIGHT; break;
	case XKB_KEY_Up: case XKB_KEY_k: case XKB_KEY_w: e = LY_UP; break;
	case XKB_KEY_Down: case XKB_KEY_j: case XKB_KEY_s: e = LY_DOWN; break;
	case XKB_KEY_Tab:
		if (m->n > 0)
			m->sel = (m->sel + 1) % m->n;
		schedule(s);
		return;
	default:
		return;
	}
	if (m->n == 0)
		return;
	if (m->sel < 0) {
		m->sel = 0;
	} else {
		ly_box boxes[MAP_MAX];
		int idx[MAP_MAX], k = 0;
		for (int i = 0; i < m->n; i++)
			if (i != m->sel) {
				boxes[k] = m->items[i].at;
				idx[k++] = i;
			}
		const int at = ly_pick(boxes, k, m->items[m->sel].at, e);
		if (at >= 0)
			m->sel = idx[at];
	}
	schedule(s);
}

/* ── the world changing under it ───────────────────────────────────────── */

void map_view_commit(struct aro_server *s, struct aro_view *v)
{
	struct aro_map *m = &s->map;
	if (!m->shown)
		return;
	for (int i = 0; i < m->n; i++)
		if (m->items[i].view == v && m->items[i].snap)
			ui_snap_sync(m->items[i].snap, v);
}

void map_view_gone(struct aro_server *s, struct aro_view *v)
{
	struct aro_map *m = &s->map;
	if (!m->shown)
		return;
	for (int i = 0; i < m->n; i++) {
		if (m->items[i].view != v)
			continue;
		item_finish(&m->items[i]);
		memmove(&m->items[i], &m->items[i + 1], (size_t)(m->n - i - 1) * sizeof *m->items);
		m->n--;
		if (m->sel == i)
			m->sel = -1;
		else if (m->sel > i)
			m->sel--;
		draw_art(s);
		schedule(s);
		return;
	}
}

void map_output_gone(struct aro_server *s, struct aro_output *o)
{
	if (s->map.shown && s->map.o == o)
		teardown(s);
}
