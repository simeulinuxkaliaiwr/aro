/* arrange.c: where windows go: tiling, monocle, the scroll strip, workspace slides */

/* scene.h must come first */
#include <math.h>
#include "scene.h"

#include "bar.h"
#include "config.h"
#include "aro.h"
#include "core.h"
#include "ghost.h"
#include "idle.h"
#include "ipc.h"

#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

/* tiling area after exclusive zones and bar */
ly_box usable_area(struct aro_output *o)
{
	ly_box u = o->usable;
	if (u.w <= 0 || u.h <= 0)
		u = o->box;
	u.h -= bar_height(&o->bar);
	return u;
}

ly_box aro_output_usable(struct aro_output *o)
{
	return usable_area(o);
}

enum q_layout ws_layout(struct aro_server *s, struct aro_output *o,
                               int ws)
{
	if (o && ws >= 0 && ws < ARO_MAX_WS &&
	    o->ws_layout[ws] != Q_LAYOUT_INHERIT)
		return (enum q_layout)o->ws_layout[ws];
	return config_ws_layout(&s->cfg, ws);
}

bool ws_monocle(struct aro_server *s, struct aro_output *o, int ws)
{
	return o && ws_layout(s, o, ws) == Q_LAYOUT_MONOCLE;
}

/* what a lone tiled window gets: the usable area inside the outer gap */
static ly_box monocle_box(struct aro_output *o)
{
	ly_box b = usable_area(o);
	int g = o->server->cfg.theme.outer_gap;
	b.x += g;
	b.y += g;
	b.w = b.w > 2 * g ? b.w - 2 * g : 1;
	b.h = b.h > 2 * g ? b.h - 2 * g : 1;
	return b;
}

/* layout = scroll: side-by-side splits make columns on a strip, stacked splits share one */
static bool node_under(ly_node *x, ly_node *anc)
{
	for (; x; x = x->parent)
		if (x == anc)
			return true;
	return false;
}

/* the column a leaf lives in: go down through side-by-side splits only */
static ly_node *scroll_column(ly_node *root, ly_node *leaf)
{
	ly_node *n = root;
	while (n && n->kind == LY_SPLIT && n->dir == LY_ROW)
		n = node_under(leaf, n->a) ? n->a : n->b;
	return n;
}

static int scroll_columns(ly_node *n, ly_node **out, int max, int count)
{
	if (!n || count >= max)
		return count;
	if (n->kind == LY_SPLIT && n->dir == LY_ROW) {
		count = scroll_columns(n->a, out, max, count);
		return scroll_columns(n->b, out, max, count);
	}
	out[count] = n;
	return count + 1;
}

/* the windows of a column, top to bottom, sharing its height by the tree's ratios */
static void scroll_stack(ly_node *n, ly_box b, int gap)
{
	if (n->kind != LY_SPLIT) {
		n->box = b;
		return;
	}
	int room = b.h - gap;
	int ha = (int)(room * n->ratio + 0.5);
	ha = ha < 1 ? 1 : ha > room - 1 ? room - 1 : ha;
	scroll_stack(n->a, (ly_box){ b.x, b.y, b.w, ha }, gap);
	scroll_stack(n->b, (ly_box){ b.x, b.y + ha + gap, b.w, room - ha }, gap);
}

static void scroll_place(struct aro_server *s, struct aro_output *o, int ws)
{
	ly_node *cols[256];
	int n = scroll_columns(o->ws[ws], cols, 256, 0);
	const int g = s->cfg.theme.outer_gap, gap = s->cfg.theme.gap;
	ly_box u = usable_area(o);
	ly_box view = { u.x + g, u.y + g, u.w - 2 * g, u.h - 2 * g };
	if (n == 0 || view.w < 1 || view.h < 1)
		return;

	int x[256], w[256], f = -1, end = 0;
	for (int i = 0; i < n; i++) {
		/* a column is as wide as its widest window asked to be */
		ly_node *leaves[256];
		int nl = ly_collect(cols[i], leaves, 256);
		double share = 0;
		for (int k = 0; k < nl; k++) {
			struct aro_view *v = leaves[k]->user;
			if (v && v->scroll_w > share)
				share = v->scroll_w;
			if (v && v == s->focused)
				f = i;
		}
		w[i] = (int)((share > 0 ? share : s->cfg.scroll_width) * view.w + 0.5);
		if (w[i] < s->cfg.theme.min)
			w[i] = s->cfg.theme.min;
		if (w[i] > view.w)
			w[i] = view.w;
		x[i] = end;
		end += w[i] + gap;
	}
	const int total = end - gap;

	/* move just enough to show the focused column, its neighbours peeking in */
	double off = o->scroll[ws];
	if (f >= 0) {
		int peek = s->cfg.scroll_peek;
		int left = f > 0 ? peek + gap : 0;
		int right = f < n - 1 ? peek + gap : 0;
		if (w[f] + left + right > view.w)
			left = right = 0;       /* no room to peek beside a wide column */
		if (x[f] + w[f] + right > off + view.w)
			off = x[f] + w[f] + right - view.w;
		if (x[f] - left < off)
			off = x[f] - left;      /* last: a wide column shows its left edge */
	}
	double max = total > view.w ? total - view.w : 0;
	off = off > max ? max : off < 0 ? 0 : off;
	o->scroll[ws] = off;

	for (int i = 0; i < n; i++)
		scroll_stack(cols[i], (ly_box){ view.x + x[i] - (int)off, view.y, w[i], view.h }, gap);
}

/* the width share of v's column: its widest window's */
double column_share(struct aro_server *s, struct aro_view *v)
{
	ly_node *leaves[256];
	int n = ly_collect(scroll_column(v->output->ws[v->workspace], v->node), leaves, 256);
	double share = 0;
	for (int i = 0; i < n; i++) {
		struct aro_view *lv = leaves[i]->user;
		if (lv && lv->scroll_w > share)
			share = lv->scroll_w;
	}
	return share > 0 ? share : s->cfg.scroll_width;
}

void column_set_share(struct aro_view *v, double share, double prev)
{
	ly_node *leaves[256];
	int n = ly_collect(scroll_column(v->output->ws[v->workspace], v->node), leaves, 256);
	for (int i = 0; i < n; i++) {
		struct aro_view *lv = leaves[i]->user;
		if (lv) {
			lv->scroll_w = share;
			lv->scroll_w_prev = prev;
		}
	}
}

/* for a drop or a new window beside v on a scroll workspace: its whole column */
ly_node *scroll_beside(struct aro_server *s, struct aro_output *o, int ws, ly_node *leaf)
{
	if (!leaf || ws_layout(s, o, ws) != Q_LAYOUT_SCROLL)
		return leaf;
	return scroll_column(o->ws[ws], leaf);
}

/* a drop beside a window on a strip lands beside its column: preview that */
ly_box drop_target_box(struct aro_server *s, struct aro_view *t, ly_edge e)
{
	ly_box b = t->node->box;
	if ((e == LY_LEFT || e == LY_RIGHT) && ws_layout(s, t->output, t->workspace) == Q_LAYOUT_SCROLL) {
		ly_node *col = scroll_column(t->output->ws[t->workspace], t->node);
		ly_node *first = ly_first_leaf(col), *last = ly_last_leaf(col);
		int y1 = last->box.y + last->box.h;
		b = (ly_box){ first->box.x, first->box.y, first->box.w, y1 - first->box.y };
	}
	return b;
}

bool aro_same_column(struct aro_view *a, struct aro_view *b)
{
	if (!a->node || !b->node || a->output != b->output || a->workspace != b->workspace ||
	    ws_layout(a->server, a->output, a->workspace) != Q_LAYOUT_SCROLL)
		return a == b;
	ly_node *root = a->output->ws[a->workspace];
	return scroll_column(root, a->node) == scroll_column(root, b->node);
}

/* lay out one workspace's tree, then the scroll strip if that is its layout */
void ws_arrange(struct aro_server *s, struct aro_output *o, int ws)
{
	if (!o || ws < 0 || ws >= ARO_MAX_WS || !o->ws[ws])
		return;
	ly_arrange(o->ws[ws], usable_area(o), &(ly_metrics){
		.gap = s->cfg.theme.gap, .outer_gap = s->cfg.theme.outer_gap,
		.min = s->cfg.theme.min });
	if (ws_layout(s, o, ws) == Q_LAYOUT_SCROLL)
		scroll_place(s, o, ws);
}

bool aro_view_clipped(struct aro_view *v)
{
	if (v->fullscreen || !v->output)
		return false;
	/* a canvas window past the edge is off screen, not on the next one; one held is not cut */
	const struct aro_server *s = v->server;
	if (s->grabbed == v && s->cursor_mode == ARO_CURSOR_MOVE)
		return false;
	return v->node ? ws_layout(v->server, v->output, v->workspace) == Q_LAYOUT_SCROLL
	               : view_on_plane(v);
}

/* final target geometry */
ly_box view_target(struct aro_view *v)
{
	if (v->fullscreen)
		return v->output ? v->output->box : (ly_box){ 0, 0, 1, 1 };
	if (v->floating)
		return v->fbox;
	if (v->node && ws_monocle(v->server, v->output, v->workspace))
		return monocle_box(v->output);
	if (v->node)
		return v->node->box;
	return (ly_box){ 0, 0, 1, 1 };
}

/* workspace root; parked views use orphan root */
ly_node **view_ws_root(struct aro_view *v)
{
	if (v->output)
		return &v->output->ws[v->workspace];
	return &v->server->orphan_ws[v->workspace];
}

/* runtime override, else config */
/* insert into a workspace tree; forced dir beats dwindle */
ly_node *tree_insert(struct aro_server *s, struct aro_output *o,
                            int ws, struct aro_view *v, ly_node *target,
                            ly_dir dir, bool forced)
{
	ly_node **root = &o->ws[ws];
	ly_node *leaf;

	if (!*root) {
		leaf = *root = ly_leaf(v);
	} else {
		bool dwindle = ws_layout(s, o, ws) == Q_LAYOUT_DWINDLE;
		bool scroll = ws_layout(s, o, ws) == Q_LAYOUT_SCROLL;
		/* dwindle continues the spiral; a scroll strip grows at its end */
		if (!target)
			target = dwindle || scroll ? ly_last_leaf(*root) : ly_first_leaf(*root);
		if (dwindle && !forced)
			dir = target->box.w > target->box.h ? LY_ROW : LY_COL;
		/* side by side on a strip is a new column: beside the whole column */
		if (dir == LY_ROW)
			target = scroll_beside(s, o, ws, target);
		leaf = ly_split(root, target, dir, v);
	}
	/* hidden trees too, so dwindle reads real boxes */
	if (leaf)
		ws_arrange(s, o, ws);
	return leaf;
}

bool box_eq(ly_box a, ly_box b)
{
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

/* retarget only when the target changed */
static void view_retarget(anim_box *g, ly_box t, uint32_t now, uint32_t dur,
                          const anim_ease *ease)
{
	if (box_eq(g->active ? g->to : g->cur, t))
		return;
	anim_box_to(g, t, now, dur, ease);
}

/* mapped, on an output, and on its current workspace */
bool view_visible(struct aro_view *v)
{
	return v->mapped && v->output && !v->stashed && !view_tab_hidden(v) &&
	       v->workspace == v->output->cur_ws;
}

/* ── workspace slide ───────────────────────────────────────────────────── */
/*
 * Drawing only. view_visible() stays the truth for focus, arrange, rules,
 * idle and hit testing: a window on the outgoing workspace is drawn while
 * it leaves, and is otherwise already gone.
 */

/* on the workspace sliding out of this output */
static bool view_leaving(struct aro_view *v)
{
	struct aro_output *o = v->output;
	return v->mapped && !v->stashed && !view_tab_hidden(v) && o && o->slide.active &&
	       v->workspace == o->slide.out_ws && v->workspace != o->cur_ws;
}

/* drawn this frame: visible, or on its way out */
bool view_on_screen(struct aro_view *v)
{
	return view_visible(v) || view_leaving(v);
}

/* the outgoing workspace's offset now; the incoming one is this + span */
static int slide_offset(const struct aro_output *o, uint32_t now)
{
	uint32_t el = now - o->slide.start_ms;
	double t = el >= o->slide.dur_ms ? 1.0
		: anim_ease_eval(&FLAT, (double)el / (double)o->slide.dur_ms);
	double off = o->slide.from + (o->slide.to - o->slide.from) * t;
	return (int)(off + (off >= 0 ? 0.5 : -0.5));
}

/*
 * workspace_slide = shared: Material 3's shared axis, for workspaces as
 * sibling places. The wallpaper and the bars stay; only the windows move.
 * The old workspace's windows step SHARED_SHIFT aside and fade out early,
 * speeding up as they go (the bubble's closing curve); the new ones start
 * SHARED_SHIFT out on the far side, fade in once the old are mostly gone,
 * and settle on a spring with a little give (the bubbles' opening feel).
 */
#define SHARED_SHIFT 44.0
#define SHARED_OUT_FADE 0.30    /* of the duration */
#define SHARED_OUT_MOVE 0.45
#define SHARED_IN_AT 0.20
#define SHARED_IN_FADE 0.45
#define SHARED_ZETA 0.72        /* damping: ~4% overshoot, under 2 px */

static double clamp01(double x)
{
	return x < 0 ? 0 : x > 1 ? 1 : x;
}

/* an underdamped spring from 0 to 1, settled (to 1%) at t = 1 */
static double shared_spring(double t)
{
	if (t <= 0)
		return 0;
	if (t >= 1)
		return 1;
	const double z = SHARED_ZETA, w = 4.6 / z;     /* e^(-z w) = 1% */
	const double wd = w * sqrt(1 - z * z);
	return 1 - exp(-z * w * t) * (cos(wd * t) + z / sqrt(1 - z * z) * sin(wd * t));
}

/* the outgoing (in = false) or incoming workspace's offset and fade now */
static void shared_at(const struct aro_output *o, uint32_t now, bool in, double *off, double *fade)
{
	const uint32_t el = now - o->slide.start_ms;
	const double t = o->slide.dur_ms ? clamp01((double)el / o->slide.dur_ms) : 1;
	const double d = o->slide.dir;

	if (!in) {
		const double m = anim_ease_eval(&UI_BUBBLE_OUT, clamp01(t / SHARED_OUT_MOVE));
		*off = o->slide.out_off0 + (-d * SHARED_SHIFT - o->slide.out_off0) * m;
		const double f = anim_ease_eval(&UI_BUBBLE_OUT, clamp01(t / SHARED_OUT_FADE));
		*fade = 1 - o->slide.out_alpha0 * (1 - f);
		return;
	}
	(void)d;
	/* coming back half-faded waits less for the other to clear */
	const double at = SHARED_IN_AT * o->slide.in_fade0;
	const double ti = (t - at) / (1 - at);
	*off = o->slide.in_off0 * (1 - shared_spring(ti));
	*fade = o->slide.in_fade0 * (1 - anim_ease_eval(&UI_BUBBLE_IN, clamp01((t - at) / SHARED_IN_FADE)));
}

float view_slide_fade(struct aro_view *v, uint32_t now)
{
	struct aro_output *o = v->output;
	if (!o || !o->slide.active || !o->slide.shared || v->sticky)
		return 0;
	double off, fade;
	if (view_visible(v))
		shared_at(o, now, true, &off, &fade);
	else if (view_leaving(v))
		shared_at(o, now, false, &off, &fade);
	else
		return 0;
	return (float)fade;
}

/* how far the slide moves v this frame; 0 with no slide */
static int draw_offset(struct aro_view *v, uint32_t now)
{
	struct aro_output *o = v->output;
	if (!o || !o->slide.active || v->sticky)
		return 0;               /* a sticky window is on both workspaces: it stays put */
	if (o->slide.shared) {
		double off = 0, fade;
		if (view_visible(v))
			shared_at(o, now, true, &off, &fade);
		else if (view_leaving(v))
			shared_at(o, now, false, &off, &fade);
		return (int)lround(off);
	}
	if (view_visible(v))
		return slide_offset(o, now) + o->slide.span;
	if (view_leaving(v))
		return slide_offset(o, now);
	return 0;
}

/* where to draw a window this frame: geo.cur, plus the slide */
ly_box view_draw_box(struct aro_view *v, uint32_t now)
{
	ly_box b = v->geo.cur;
	const int off = draw_offset(v, now);
	if (v->output && v->output->slide.vertical)
		b.y += off;
	else
		b.x += off;
	return b;
}

/* the screen a clipped window is cut to, moved with its workspace as it slides */
ly_box aro_view_clip_box(struct aro_view *v)
{
	ly_box b = v->output ? v->output->box : (ly_box){ 0, 0, 0, 0 };
	const int off = draw_offset(v, aro_now_ms());
	if (v->output && v->output->slide.vertical)
		b.y += off;
	else
		b.x += off;
	return b;
}

/* end a slide now: the outgoing workspace is hidden, the incoming one
 * is drawn where it belongs on the next frame */
void slide_finish(struct aro_output *o)
{
	if (!o->slide.active)
		return;
	o->slide.active = false;

	struct aro_view *v;
	wl_list_for_each(v, &o->server->views, link) {
		if (v->output != o)
			continue;
		ui_frame_set_fade(v, 0);    /* previews keep a hidden window's look: not a faded one */
		if (v->workspace != o->cur_ws)
			view_set_visible(v, false);
	}
	wlr_output_schedule_frame(o->wlr_output);
}

/* finish every slide whose time is up; an output that is not drawing
 * (DPMS) would otherwise never finish its own */
void slides_reap(struct aro_server *s, uint32_t now)
{
	struct aro_output *o;
	wl_list_for_each(o, &s->outputs, link) {
		if (o->slide.active && now - o->slide.start_ms >= o->slide.dur_ms)
			slide_finish(o);
	}
}

bool slides_active(struct aro_server *s)
{
	struct aro_output *o;
	wl_list_for_each(o, &s->outputs, link)
		if (o->slide.active)
			return true;
	return false;
}

/*
 * Begin (or redirect) a slide from workspace old to ws. Called before
 * cur_ws changes. A higher number comes in from the right, or from below.
 * If a slide is already running, the workspace that was coming in is
 * where it is now, and that is where the new slide starts from, so
 * reversing mid-way retraces instead of jumping.
 */
static void slide_start(struct aro_output *o, int old, int ws)
{
	struct aro_server *s = o->server;
	const bool vertical = s->cfg.ws_slide == Q_SLIDE_VERTICAL;
	const uint32_t now = aro_now_ms();

	if (s->cfg.ws_slide == Q_SLIDE_OFF || s->cfg.theme.ws_slide_ms <= 0 ||
	    !o->wlr_output->enabled || overview_shown(s)) {
		o->slide.active = false;
		return;
	}

	if (s->cfg.ws_slide == Q_SLIDE_SHARED) {
		/* reversing mid-way: what was coming in leaves from where it is */
		double off0 = 0, fade0 = 0;
		/* and what was going out comes back from where it is */
		double in_off0 = (ws > old ? 1 : -1) * SHARED_SHIFT, in_fade0 = 1;
		const bool running = o->slide.active && o->slide.shared &&
		                     now - o->slide.start_ms < o->slide.dur_ms;
		if (running) {
			shared_at(o, now, true, &off0, &fade0);
			if (o->slide.out_ws == ws)
				shared_at(o, now, false, &in_off0, &in_fade0);
		}
		/* a third workspace still on its way out goes now */
		struct aro_view *v;
		wl_list_for_each(v, &s->views, link)
			if (o->slide.active && v->output == o && v->workspace == o->slide.out_ws &&
			    v->workspace != old && v->workspace != ws && !v->sticky) {
				ui_frame_set_fade(v, 0);
				view_set_visible(v, false);
			}
		o->slide.active = true;
		o->slide.shared = true;
		o->slide.vertical = false;
		o->slide.out_ws = old;
		o->slide.dir = ws > old ? 1 : -1;
		o->slide.out_off0 = off0;
		o->slide.out_alpha0 = 1 - fade0;
		o->slide.in_off0 = in_off0;
		o->slide.in_fade0 = in_fade0;
		o->slide.span = 0;
		o->slide.start_ms = now;
		o->slide.dur_ms = (uint32_t)s->cfg.theme.ws_slide_ms;
		return;
	}
	o->slide.shared = false;

	int base = 0;           /* where old is drawn right now */
	if (o->slide.active && o->slide.vertical == vertical &&
	    now - o->slide.start_ms < o->slide.dur_ms)
		base = slide_offset(o, now) + o->slide.span;

	const int size = vertical ? o->box.h : o->box.w;
	const int sgn = ws > old ? 1 : -1;

	o->slide.active = true;
	o->slide.out_ws = old;
	o->slide.vertical = vertical;
	o->slide.span = sgn * size;
	o->slide.from = base;
	o->slide.to = -sgn * size;
	o->slide.start_ms = now;
	o->slide.dur_ms = (uint32_t)s->cfg.theme.ws_slide_ms;
}

/* monocle draws one tiled window: the focused one, else whichever was shown */
void monocle_sync(struct aro_server *s, struct aro_output *o)
{
	if (!o)
		return;
	const int ws = o->cur_ws;
	const bool mono = ws_monocle(s, o, ws);
	struct aro_view *top = NULL, *v;

	if (mono) {
		struct aro_view *f = s->focused;
		if (f && f->node && f->output == o && f->workspace == ws)
			top = f;
		else
			wl_list_for_each(v, &s->views, link)
				if (v->mapped && v->node && v->output == o &&
				    v->workspace == ws && v->frame_tree->node.enabled) {
					top = v;
					break;
				}
		if (!top && o->ws[ws]) {
			ly_node *first = ly_first_leaf(o->ws[ws]);
			top = first ? first->user : NULL;
		}
	}

	wl_list_for_each(v, &s->views, link) {
		if (!v->mapped || !v->node || v->output != o || v->workspace != ws)
			continue;
		wlr_scene_node_set_enabled(&v->frame_tree->node,
		                           (!mono || v == top || v->fullscreen) && !view_tab_hidden(v));
	}
}

void aro_arrange(struct aro_server *s)
{
	uint32_t now = aro_now_ms();
	slides_reap(s, now);
	ipc_notify(s);          /* whatever moved, subscribers hear once aro is idle */
	canvas_reconcile(s);    /* a layout switch or a move may have crossed onto or off a canvas */
	canvas_grid_sync(s);

	/* arrange each output's current workspace */
	struct aro_output *o;
	wl_list_for_each(o, &s->outputs, link) {
		ws_arrange(s, o, o->cur_ws);
		monocle_sync(s, o);
	}

	/* retarget visible views */
	struct aro_view *v;
	wl_list_for_each(v, &s->views, link) {
		if (!view_visible(v))
			continue;

		/* don't fight an active drag */
		if (s->grabbed == v && s->cursor_mode != ARO_CURSOR_PASSTHROUGH)
			continue;

		ly_box t = view_target(v);

		/* fullscreen uses flat easing */
		if (v->fullscreen)
			view_retarget(&v->geo, t, now, s->cfg.theme.anim_fs_ms, &FLAT);
		else
			view_retarget(&v->geo, t, now, s->cfg.theme.anim_ms, &SPRING);

		if (!v->fullscreen)
			ui_frame_title(v, t.w, v->output->scale);
	}

	/* hidden tabs keep the tile's size, so switching to one shows no resize */
	wl_list_for_each(v, &s->views, link)
		if (view_tab_hidden(v) && v->output && v->workspace == v->output->cur_ws)
			ui_frame_geometry(v, view_target(v));

	/* bar came or went: place, do not spring */
	wl_list_for_each(o, &s->outputs, link) {
		if (!o->bar_snap)
			continue;
		o->bar_snap = false;
		wl_list_for_each(v, &s->views, link) {
			if (v->output != o || !view_visible(v))
				continue;
			if (s->grabbed == v && s->cursor_mode != ARO_CURSOR_PASSTHROUGH)
				continue;
			anim_box_set(&v->geo, view_target(v));
		}
	}

	wl_list_for_each(o, &s->outputs, link) {
		if (o->bar.tree)
			bar_update(&o->bar, o);
		wlr_output_schedule_frame(o->wlr_output);
	}

	/* recheck idle inhibitors */
	idle_update(s);

	/* taskbars see outputs and fullscreen changes; arrange follows all of them */
	struct aro_view *fv;
	wl_list_for_each(fv, &s->views, link)
		ftl_sync_view(fv);
	extws_sync(s);
}

/* an unmapped window keeps its workspace but must not show an empty frame */
void view_set_visible(struct aro_view *v, bool visible)
{
	const bool show = visible && v->mapped && !v->stashed && !view_tab_hidden(v);
	/* previews of a hidden window use its last look */
	if (!show && v->mapped && v->frame_tree->node.enabled)
		ui_snap_keep(v);
	else if (show || !v->mapped)
		ui_snap_forget(v);
	wlr_scene_node_set_enabled(&v->frame_tree->node, show);
#ifdef ARO_XWAYLAND
	if (v->xsurface)
		unmanaged_sync(v->server);      /* its shadow strips and the like go with it */
#endif
}

/* show a workspace on the focused output */
void workspace_show(struct aro_server *s, int ws)
{
	struct aro_output *o = aro_focused_output(s);
	if (!o || ws < 0 || ws >= ARO_MAX_WS || ws == o->cur_ws)
		return;

	ghost_drop(s, o);       /* it would not slide with its workspace */

	/* the old workspace stays drawn while it slides out; anything left
	 * over from an earlier slide that is neither of these two is hidden */
	slide_start(o, o->cur_ws, ws);
	o->cur_ws = ws;

	/* sticky windows come along */
	struct aro_view *sv;
	wl_list_for_each(sv, &s->views, link)
		if (sv->sticky && sv->output == o)
			sv->workspace = ws;

	struct aro_view *v;
	wl_list_for_each(v, &s->views, link) {
		if (v->output != o)
			continue;
		if (v->workspace == ws)
			view_set_visible(v, true);
		else if (!o->slide.active || v->workspace != o->slide.out_ws)
			view_set_visible(v, false);
		/* sliding out keeps its state: hidden monocle windows stay hidden */
	}

	ly_node *root = o->ws[ws];

	/* place incoming windows before drawing */
	if (root) {
		ws_arrange(s, o, ws);
		ly_node *leaves[256];
		int n = ly_collect(root, leaves, 256);
		for (int i = 0; i < n; i++) {
			struct aro_view *iv = leaves[i]->user;
			if (iv && iv->mapped)
				anim_box_set(&iv->geo, view_target(iv));
		}
	}

	/* snap floating windows too */
	struct aro_view *fv;
	wl_list_for_each(fv, &s->views, link) {
		if (fv->mapped && fv->output == o && fv->workspace == ws &&
		    (fv->floating || fv->fullscreen))
			anim_box_set(&fv->geo, view_target(fv));
	}

	struct aro_view *next = NULL;
	/* scroll and monocle come back to the window you left, not the first */
	const enum q_layout lay = root ? ws_layout(s, o, ws) : Q_LAYOUT_MANUAL;
	if (lay == Q_LAYOUT_SCROLL || lay == Q_LAYOUT_MONOCLE) {
		struct aro_view *m;
		wl_list_for_each(m, &s->switcher.mru, mru_link)
			if (m->mapped && m->node && m->output == o && m->workspace == ws) {
				next = m;
				break;
			}
	}
	if (!next && root) {
		ly_node *first = ly_first_leaf(root);
		next = first ? first->user : NULL;
	}
	if (!next) {
		/* fallback focus for floating-only workspace */
		struct aro_view *cand;
		wl_list_for_each(cand, &s->views, link) {
			if (cand->mapped && !cand->stashed && cand->output == o &&
			    cand->workspace == ws) {
				next = cand;
				break;
			}
		}
	}
	aro_focus(s, next);
	aro_arrange(s);
}

void view_send_to(struct aro_server *s, struct aro_view *v, int ws)
{
	if (!v || ws < 0 || ws >= ARO_MAX_WS || ws == v->workspace)
		return;
	v->sticky = false;              /* sent to one workspace on purpose */
	v->scratch = v->stashed = false;

	ly_node *next = NULL;

	if (v->floating) {
		/* floating views are not in the tree */
		v->workspace = ws;
	} else {
		if (!v->node)
			return;
		next = view_detach(v);
		v->workspace = ws;

		v->node = tree_insert(s, v->output, ws, v, NULL, LY_ROW, false);
		if (!v->node)
			return;
	}

	view_set_visible(v, false);
	if (s->focused == v) {
		s->focused = NULL;
		aro_focus(s, next ? next->user : NULL);
	}
	aro_arrange(s);
}

/* ── scratchpad ────────────────────────────────────────────────────────── */

/* the most recent other window showing on o; on a canvas, one in view first */
struct aro_view *mru_showing(struct aro_server *s, struct aro_output *o, struct aro_view *not)
{
	const ly_box u = usable_area(o);
	struct aro_view *m, *any = NULL;
	wl_list_for_each(m, &s->switcher.mru, mru_link) {
		if (m == not || !view_visible(m) || m->output != o)
			continue;
		if (!view_on_plane(m))
			return m;
		const ly_box b = view_target(m);
		if (b.x < u.x + u.w && b.x + b.w > u.x && b.y < u.y + u.h && b.y + b.h > u.y)
			return m;
		if (!any)
			any = m;
	}
	return any;
}

/* hide a scratchpad window; focus goes back to what was used before it */
void scratch_stash(struct aro_server *s, struct aro_view *v)
{
	if (!v || !v->scratch || v->stashed)
		return;
	if (v->fullscreen)
		view_set_fullscreen(s, v, false);
	if (view_visible(v) && !v->output->slide.active && !aro_locked(s))
		ghost_spawn(s, v, view_draw_box(v, aro_now_ms()));
	v->stashed = true;
	view_set_visible(v, false);
	if (s->focused == v) {
		s->focused = NULL;
		aro_focus(s, v->output ? mru_showing(s, v->output, v) : NULL);
	}
	aro_arrange(s);
}

/* into the scratchpad and hidden, or out of it and left where it is */
void scratch_toggle(struct aro_server *s, struct aro_view *v)
{
	if (!v || !v->mapped)
		return;
	if (v->scratch) {
		v->scratch = v->stashed = false;
		wlr_log(WLR_INFO, "scratchpad: %s out", view_app_id(v) ? view_app_id(v) : "?");
		return;
	}
	view_set_floating(s, v, true);
	v->sticky = false;
	v->scratch = true;
	wlr_log(WLR_INFO, "scratchpad: %s in", view_app_id(v) ? view_app_id(v) : "?");
	scratch_stash(s, v);
}

/* onto the focused screen's workspace, growing in like a new window */
void scratch_bring_view(struct aro_server *s, struct aro_view *v)
{
	struct aro_output *o = aro_focused_output(s);
	if (!o)
		return;
	if (v->output != o) {
		ly_box u = usable_area(o);
		v->fbox.x = u.x + (u.w - v->fbox.w) / 2;
		v->fbox.y = u.y + (u.h - v->fbox.h) / 2;
		v->output = o;
	}
	v->workspace = o->cur_ws;
	v->stashed = false;

	const double k = s->cfg.theme.open_scale;
	ly_box t = view_target(v);
	const bool bubble = s->cfg.theme.open_bubble && s->cfg.theme.open_ms > 0 && !v->fullscreen;
	anim_box_set(&v->geo, bubble ? t : (ly_box){
		.x = t.x + (int)(t.w * (1 - k) / 2), .y = t.y + (int)(t.h * (1 - k) / 2),
		.w = (int)(t.w * k), .h = (int)(t.h * k),
	});
	v->reveal_ms = bubble ? (aro_now_ms() ? aro_now_ms() : 1) : 0;
	view_set_visible(v, true);
	aro_focus(s, v);
	aro_arrange(s);
}

/* toggle the most recent scratchpad window matching app_id (NULL: any) */
void scratch_show(struct aro_server *s, const char *app_id)
{
	struct aro_output *o = aro_focused_output(s);
	if (!o)
		return;

	struct aro_view *v = NULL, *m;
	wl_list_for_each(m, &s->switcher.mru, mru_link) {
		const char *a = view_app_id(m);
		if (m->mapped && m->scratch && (!app_id || glob_match(app_id, a ? a : ""))) {
			v = m;
			break;
		}
	}
	if (!v)
		return;

	/* showing here: hide it; hidden or elsewhere: bring it here */
	if (view_visible(v) && v->output == o)
		scratch_stash(s, v);
	else
		scratch_bring_view(s, v);
}

