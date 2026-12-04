/*
 * aro.h: shared compositor types.
 *
 * Wayland-side structures only; layout internals stay in layout.h.
 */
#ifndef ARO_H
#define ARO_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>

#include "anim.h"
#include "bar.h"
#include "canvas.h"
#include "config.h"
#include "extws.h"
#include "gestures.h"
#include "group.h"
#include "tablet.h"
#include "touch.h"
#include "protocols.h"
#include "ghost.h"
#include "idle.h"
#include "ime.h"
#include "lock.h"
#include "map.h"
#include "notify.h"
#include "overview.h"
#include "picker.h"
#include "prompt.h"
#include "sweep.h"
#include "switcher.h"
#include "layout.h"
#include "text.h"
#include "wallpaper.h"
#include "zoom.h"

struct wlr_scene_tree;
struct wlr_scene_rect;
struct wlr_scene_buffer;
struct wlr_buffer;
struct wlr_fbox;
struct wlr_scene_layer_surface_v1;
struct wlr_layer_surface_v1;
struct wlr_surface;
struct wlr_xwayland;
struct wlr_xwayland_surface;
struct wlr_box;

/* layer-shell client: bar, wallpaper, launcher, lock screen */
struct aro_layer {
	struct wl_list link;
	struct aro_server *server;
	struct wlr_layer_surface_v1 *layer_surface;
	struct wlr_scene_layer_surface_v1 *scene;

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener new_popup;   /* tooltips and menus, e.g. waybar's */
	struct wlr_scene_blur *blur;    /* blur_layers; effects only */
};

/*
 * Shell operations. xdg-shell and XWayland implement these differently.
 * Keep shell-specific details out of ui.c.
 */
struct aro_view;

struct view_impl {
	/* set position and size. xdg ignores x/y; X11 uses them */
	void (*configure)(struct aro_view *v, int x, int y, int w, int h);
	void (*close)(struct aro_view *v);
	void (*activate)(struct aro_view *v, bool activated);
	void (*set_fullscreen)(struct aro_view *v, bool fullscreen);
	const char *(*title)(struct aro_view *v);
	/* app_id for rules; WM_CLASS class on X11 */
	const char *(*app_id)(struct aro_view *v);
	/* window type for `type:` rules: "normal", "dialog", "splash", ... */
	const char *(*type)(struct aro_view *v);

	/* visible window geometry inside the surface (CSD shadow margins etc.) */
	void (*geometry)(struct aro_view *v, struct wlr_box *out);

	/* whether it should float on map, and the size it would like */
	bool (*wants_float)(struct aro_view *v);
	bool (*wants_fullscreen)(struct aro_view *v);   /* asked before map */
	void (*preferred_size)(struct aro_view *v, int *w, int *h);

	/* the surface that takes keyboard focus */
	struct wlr_surface *(*surface)(struct aro_view *v);
};

/* managed window */
struct aro_view {
	struct wl_list link;            /* aro_server.views */
	struct aro_server *server;
	uint32_t id;                    /* stable, never reused; aroctl's window id */

	/* shell vtable */
	const struct view_impl *impl;
	struct wlr_xdg_toplevel *toplevel;      /* xdg-shell views only */
#ifdef ARO_XWAYLAND
	struct wlr_xwayland_surface *xsurface;  /* X11 views only */
	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener request_configure;
	struct wl_listener request_minimize;
	struct wl_listener set_override_redirect;   /* X11 views only */
#endif
	ly_node *node;                  /* our leaf; NULL while floating */
	struct aro_output *output;   /* which screen it lives on */
	int workspace;                  /* index into that output's ws[] */

	/* floating windows are outside the tree. fullscreen is separate. */
	bool floating;
	bool sticky;            /* floating, and on every workspace of its output */
	bool scratch;           /* in the scratchpad: floating, shown on demand */
	bool stashed;           /* a scratchpad window while hidden */
	struct aro_group *group;        /* tabbed with others in one tile; NULL alone */
	bool no_border, no_header, no_radius;   /* from rules */
	uint8_t cut;                    /* edges cut at the screen's edge (UI_CUT_*): no round corners there */
	bool no_bg;                             /* from rules: nothing behind the window */
	double rule_opacity[2]; /* focused, unfocused; 0: the config's */
	float ws_fade;          /* workspace_slide = shared: how far faded out (0 shown) */
	float ws_fade_painted;  /* what the frame was last painted with */
	struct wlr_scene_blur *blur;    /* behind it when see-through; effects only */
	double scroll_w;        /* layout = scroll: this column's width share; 0 = the default */
	double scroll_w_prev;   /* what maximize goes back to */
	bool fullscreen;

	/* float_follow: client controls floating size after initial configure */
	bool float_follow;
	bool canvas;            /* floats because its workspace is a canvas; tiles again off one */
	bool swept;             /* opens in a drawn box, fbox; until it unmaps */
	bool sweep_wait;        /* sweep_new: told nothing yet, waiting for a box */

	/* last rule result; only changes are re-applied */
	struct q_rule_result rule_last;

	/* client-side decorations */
	bool csd;
	ly_box fbox;
	ly_box pre_fs;
	bool maxed;             /* floating, filling the screen; pre_max is where it goes back to */
	ly_box pre_max;

	/* frame nodes: border, bg, ring, header, content, popups */
	struct wlr_scene_tree *frame_tree;
	struct wlr_scene_rect *frame;
#ifndef ARO_EFFECTS
	/* plain builds can't hollow a rect: frame is the top strip, these the others */
	struct wlr_scene_rect *edge[3];
#endif
	struct wlr_scene_rect *bg;
	struct wlr_scene_rect *ring;
	struct wlr_scene_rect *header;
	struct wlr_scene_buffer *gloss; /* header_gloss over the header; no buffer: none */
	struct wlr_scene_tree *content;
	/* client surface tree; clipping must target this node */
	struct wlr_scene_tree *surface_tree;
	/* popups sit outside the clipped content */
	struct wlr_scene_tree *popups;
	struct qtext title;
	struct wlr_scene_buffer *icon;  /* the app's icon, left of the title; NULL: none */
	struct ui_snap *snap_last;      /* how it looked when hidden; NULL while shown */

	anim_box geo;                   /* current vs target geometry */
	uint32_t reveal_ms;             /* open_style = bubble: when it began opening; 0 opened */
	bool mapped;
	struct wl_list mru_link;        /* aro_switcher.mru; self-linked when out */

	/* foreign toplevel handles (taskbars, window lists); mapped only */
	struct wlr_foreign_toplevel_handle_v1 *ftl;
	struct wlr_ext_foreign_toplevel_handle_v1 *ext_ftl;
	/* for sharing just this window; made on first request, gone with the window */
	struct wlr_ext_image_capture_source_v1 *capture_src;
	struct wl_listener capture_src_destroy;
	struct wlr_swapchain *export_sc;   /* export.c: drawn into, then read back for shm */
	struct wlr_output *ftl_output;  /* the output last reported */
	bool ftl_fullscreen;            /* the fullscreen state last reported */
	struct wl_listener ftl_activate;
	struct wl_listener ftl_close;
	struct wl_listener ftl_fullscreen_req;

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener set_title;
	struct wl_listener set_app_id;          /* WM_CLASS on X11 */
	struct wl_listener request_fullscreen;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener destroy;
};

/* drag-and-drop slot preview */
struct aro_preview {
	struct aro_server *server;   /* for the theme; it draws itself */
	struct wlr_scene_tree *tree;
	struct wlr_scene_rect *edge;    /* hairline */
	struct wlr_scene_rect *fill;    /* accent wash */
	anim_box geo;
	bool active;
};

/* pointer mode */
enum aro_cursor_mode {
	ARO_CURSOR_PASSTHROUGH,
	ARO_CURSOR_MOVE,
	ARO_CURSOR_RESIZE,       /* a floating window's own box */
	ARO_CURSOR_RESIZE_TILE,  /* a boundary two tiled windows share */
	ARO_CURSOR_PAN,          /* layout = canvas: the desktop dragged, the plane with it */
};

/* ── an output ─────────────────────────────────────────────────────────── */
/* per-output state; each output owns its workspaces */
struct aro_output {
	struct wl_list link;
	struct aro_server *server;
	struct wlr_output *wlr_output;

	ly_box box;                     /* this output in layout coordinates */
	ly_box usable;                  /* minus exclusive zones and our bar */
	float scale;                    /* for text rendered on this output */

	ly_node *ws[ARO_MAX_WS];     /* one tree per workspace, this output */
	int cur_ws;
	/* runtime layout per workspace; Q_LAYOUT_INHERIT = config */
	int ws_layout[ARO_MAX_WS];
	double scroll[ARO_MAX_WS];      /* layout = scroll: where the screen sits on the strip */
	/* layout = canvas: the camera over each workspace's plane, and how it moves */
	struct {
		double x[ARO_MAX_WS], y[ARO_MAX_WS];    /* every move added up; 0, 0 is home */
		int ix[ARO_MAX_WS], iy[ARO_MAX_WS];     /* the whole pixels windows have moved */
		double vx, vy;                  /* a fling, px/s, slowing */
		uint32_t ms;                    /* its last tick */
		uint32_t edge_ms;               /* a held window at the screen's edge: the last push */
		bool flying;                    /* to fx1, fy1, from fx0, fy0 */
		int fly_ws;
		double fx0, fy0, fx1, fy1;
		uint32_t fstart;
		struct wlr_scene_buffer *grid;  /* the dots, one screen and a step big; NULL: none yet */
		int grid_w, grid_h;             /* what grid was drawn for */
		uint32_t grid_rgba;
		float grid_scale;
	} cam;

	/*
	 * Workspace slide. Draw-time only: geo stays the real position and
	 * the tree never hears of it. The outgoing workspace is offset by
	 * from..to along the axis, the incoming one by that plus span, so the
	 * two move as one strip and a switch mid-slide continues from where
	 * things are.
	 */
	struct {
		bool active;
		int out_ws;             /* leaving; drawn until the slide ends */
		bool vertical;          /* axis, fixed when the slide starts */
		int span;               /* signed: incoming sits this far from outgoing */
		int from, to;           /* outgoing offset at start and end */
		uint32_t start_ms, dur_ms;
		/* workspace_slide = shared */
		bool shared;
		int dir;                /* +1: the new one comes from the right */
		double out_off0;        /* where the outgoing one starts (a reversed slide) */
		double out_alpha0;
		double in_off0, in_fade0; /* where the incoming one starts */
	} slide;

	struct aro_bar bar;          /* one bar per output */
	/* ext-workspace handles for bars; NULL past the last one shown */
	struct wlr_ext_workspace_group_handle_v1 *extws_group;
	struct wlr_ext_workspace_handle_v1 *extws[ARO_MAX_WS];
	bool extws_active[ARO_MAX_WS];  /* last state sent */
	/* bar = auto: pending return timer */
	struct wl_event_source *bar_return;
	/* next arrange places instead of springing */
	bool bar_snap;

	/* layout-enabled flag; not the same as wlr_output DPMS state */
	bool enabled;

	/* last applied monitor block values; reload applies only changes */
	struct q_monitor_set mon_last;
	bool mon_applied;
	bool lid_off;           /* turned off by the lid, not by config */


	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener destroy;
};

struct aro_keyboard {
	struct wl_list link;
	struct aro_server *server;
	struct wlr_keyboard *wlr_keyboard;
	bool is_virtual;        /* virtual-keyboard: brings its own keymap */

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

/* kept so a reload can reconfigure it */
struct aro_pointer {
	struct wl_list link;
	struct aro_server *server;
	struct wlr_input_device *dev;
	struct wl_listener destroy;
};

/* a lid or tablet-mode switch; only the lid is acted on */
struct aro_switch {
	struct aro_server *server;
	struct wl_listener toggle;
	struct wl_listener destroy;
};

/* one per pointer constraint, so its destroy can be seen */
struct aro_constraint {
	struct aro_server *server;
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener destroy;
};

/* ── the server ────────────────────────────────────────────────────────── */
struct aro_server {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_backend *backend;
	struct wlr_session *session;    /* NULL unless we are on DRM/TTY */
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_compositor *compositor;

	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	struct wlr_scene_rect *root_bg;         /* what shows through the gaps */

	/* stacking layers, bottom to top */
	struct wlr_scene_tree *l_background;
	struct wlr_scene_tree *l_canvas;        /* layout = canvas: the plane's dots */
	struct wlr_scene_tree *l_bottom;
	struct wlr_scene_tree *l_tiled;         /* our windows */
	struct wlr_scene_tree *l_preview;       /* drop indicator, over the tiles */
	struct wlr_scene_tree *l_float;         /* dialogs, pickers, toggled */
	struct wlr_scene_tree *l_overview;      /* under the bar */
	struct wlr_scene_tree *l_unmanaged;     /* X11 override-redirect */
	struct wlr_scene_tree *l_bar;           /* our bar */
	struct wlr_scene_tree *l_top;
	struct wlr_scene_tree *l_fullscreen;    /* covers the bar and panels */
	struct wlr_scene_tree *l_notify;        /* our own messages, over all of it */
	struct wlr_scene_tree *l_overlay;
	struct wlr_scene_tree *l_dragicon;      /* over overlay surfaces: a drop
	                                           target there must not hide it */
	struct wlr_scene_tree *l_lock;          /* lock screens: above everything, even
	                                           overlay surfaces mapped after the lock */
	struct wlr_output_layout *output_layout;

	struct wlr_xdg_shell *xdg_shell;
	struct wlr_xdg_decoration_manager_v1 *xdg_decoration;
	struct wlr_layer_shell_v1 *layer_shell;
	struct wlr_session_lock_manager_v1 *lock_mgr;
	struct wlr_idle_notifier_v1 *idle_notifier;
	struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
	struct wlr_output_power_manager_v1 *output_power_mgr;
	struct wlr_output_manager_v1 *output_mgr;   /* wlr-randr, kanshi */
	struct wlr_relative_pointer_manager_v1 *relative_pointer_mgr;
	struct wlr_pointer_constraints_v1 *pointer_constraints;
	struct wlr_pointer_constraint_v1 *active_constraint;
	struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
	struct wlr_xdg_activation_v1 *xdg_activation;
	struct wlr_gamma_control_manager_v1 *gamma_mgr;
	struct aro_ime *ime;                    /* ime.c; NULL if unavailable */
	struct wlr_foreign_toplevel_manager_v1 *ftl_mgr;
	struct wlr_ext_foreign_toplevel_list_v1 *ext_ftl_list;
	struct wlr_ext_workspace_manager_v1 *extws_mgr;  /* extws.c; NULL if unavailable */
	/* protocols.c: apps that take aro's shortcuts while focused */
	struct wlr_keyboard_shortcuts_inhibit_manager_v1 *inhibit_mgr;
	struct wlr_security_context_manager_v1 *security_ctx;  /* sandboxed apps */
	struct wlr_tearing_control_manager_v1 *tearing_mgr;    /* games that skip vsync */
	struct wl_listener new_capture_request;  /* sharing one window */
	struct wl_list exports;         /* export.c: window frames being copied */
	struct wl_list bg_managers;     /* bgeffect.c: told when blur turns on or off */
	uint32_t bg_caps;               /* bgeffect.c: what they were last told */
	struct wlr_drm_lease_v1_manager *drm_lease;  /* VR headsets; NULL without DRM */
	struct wl_listener lease_request;
	bool capture_toplevels;
	struct aro_gestures gestures;   /* gestures.c */
	struct aro_tablets tablets;     /* tablet.c */
	struct aro_touch touch;         /* touch.c */
	uint32_t mouse_binds_held;      /* buttons whose release is ours: bit n is BTN_MOUSE + n */
	bool warping;                   /* aro is moving the pointer, focus-follows-mouse holds off */
	struct aro_view *ffm_under;     /* the window the pointer was last over: focus follows
	                                 * the mouse into another one, not on every motion */
	struct wl_listener new_kb_inhibitor;
	struct wl_list kb_inhibitors;
	struct wl_listener extws_commit;
	struct aro_view *ftl_activated;         /* last view reported focused */
	struct wlr_virtual_keyboard_manager_v1 *virtual_kbd_mgr;
	struct wlr_virtual_pointer_manager_v1 *virtual_ptr_mgr;
	struct aro_lock *lock;               /* non-NULL while locked */
	struct wlr_seat *seat;
	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *xcursor_mgr;
	char *xcursor_theme;            /* what xcursor_mgr loaded; NULL = default */
	int xcursor_size;
	struct wlr_buffer *gloss_buf;   /* every header's highlight, for gloss_amount */
	double gloss_amount;
	/* the session's XCURSOR_THEME / XCURSOR_SIZE */
	char *env_cursor_theme;
	int env_cursor_size;

	struct wl_list outputs;         /* enabled ones only; see aro_output */
	struct wl_list outputs_off;     /* disabled by config or wlr-randr */
	struct wl_list views;
	struct wl_list keyboards;
	struct wl_list pointers;
	bool lid_closed;
	struct wl_list layers;
	struct wl_list notifications;
	struct aro_prompt prompt;            /* the modal yes/no card */
	struct aro_switcher switcher;        /* mod+tab */
	struct aro_overview overview;
	struct aro_picker picker;            /* wallpapers to choose from */
	struct aro_map map;                  /* layout = canvas: mod+o's map of the plane */
	struct aro_zoom zoom;                /* layout = canvas: the camera stepped back */
	struct aro_sweep sweep;              /* a box drawn for the next window */
	struct wl_list ghosts;               /* closed windows fading out */
	struct wl_list inhibitors;

	/* per-output state lives in aro_output */
	struct aro_output *focused_output;

  	/* parked workspaces: kept when the last output disappears */
	ly_node *orphan_ws[ARO_MAX_WS];
	int orphan_ws_layout[ARO_MAX_WS];
	int orphan_cur_ws;
	bool parked;

	struct aro_config cfg;

	struct wl_event_source *clock_timer;

	/* aropaper, run as the `wallpaper` key says */
	struct aro_wallpaper wallpaper;
	/* aroctl wallpaper: wins until the config's wallpaper line changes */
	bool wallpaper_set;
	enum q_wallpaper wallpaper_mode;
	char *wallpaper_file;

	/* aroctl: ipc.c; NULL if the socket could not be made */
	struct aro_ipc *ipc;
	uint32_t next_view_id;          /* last id handed out; 0 is never one */

	/* config reload: watch the directory, not the file */
	char *cfg_path;
	int cfg_fd, cfg_wd;
	struct wl_event_source *cfg_source;

	struct aro_view *focused;
	struct aro_layer *focused_layer;     /* steals the keyboard while up */
	ly_dir pending_split;           /* orientation the next window will use */
	bool split_forced;              /* ...because mod+v/mod+s asked, not dwindle */

	/* ── pointer grab ──────────────────────────────────────────────── */
	enum aro_cursor_mode cursor_mode;
	struct aro_view *grabbed;
	double grab_x, grab_y;          /* cursor position when the grab began */
	ly_box grab_box;                /* the view's box when the grab began */
	uint32_t grab_edges;            /* WLR_EDGE_*, resize only */

	/* tiled resize drives the split ratio */
	ly_node *grab_split;
	double grab_ratio;              /* that boundary's ratio when grabbed */
	bool grab_from_tree;            /* it was tiled when the drag started */
	bool grab_tore_out;             /* ...and has since been pulled loose */

	/* where the dragged window would land if dropped now */
	struct aro_preview preview;
	struct aro_preview sweep_mark;  /* the drawn box, until a window takes it */
	struct aro_view *drop_target;
	ly_edge drop_edge;
	bool drop_join;         /* over the target's header: dropping makes a tab */

	struct wl_listener new_output;
	struct wl_listener new_xdg_toplevel;
	struct wlr_xdg_toplevel_icon_manager_v1 *toplevel_icons;
	struct wl_listener set_toplevel_icon;
	struct wl_listener new_xdg_popup;
#ifdef ARO_XWAYLAND
	struct wlr_xwayland *xwayland;
	struct wl_list unmanaged;               /* override-redirect surfaces */
	struct wl_listener new_xwayland_surface;
	struct wl_listener xwayland_ready;
#endif
	struct wl_listener new_decoration;
	struct wl_listener new_layer_surface;
	struct wl_listener new_lock;
	struct wl_listener new_inhibitor;
	struct wl_listener output_power_set_mode;
	struct wl_listener output_mgr_apply;
	struct wl_listener output_mgr_test;
	struct wl_listener new_constraint;
	struct wl_listener request_set_shape;
	struct wl_listener request_activate;
	struct wl_listener new_virtual_keyboard;
	struct wl_listener new_virtual_pointer;
	struct wl_listener new_input;
	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_abs;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;
	struct wl_listener request_cursor;

	/* layout = canvas: the desktop being dragged */
	struct {
		struct aro_output *o;
		double lx, ly;          /* the pointer at the last motion */
		double vx, vy;          /* px/s, for the fling at release */
		uint32_t ms;
	} pan;

	/* pointer focus origin for grabbed motion */
	double ptr_lx, ptr_ly;

	/* selections (clipboard and middle-click paste) and drag-and-drop */
	struct wl_listener request_set_selection;
	struct wl_listener request_set_primary_selection;
	struct wl_listener request_start_drag;
	struct wl_listener start_drag;
	struct wl_listener drag_icon_destroy;
	struct wl_listener drag_destroy;        /* subscribers hear "drag end" */
	struct wlr_scene_tree *drag_icon;
};

/* aro.c */
void aro_arrange(struct aro_server *s);
void aro_focus(struct aro_server *s, struct aro_view *v);
/* give a surface the keyboard, even with no keyboard last used */
void keyboard_enter(struct aro_server *s, struct wlr_surface *surface);
/* the keyboard goes to the focused layer surface, else the focused window */
void keyboard_refocus(struct aro_server *s);
/* switch to the window's workspace and focus it */
void view_raise_and_focus(struct aro_server *s, struct aro_view *v);
struct aro_output *aro_focused_output(struct aro_server *s);

/* for ipc.c: the same paths the keyboard and the config watch take */
void aro_run_action(struct aro_server *s, const struct q_bind *b);

/* for tablet.c: the cursor has moved, a button changed, what lies under it */
void aro_pointer_moved(struct aro_server *s, uint32_t time);
void aro_pointer_button(struct aro_server *s, uint32_t time, uint32_t button,
                        bool pressed);
struct wlr_surface *aro_surface_at(struct aro_server *s, double *sx, double *sy);

/* for ui.c: a scroll column is cut at its screen's edge rather than drawn on the next */
bool aro_view_clipped(struct aro_view *v);
/* ...and the box it is cut to: its screen, sliding with its workspace */
ly_box aro_view_clip_box(struct aro_view *v);

/* for overview.c: on a scroll strip, whether two windows share a column */
bool aro_same_column(struct aro_view *a, struct aro_view *b);
void aro_focus_at_cursor(struct aro_server *s);
void aro_config_reload(struct aro_server *s);
/* for ipc.c: aroctl wallpaper; file is absolute, Q_WALLPAPER_FILE only */
bool aro_wallpaper_set(struct aro_server *s, enum q_wallpaper mode, const char *file);
/* tiling area: usable minus our bar */
ly_box aro_output_usable(struct aro_output *o);
/* where the frame is going (view_target): output box, fbox or leaf box */
ly_box aro_view_box(struct aro_view *v);
const char *aro_view_type(struct aro_view *v);
/* for sweep.c: a held window's first configure, the box's size or (NULL) its own */
void view_sweep_answer(struct aro_view *v, const ly_box *box);
/* effective workspace layout */
enum q_layout aro_ws_layout(struct aro_output *o, int ws);

/* for overview.c: dropping a dragged window, and the main drag's geometry */
void aro_view_drop(struct aro_server *s, struct aro_view *v,
                   struct aro_output *o, int ws, struct aro_view *target,
                   ly_edge e, const ly_box *fbox);
ly_box aro_drop_slot(ly_box t, ly_edge e);
ly_edge aro_nearest_edge(ly_box b, double x, double y);

/* shell wrappers */
void view_configure(struct aro_view *v, int x, int y, int w, int h);
void view_geometry(struct aro_view *v, struct wlr_box *out);
void view_close(struct aro_view *v);
void view_activate(struct aro_view *v, bool activated);
const char *view_title(struct aro_view *v);
const char *view_app_id(struct aro_view *v);
struct wlr_surface *view_surface(struct aro_view *v);
uint32_t aro_now_ms(void);

/* ui.c frame helpers */
bool ui_frame_create(struct aro_view *v, struct wlr_scene_tree *parent);
void ui_frame_geometry(struct aro_view *v, ly_box b);
/* content box inside a frame */
void ui_frame_content_box(struct aro_view *v, ly_box b, ly_box *out);
int ui_frame_border(struct aro_view *v);
int ui_frame_radius(struct aro_view *v);
void ui_frame_focus(struct aro_view *v, bool focused);
void ui_frame_title(struct aro_view *v, int frame_w, float scale);
/* the app's icon in the header; NULL takes it away */
void ui_frame_icon(struct aro_view *v, struct wlr_buffer *buf);
void ui_frame_clip_content(struct aro_view *v);
void ui_frame_fullscreen(struct aro_view *v, bool fullscreen);
void ui_frame_hold_opacity(struct aro_view *v);
/* fade a window as a whole (workspace_slide = shared); repaints only on a change */
void ui_frame_set_fade(struct aro_view *v, float fade);
/* open_style = bubble: still opening (asks for frames); ends the reveal when done */
bool ui_frame_revealing(struct aro_view *v, uint32_t now);
/* the bubble's sheet at progress p (0 seed, 1 whole) inside whole, and its corner radius */
extern const anim_ease UI_BUBBLE_IN, UI_BUBBLE_OUT;
void ui_bubble_at(ly_box whole, double p, int radius, ly_box *box, int *r);
/* a snapshot laid out in b, cut to clip, rounded at clip's corners */
void ui_snap_place_in(struct ui_snap *s, ly_box b, ly_box clip, int radius);
void ui_frame_tabs(struct aro_view *v);
int ui_frame_tab_at(struct aro_view *v, double lx, double ly);
bool ui_frame_in_header(struct aro_view *v, double lx, double ly);
void ui_frame_retheme(struct aro_view *v);
void ui_color(uint32_t rgba, float out[4]);
/* edges of a window cut at the screen's edge (aro_view.cut) */
enum { UI_CUT_LEFT = 1, UI_CUT_RIGHT = 2, UI_CUT_TOP = 4, UI_CUT_BOTTOM = 8 };
#ifdef ARO_EFFECTS
/* the corners of whole that vis still shows get radius; the ones cut off, none */
struct fx_corner_radii ui_cut_radii(ly_box whole, ly_box vis, int radius);
#endif

/* a window's buffer as a scene node; shared by switcher and overview */
struct ui_snap;
/* glass headers: how solid they are, the shared highlight (NULL: none), and that highlight
 * laid over want, cut to got */
float ui_header_alpha(struct aro_server *s);
struct wlr_buffer *ui_gloss_buffer(struct aro_server *s);
void ui_gloss_place(struct aro_server *s, struct wlr_scene_buffer *g, ly_box want, ly_box got, bool shown);
/* layers.c: whether a list of namespace globs names a layer, and the tree it belongs in */
bool layer_listed(struct aro_layer *l, const char *globs);
struct wlr_scene_tree *layer_home(struct aro_layer *l);
struct ui_snap *ui_snap_create(struct wlr_scene_tree *parent, struct aro_view *v, int radius);
void ui_snap_sync(struct ui_snap *s, struct aro_view *v);
void ui_snap_place(struct ui_snap *s, ly_box b, ly_box clip);
void ui_snap_opacity(struct ui_snap *s, float a);
struct wlr_scene_node *ui_snap_node(struct ui_snap *s);
void ui_snap_keep(struct aro_view *v);
void ui_snap_forget(struct aro_view *v);

/* drop preview */
bool ui_preview_create(struct aro_preview *p, struct aro_server *s);
void ui_preview_show(struct aro_preview *p, bool visible);
void ui_preview_geometry(struct aro_preview *p, ly_box b);
void ui_preview_finish(struct aro_preview *p);
void ui_preview_retheme(struct aro_preview *p);

#endif
