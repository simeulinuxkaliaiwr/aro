#!/usr/bin/env bash
# run.sh ARO AROCTL CLIENTDIR [multi]: start aro headless and run the test clients; multi uses two monitors

set -u
ARO=$1 CTL=$2 CLIENTS=$3 MODE=${4:-main}
OUTPUTS=1
[ "$MODE" = multi ] && OUTPUTS=2

# short on purpose: a unix socket path must fit in 108 bytes
T=$(mktemp -d /tmp/aro-test.XXXXXX)
PID=
FAILED=0

cleanup() {
	[ -n "$PID" ] && kill "$PID" 2>/dev/null
	rm -rf "$T"
}
trap cleanup EXIT

mkdir -p "$T/config/aro" "$T/run" "$T/state"
chmod 700 "$T/run"

config() {
	printf '%s\n' "confirm_quit = false" "wallpaper = none" "$@" > "$T/config/aro/config"
}

ok() { echo "ok    $1"; }
bad() {
	echo "FAIL  $1"
	FAILED=1
}

alive() {
	kill -0 "$PID" 2>/dev/null && return 0
	echo "aro is gone; the end of its output:"
	tail -n 30 "$T/aro.err"
	exit 1
}

sock() { ls "$T"/run/aro-*.sock 2>/dev/null | head -n 1; }

client() {
	env -i PATH="$PATH" HOME="$T" XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
		ASAN_OPTIONS=detect_leaks=0 timeout 30 "$CLIENTS/$@"
}

ctl() {
	env -i PATH="$PATH" XDG_RUNTIME_DIR="$T/run" ARO_SOCKET="$(sock)" timeout 5 "$CTL" "$@"
}

# a bogus DISPLAY makes aro act nested, so it leaves the session's portals alone
start_aro() {
	env -i PATH="$PATH" HOME="$T" DISPLAY=:aro-test \
		XDG_CONFIG_HOME="$T/config" XDG_RUNTIME_DIR="$T/run" XDG_STATE_HOME="$T/state" \
		WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=$OUTPUTS ${1:+WLR_RENDERER=$1} \
		ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
		"$ARO" -l "$T/aro.log" > "$T/aro.err" 2>&1 &
	PID=$!
	for _ in $(seq 100); do
		[ -S "$T/run/wayland-0" ] && [ -n "$(sock)" ] && return 0
		kill -0 "$PID" 2>/dev/null || return 1
		sleep 0.1
	done
	return 1
}

# wait until a background client prints a line
wait_for() {
	for _ in $(seq 100); do
		grep -q "$2" "$1" 2>/dev/null && return 0
		sleep 0.1
	done
	return 1
}

config
# pixman needs no GPU; a SceneFX build needs GLES, so it falls back to the default
FX=${ARO_TEST_EFFECTS:-}         # a SceneFX build, from meson
if start_aro pixman; then
	ok "aro starts headless (pixman)"
elif grep -q SceneFX "$T/aro.err" && start_aro ""; then
	ok "aro starts headless (GLES, for SceneFX)"
else
	echo "FAIL  aro did not start:"
	tail -n 20 "$T/aro.err"
	exit 1
fi
ctl version > /dev/null && ok "aroctl answers" || bad "aroctl answers"

if [ "$MODE" = main ]; then

# protocols apps and tools rely on; explicit sync only exists on GPUs with timelines
client globals > "$T/globals.out"
for p in zwp_keyboard_shortcuts_inhibit_manager_v1 ext_workspace_manager_v1 zwp_pointer_gestures_v1 zwp_tablet_manager_v2 wp_tearing_control_manager_v1 ext_image_copy_capture_manager_v1 \
	zwlr_layer_shell_v1 zwlr_screencopy_manager_v1 hyprland_toplevel_export_manager_v1; do
	grep -q "^$p " "$T/globals.out" && ok "offers $p" || bad "offers $p"
done
grep -q "^xwayland_shell_v1 " "$T/globals.out" && bad "xwayland_shell hidden from other clients" \
	|| ok "xwayland_shell hidden from other clients"

# a sandboxed app (Flatpak) keeps the basics but none of the privileged protocols
client sandbox > "$T/sandbox.out" 2>&1 || bad "sandboxed client connects"
for p in wl_compositor xdg_wm_base wl_seat; do
	grep -qx "$p" "$T/sandbox.out" || bad "sandbox keeps $p"
done
for p in zwlr_screencopy_manager_v1 zwlr_layer_shell_v1 zwp_virtual_keyboard_manager_v1 \
	zwlr_data_control_manager_v1 ext_session_lock_manager_v1; do
	grep -qx "$p" "$T/sandbox.out" && bad "sandbox cannot see $p"
done
ok "sandboxed clients see only safe protocols"
alive

# an input method lets go of the keyboard, then types into a field: both
# crashed aro, whose handlers read the data wlroots sends as NULL (#1).
# a field only gets the input method with keyboard focus, so a virtual
# keyboard stays around; this runs early, before other tests move focus
if command -v wtype > /dev/null; then
	env -i PATH="$PATH" XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 wtype -s 4000 -k Shift_L &
	KB=$!
	sleep 0.5
	if client ime > "$T/ime.out" 2>&1 && grep -q "^committed xin chào" "$T/ime.out" \
		&& grep -q "^grab released" "$T/ime.out"; then
		ok "input method text reaches the field"
	else
		bad "input method text reaches the field: $(tail -n 1 "$T/ime.out")"
	fi
	kill "$KB" 2> /dev/null
	wait "$KB" 2> /dev/null
	alive
else
	echo "skip  input methods (no wtype)"
fi

# the keyboard around the lock screen: a layer surface must not take it from
# the lock, unlocking must give it back, and a gone keyboard must not stop it
if client lock-focus > "$T/lock-focus.out" 2>&1; then
	ok "the keyboard follows focus around the lock"
else
	bad "the keyboard follows focus around the lock: $(grep -m 1 -v '^ok' "$T/lock-focus.out")"
fi
alive

# 1. popups with no parent: this crashed aro on every waybar tooltip
client popup-orphan > /dev/null && ok "parentless popups" || bad "parentless popups"
alive

# 2. a layer-shell tooltip is drawn, not just survived
client layer-popup 3 > "$T/popup.out" 2>&1 &
CP=$!
if wait_for "$T/popup.out" "tooltip drawn"; then
	ok "layer-shell tooltip configured"
	if command -v grim > /dev/null; then
		read -r X Y < <(sed -n 's/^tooltip placed at \([0-9-]*\),\([0-9-]*\),.*/\1 \2/p' "$T/popup.out")
		sleep 0.3
		px=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$((X + 100)),$((Y + 60)) 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')
		[ "$px" = "ff0000" ] && ok "layer-shell tooltip drawn (red at $((X + 100)),$((Y + 60)))" \
			|| bad "layer-shell tooltip drawn: pixel is '$px', expected ff0000"
	else
		echo "skip  layer-shell tooltip drawn (no grim)"
	fi
else
	bad "layer-shell tooltip configured"
	cat "$T/popup.out"
fi
wait "$CP" || bad "layer-popup client exited with an error"

# a gadget made after a bar still keeps clear of the bar's exclusive zone
client layer-zone 3 > "$T/zone.out" 2>&1 &
CZ=$!
if wait_for "$T/zone.out" "both drawn" && command -v grim > /dev/null; then
	sleep 0.4
	zpx() {
		env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$1 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n'
	}
	px=$(zpx 20,660)
	[ "$px" = "ff0000" ] && ok "layer-shell: a gadget sits above a bar's exclusive zone" \
		|| bad "layer-shell: a gadget sits above a bar's exclusive zone: pixel is '$px', expected ff0000"
fi
wait "$CZ" || bad "layer-zone client exited with an error"
alive

# 3. workspaces for bars, with the same rule as aro's own bar
ws() { client extws expect "$1" > /dev/null || bad "workspaces: $2"; }
ws "[1] 2 3 4" "four at start, first active"
client extws activate 3 && ws "1 2 [3] 4" "a bar switches to 3"
ctl dispatch workspace 7 > /dev/null && ws "1 2 3 4 5 6 [7]" "the list grows to 7"
ctl dispatch workspace 2 > /dev/null && ws "1 [2] 3 4" "and shrinks back"
ctl dispatch workspace 1 > /dev/null
ok "ext-workspace checks done"
alive

# 4. windows through every layout, then closing
client window 3 4 > "$T/win.out" 2>&1 &
CW=$!
if wait_for "$T/win.out" "3 windows open"; then
	n=$(ctl -j windows | grep -o '"id":' | wc -l)
	[ "$n" -eq 3 ] && ok "three windows mapped" || bad "three windows mapped: aroctl sees $n"
	grep -q "3 tiled" "$T/win.out" && ok "tiled windows are told they are tiled" \
		|| bad "tiled windows are told they are tiled: $(cat "$T/win.out")"
	for step in "layout monocle" "focus right" "focus left" "layout dwindle" \
		"layout manual" "layout monocle" "workspace 2" "workspace 1" "layout manual"; do
		ctl dispatch $step > /dev/null || bad "dispatch $step"
		sleep 0.15
		alive
	done
	ok "layouts, focus and workspace switches with windows open"

	# screen sharing: the captured frame shows the windows' colour, 203040
	sleep 0.5                       # let the last layout change settle
	c=$(client capture output 2>&1)
	case $c in *"pixel 203040"*) ok "screen capture shows the windows" ;;
		*) bad "screen capture shows the windows: $c" ;; esac
	if grep -q "^ext_foreign_toplevel_image_capture_source_manager_v1 " "$T/globals.out"; then
		c=$(client capture window aro-test 2>&1)
		case $c in *"pixel 203040"*) ok "single-window capture" ;;
			*) bad "single-window capture: $c" ;; esac
	else
		bad "single-window capture: not offered"
	fi
	# Quickshell's window previews: Hyprland's export, by wlr handle and by aro's id
	c=$(client export aro-test 2>&1)
	case $c in *"pixel 203040"*) ok "window export by handle" ;;
		*) bad "window export by handle: $c" ;; esac
	id=$(ctl -j windows | grep -o '"id": *[0-9]*' | head -1 | grep -o '[0-9]*$')
	c=$(client export id "$id" 2>&1)
	case $c in *"pixel 203040"*) ok "window export by id" ;;
		*) bad "window export by id ($id): $c" ;; esac
	c=$(client export id 999999 2>&1)
	case $c in *"frame failed"*) ok "window export of no window fails" ;;
		*) bad "window export of no window fails: $c" ;; esac
else
	bad "three windows mapped"
	cat "$T/win.out"
fi
wait "$CW" || bad "window client exited with an error"
n=$(ctl -j windows | grep -o '"id":' | wc -l)
[ "$n" -eq 0 ] && ok "windows closed" || bad "windows closed: aroctl still sees $n"
alive

# 4a. a modal dialog floats even without a parent window; a plain window tiles
client window 1 2 modal > "$T/modal.out" 2>&1 &
CM=$!
if wait_for "$T/modal.out" "1 windows open"; then
	ctl windows | grep -q "floating.*aro-test" && ok "modal dialog floats" || bad "modal dialog floats"
else
	bad "modal dialog floats: it never opened"
fi
wait "$CM" || bad "modal client exited with an error"
client window 1 2 > "$T/plain.out" 2>&1 &
CM=$!
if wait_for "$T/plain.out" "1 windows open"; then
	ctl windows | grep -q "tiled.*aro-test" && ok "plain window tiles" || bad "plain window tiles"
fi
wait "$CM"
alive

# 4e. a sticky window follows workspace switches until it is tiled again
client window 1 4 modal > "$T/sticky.out" 2>&1 &
CS=$!
if wait_for "$T/sticky.out" "1 windows open"; then
	wsof() { ctl -j windows | grep -o '"workspace":[0-9]*,"state":"[a-z]*"' | head -n 1; }
	ctl dispatch sticky > /dev/null
	ctl dispatch workspace 3 > /dev/null; sleep 0.3
	[ "$(wsof)" = '"workspace":3,"state":"sticky"' ] && ok "sticky window follows to workspace 3" \
		|| bad "sticky window follows to workspace 3: $(wsof)"
	ctl dispatch float > /dev/null
	ctl dispatch workspace 1 > /dev/null; sleep 0.3
	[ "$(wsof)" = '"workspace":3,"state":"tiled"' ] && ok "tiling it ends stickiness" \
		|| bad "tiling it ends stickiness: $(wsof)"
fi
wait "$CS"
alive

# 4e2. the float key frees a tiled window at float_scale, centred, and the app's
# next commit at its old tile size doesn't undo that (#2)
client window 1 4 > "$T/floatkey.out" 2>&1 &
CF=$!
if wait_for "$T/floatkey.out" "1 windows open"; then
	ctl dispatch float > /dev/null; sleep 0.6
	read -r fw fx < <(ctl -j windows | grep -o '"x":-\?[0-9]*,"y":-\?[0-9]*,"width":[0-9]*' | head -n 1 \
		| sed -E 's/"x":(-?[0-9]*),"y":-?[0-9]*,"width":([0-9]*)/\2 \1/')
	ow=$(ctl -j outputs | grep -o '"width":[0-9]*' | head -n 1 | cut -d: -f2)
	if [ -n "$fw" ] && [ "$fw" -lt $((ow * 6 / 10)) ] && [ "$fw" -gt $((ow * 4 / 10)) ] &&
	   [ $((2 * fx + fw - ow)) -le 2 ] && [ $((2 * fx + fw - ow)) -ge -2 ]; then
		ok "the float key gives float_scale, centred"
	else
		bad "the float key gives float_scale, centred: width $fw at x $fx on $ow"
	fi
fi
wait "$CF"
alive

# 4e3. a window that sizes itself below float_min_width gets a frame that fits
# it, not a 240-wide one with a strip beside it (an SDL window at 200x200)
config "border = 2" "header_height = 26"
sleep 0.3
client window 1 3 fixed 200 200 > "$T/small.out" 2>&1 &
CF=$!
if wait_for "$T/small.out" "1 windows open"; then
	sleep 0.6
	read -r sw sh sx < <(ctl -j windows | grep -o '"x":-\?[0-9]*,"y":-\?[0-9]*,"width":[0-9]*,"height":[0-9]*' \
		| head -n 1 | sed -E 's/"x":(-?[0-9]*),"y":-?[0-9]*,"width":([0-9]*),"height":([0-9]*)/\2 \3 \1/')
	ow=$(ctl -j outputs | grep -o '"width":[0-9]*' | head -n 1 | cut -d: -f2)
	[ "$sw $sh" = "204 230" ] && ok "a small window's frame fits it" \
		|| bad "a small window's frame fits it: ${sw}x$sh, the client is 200x200"
	[ -n "$sx" ] && [ $((2 * sx + sw - ow)) -le 2 ] && [ $((2 * sx + sw - ow)) -ge -2 ] \
		&& ok "a small window is centred" || bad "a small window is centred: width $sw at x $sx on $ow"
fi
wait "$CF"
alive
config

# 4f. the scratchpad hides a window and brings it to whatever workspace is showing
client window 2 5 > "$T/scratch.out" 2>&1 &
CX=$!
if wait_for "$T/scratch.out" "2 windows open"; then
	# "state visible focused" of the window with id $1
	sx() { ctl -j windows | grep -o "\"id\":$1,[^}]*" | sed -E 's/.*"state":"([a-z]*)".*"focused":([a-z]*),"visible":([a-z]*).*/\1 \3 \2/'; }
	id=$(ctl windows | awk '$1 == "*" { print $2 }')
	ctl dispatch scratchpad > /dev/null; sleep 0.3
	[ "$(sx "$id")" = "scratchpad false false" ] && ok "scratchpad hides the window" \
		|| bad "scratchpad hides the window: $(sx "$id")"
	ctl dispatch workspace 2 > /dev/null
	ctl dispatch scratchpad_show "nothing-*" > /dev/null; sleep 0.3
	[ "$(sx "$id")" = "scratchpad false false" ] && ok "scratchpad_show with no match does nothing" \
		|| bad "scratchpad_show with no match does nothing: $(sx "$id")"
	ctl dispatch scratchpad_show "AR?-test" > /dev/null; sleep 0.3
	[ "$(sx "$id")" = "floating true true" ] && ok "scratchpad_show brings it to workspace 2" \
		|| bad "scratchpad_show brings it to workspace 2: $(sx "$id")"
	ctl dispatch scratchpad_show > /dev/null; sleep 0.3
	[ "$(sx "$id")" = "scratchpad false false" ] && ok "scratchpad_show again hides it" \
		|| bad "scratchpad_show again hides it: $(sx "$id")"
	ctl dispatch scratchpad_show > /dev/null
	ctl dispatch scratchpad > /dev/null
	ctl dispatch scratchpad_show > /dev/null; sleep 0.3
	[ "$(sx "$id")" = "floating true true" ] && ok "scratchpad on a shown one takes it out" \
		|| bad "scratchpad on a shown one takes it out: $(sx "$id")"
	ctl dispatch workspace 1 > /dev/null
fi
wait "$CX"
alive

# 4f2. rules size and place a floating window, and follow a reload
config "rule = app_id:aro-test float size 400 300 position 10 20 sticky no_border"
sleep 0.3
client window 1 4 > "$T/rules.out" 2>&1 &
CR=$!
if wait_for "$T/rules.out" "1 windows open"; then
	rg() { ctl -j windows | grep -o '"state":"[a-z]*"\|"width":[0-9]*,"height":[0-9]*' | tr '\n' ' '; }
	ctl -j windows | grep -q '"state":"sticky".*"x":10,"y":20,"width":400,"height":300' \
		&& ok "rule: size, position and sticky" || bad "rule: size, position and sticky: $(rg)"
	config "rule = app_id:aro-test float size 50% 50% center"
	sleep 0.5
	ctl -j windows | grep -q '"width":640,' && ok "rule: a reload resizes it to 50%" \
		|| bad "rule: a reload resizes it to 50%: $(rg)"
fi
wait "$CR"
alive
config

# 4f2b. a window that asks to be moved (SDL's hit test) gets the release, so later clicks still reach it
config "rule = app_id:aro-test float size 400 300 position 100 100"
sleep 0.3
client selfmove 5 > "$T/selfmove.out" 2>&1 &
CM=$!
if wait_for "$T/selfmove.out" "open"; then
	client click left 300 250 600 450
	sleep 0.3
	# the move starts when aro reads the request, a drag step or so after the press
	read -r mx my < <(ctl -j windows | grep -o '"x":[0-9-]*,"y":[0-9-]*' | head -n 1 | tr -dc '0-9, ' | tr ',' ' ')
	[ "${mx:-0}" -ge 350 ] && [ "${my:-0}" -ge 250 ] && ok "selfmove: the window moves where it was dragged" \
		|| bad "selfmove: the window moves where it was dragged: at ${mx:-?},${my:-?}"
	grep -q "release 1" "$T/selfmove.out" && ok "selfmove: the release that ends the move reaches it" \
		|| bad "selfmove: the release that ends the move reaches it"
	client click left 600 450
	wait_for "$T/selfmove.out" "release 2" && ok "selfmove: a click after the move reaches it" \
		|| bad "selfmove: a click after the move reaches it: $(tr '\n' ' ' < "$T/selfmove.out")"
fi
wait "$CM"
alive
config

# 4f2c. sweep: a box drawn first is the window's first size, where it was drawn
config "rule = app_id:aro-test no_border no_header"
sleep 0.3
wbox() { ctl -j windows | grep -o '"state":"[a-z]*"\|"x":[0-9-]*,"y":[0-9-]*,"width":[0-9]*,"height":[0-9]*' | tr '\n' ' '; }
ctl dispatch sweep "$CLIENTS/window 1 3 > $T/sweep.out 2>&1" > /dev/null
client click left 200 150 700 550
if wait_for "$T/sweep.out" "1 windows open"; then
	grep -q "first buffer 500x400" "$T/sweep.out" && ok "sweep: the first buffer is the box's size" \
		|| bad "sweep: the first buffer is the box's size: $(tr '\n' ' ' < "$T/sweep.out")"
	ctl -j windows | grep -q '"state":"floating".*"x":200,"y":150,"width":500,"height":400' \
		&& ok "sweep: it floats where the box was drawn" || bad "sweep: it floats where the box was drawn: $(wbox)"
else
	bad "sweep: the command ran once the box was drawn"
fi
sleep 3.2
alive
# a right click gives up; the next window opens as it always would
ctl dispatch sweep > /dev/null
client click right 300 300
client window 1 2 > "$T/sweep2.out" 2>&1 &
CS=$!
if wait_for "$T/sweep2.out" "1 windows open"; then
	ctl windows | grep -q "tiled.*aro-test" && ok "sweep: a right click gives up" \
		|| bad "sweep: a right click gives up: $(wbox)"
fi
wait "$CS"
# a click with no drag runs the command with no box
ctl dispatch sweep "$CLIENTS/window 1 2 > $T/sweep3.out 2>&1" > /dev/null
client click left 300 300
if wait_for "$T/sweep3.out" "1 windows open"; then
	ctl windows | grep -q "tiled.*aro-test" && ok "sweep: a click opens it the usual way" \
		|| bad "sweep: a click opens it the usual way: $(wbox)"
else
	bad "sweep: a click still runs the command"
fi
sleep 2.2
# a dialog leaves the box to the next plain window
ctl dispatch sweep > /dev/null
client click left 100 100 550 380
client window 1 2 modal > "$T/sweep4.out" 2>&1 &
CS=$!
if wait_for "$T/sweep4.out" "1 windows open"; then
	grep -q "first buffer 450x280" "$T/sweep4.out" && bad "sweep: a dialog does not take the box" \
		|| ok "sweep: a dialog does not take the box"
	client window 1 1 > "$T/sweep5.out" 2>&1
	grep -q "first buffer 450x280" "$T/sweep5.out" && ok "sweep: the next plain window does" \
		|| bad "sweep: the next plain window does: $(tr '\n' ' ' < "$T/sweep5.out")"
fi
wait "$CS"
alive
config

# 4f3. opacity holds on a window that starts floating (a commit resets its buffer)
config "rule = app_id:aro-test float size 400 300 position 100 100 opacity 0.5"
sleep 0.3
client window 1 3 > "$T/fade.out" 2>&1 &
CF=$!
if wait_for "$T/fade.out" "1 windows open" && command -v grim > /dev/null; then
	sleep 0.6
	px=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
		grim -g "300,250 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')
	[ -n "$px" ] && [ "$px" != "203040" ] && ok "rule: opacity fades a floating window ($px)" \
		|| bad "rule: opacity fades a floating window: pixel is '$px'"
fi
wait "$CF"
alive
config

# 4f3b. header_gloss lights the header; header_opacity shows what is behind it
hdr="frame = 0x101010ff
frame_focus = 0x101010ff
background = 0xff0000ff
rule = app_id:aro-test float size 400 300 position 100 100"
config "$hdr"
sleep 0.3
client window 1 5 > "$T/hdr.out" 2>&1 &
CH=$!
if wait_for "$T/hdr.out" "1 windows open" && command -v grim > /dev/null; then
	hpx() {
		env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$1 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n'
	}
	sleep 0.6
	plain=$(hpx 300,105)
	[ "$plain" = "101010" ] && ok "header: plain frame colour ($plain)" || bad "header: plain frame colour: pixel is '$plain'"
	config "$hdr" "header_gloss = 1"
	sleep 0.6
	lit=$(hpx 300,105)
	[ -n "$lit" ] && [ "$((0x${lit%????}))" -gt "$((0x30))" ] && ok "header_gloss lights the header ($lit)" \
		|| bad "header_gloss lights the header: pixel is '$lit'"
	config "$hdr" "header_opacity = 0.3"
	sleep 0.6
	see=$(hpx 300,120)
	if [ -n "$FX" ]; then
		r=$((0x${see%????})); g=$((0x$(echo "$see" | cut -c3-4)))
		[ -n "$see" ] && [ "$r" -gt $((g + 64)) ] && ok "header_opacity shows what is behind ($see)" \
			|| bad "header_opacity shows what is behind: pixel is '$see'"
	else
		[ "$see" = "101010" ] && ok "header_opacity: headers stay solid without SceneFX" \
			|| bad "header_opacity: headers stay solid without SceneFX: pixel is '$see'"
	fi
fi
wait "$CH"
alive
config

# 4f3b2. no_bg: a see-through window shows the wallpaper, not aro's backdrop
nobg="background = 0xff0000ff
rule = app_id:aro-test float size 400 300 position 100 100 no_header"
config "$nobg"
sleep 0.3
client window 1 4 clear > "$T/nobg.out" 2>&1 &
CN=$!
if wait_for "$T/nobg.out" "1 windows open" && command -v grim > /dev/null; then
	npx() {
		env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$1 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n'
	}
	sleep 0.6
	held=$(npx 300,250)
	[ -n "$held" ] && [ "$held" != "ff0000" ] && ok "a see-through window has aro's backdrop behind it ($held)" \
		|| bad "a see-through window has aro's backdrop behind it: pixel is '$held'"
	config "${nobg/no_header/no_header no_bg}"
	sleep 0.6
	gone=$(npx 300,250)
	[ "$gone" = "ff0000" ] && ok "rule: no_bg shows what is behind" \
		|| bad "rule: no_bg shows what is behind: pixel is '$gone'"
fi
wait "$CN"
alive
config

# 4f3c. overview_layers keeps a gadget sharp over the overview's tint, and gives it back after
if command -v grim > /dev/null; then
	opx() {
		env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$1 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n'
	}
	config "overview_tint = 0x000000ff" "overview_ms = 0"
	client layer-zone 5 > "$T/keep.out" 2>&1 &
	CK=$!
	if wait_for "$T/keep.out" "both drawn"; then
		sleep 0.3
		ctl dispatch overview > /dev/null; sleep 0.4
		px=$(opx 20,660)
		[ "$px" = "000000" ] && ok "overview: the tint covers the layers under it" \
			|| bad "overview: the tint covers the layers under it: pixel is '$px'"
		ctl dispatch overview > /dev/null; sleep 0.3
		config "overview_tint = 0x000000ff" "overview_ms = 0" "overview_layers = test-*"
		sleep 0.3
		ctl dispatch overview > /dev/null; sleep 0.4
		px=$(opx 20,660)
		[ "$px" = "ff0000" ] && ok "overview_layers: a listed layer stays over the tint" \
			|| bad "overview_layers: a listed layer stays over the tint: pixel is '$px'"
		ctl dispatch overview > /dev/null; sleep 0.4
		px=$(opx 20,660)
		[ "$px" = "ff0000" ] && ok "overview_layers: the layer is back in place after" \
			|| bad "overview_layers: the layer is back in place after: pixel is '$px'"
	else
		bad "overview_layers: the gadget never drew"
	fi
	wait "$CK" || bad "layer-zone client exited with an error"
	alive
	config
fi

# 4f4. the overview shows a window's subsurfaces too, not just its main surface (Firefox)
client window 2 4 sub > "$T/sub.out" 2>&1 &
CU=$!
if wait_for "$T/sub.out" "2 windows open" && command -v grim > /dev/null; then
	ctl dispatch overview > /dev/null
	sleep 0.8
	red=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 grim -t ppm - 2>/dev/null \
		| tail -c +17 | od -An -tx1 -v -w3 | grep -c ' ff 00 00')
	[ "$red" -gt 1000 ] && ok "overview shows subsurfaces ($red red pixels)" \
		|| bad "overview shows subsurfaces: $red red pixels"
	ctl dispatch overview > /dev/null
fi
wait "$CU"
alive

# 4f5. tabbed groups: group, switch tabs by key, click and wheel, drag onto a title, ungroup
config "layout = manual" "focus_follows_mouse = false" "switcher_debounce_ms = 0"
sleep 0.3
client window 3 8 > "$T/grp.out" 2>&1 &
CG=$!
if wait_for "$T/grp.out" "3 windows open"; then
	# "id:state:visible" for each window, focused one marked with *
	gs() { ctl -j windows | grep -o '"id":[0-9]*\|"state":"[a-z]*"\|"focused":[a-z]*\|"visible":[a-z]*' \
		| paste -d, - - - - | sed -E 's/"id":([0-9]+),"state":"([a-z]+)","focused":([a-z]+),"visible":([a-z]+)/\2:\4:\3/;s/:true$/*/;s/:false$//' | tr '\n' ' '; }
	ctl dispatch group left > /dev/null; sleep 0.3
	case "$(gs)" in *"tabbed:false tabbed:true*"*) ok "group: joins the tile to the left as a tab" ;;
		*) bad "group: joins the tile to the left as a tab: $(gs)" ;; esac
	ctl dispatch tab next > /dev/null; sleep 0.3
	case "$(gs)" in *"tabbed:true* tabbed:false"*) ok "group: tab next shows the other tab" ;;
		*) bad "group: tab next shows the other tab: $(gs)" ;; esac
	ctl dispatch ungroup > /dev/null; sleep 0.3
	case "$(gs)" in *"tiled:true tiled:true* tiled:true"*) ok "group: ungroup gives it its own tile again" ;;
		*) bad "group: ungroup gives it its own tile again: $(gs)" ;; esac
	# the right-hand window's title dragged onto its neighbour's title
	gxy() { ctl windows | awk -v n="$1" 'NR > 1 && ++k == n { i = ($1 == "*") ? 2 : 1; split($(i + 4), a, "[x+]"); print a[3], a[4], a[1] }'; }
	read -r x y w < <(gxy 3)
	read -r x2 y2 _ < <(gxy 2)
	client click left $((x + w / 2)) $((y + 12)) $((x2 + 40)) $((y2 + 12))
	sleep 0.5
	case "$(gs)" in *"tabbed"*"tabbed"*) ok "group: dropping a window on a title makes a tab" ;;
		*) bad "group: dropping a window on a title makes a tab: $(gs)" ;; esac
	# the group's tile, wherever the drop left it: its first tab is at the left
	read -r x2 y2 < <(ctl windows | awk '/tabbed/ { i = ($1 == "*") ? 2 : 1; split($(i + 4), a, "[x+]"); print a[3], a[4]; exit }')
	before=$(gs)
	client click left $((x2 + 40)) $((y2 + 12)); sleep 0.3
	[ "$(gs)" != "$before" ] && ok "group: clicking the other tab shows it" \
		|| bad "group: clicking the other tab shows it: $(gs)"
	before=$(gs)
	client click down $((x2 + 40)) $((y2 + 12)); sleep 0.3
	[ "$(gs)" != "$before" ] && ok "group: the wheel over the tabs steps through them" \
		|| bad "group: the wheel over the tabs steps through them: $(gs)"
fi
wait "$CG"
alive
config

# 4g. layout = scroll: columns on a strip, the screen scrolls to focus, neighbours peek in
# focus follows mouse too: aro moving the pointer after a key press must not steal focus back
config "layout = scroll" "switcher_debounce_ms = 0" "focus_follows_mouse = true"
sleep 0.3
# geometry of window N as "x w", from aroctl's WxH+X+Y column
geo() {
	ctl windows | awk -v id="$1" '{
		i = ($1 == "*") ? 2 : 1
		if ($i != id) next
		split($(i + 4), a, "x"); r = a[2]; r = substr(r, match(r, /[+-]/))
		print substr(r, 1, match(substr(r, 2), /[+-]/)) + 0, a[1]
	}'
}
focus_id() { ctl windows | awk '$1 == "*" { print $2 }'; }
client window 4 8 > "$T/scroll.out" 2>&1 &
CW=$!
if wait_for "$T/scroll.out" "4 windows open"; then
	sleep 0.3
	ids=$(ctl windows | awk 'NR > 1 { print ($1 == "*") ? $2 : $1 }' | sort -n | tr '\n' ' ')
	set -- $ids
	ctl dispatch focus left > /dev/null; ctl dispatch focus left > /dev/null
	sleep 0.3
	f=$(focus_id)
	read fx fw <<< "$(geo "$f")"
	read lx lw <<< "$(geo "$1")"
	[ "$f" = "$2" ] && [ "$fx" -ge 0 ] && [ $((fx + fw)) -le 1280 ] \
		&& ok "scroll: the strip follows focus" || bad "scroll: the strip follows focus ($f at $fx+$fw)"
	edge=$((lx + lw))
	[ "$edge" -gt 0 ] && [ "$edge" -lt "$fx" ] && ok "scroll: the previous column peeks in ($edge px)" \
		|| bad "scroll: the previous column peeks in ($lx+$lw)"
	ctl dispatch resize right > /dev/null
	sleep 0.2
	read fx2 fw2 <<< "$(geo "$f")"
	[ "$fw2" -gt "$fw" ] && ok "scroll: resize widens the column" || bad "scroll: resize widens the column"
	ctl dispatch maximize > /dev/null; sleep 0.2
	read mx mw <<< "$(geo "$f")"
	ctl dispatch maximize > /dev/null; sleep 0.2
	read bx bw <<< "$(geo "$f")"
	[ "$mw" -ge 1200 ] && [ "$mx" -ge 0 ] && [ $((mx + mw)) -le 1280 ] && [ "$bw" = "$fw2" ] && ok "scroll: maximize fills the screen and goes back" \
		|| bad "scroll: maximize fills the screen and goes back ($fw2 -> $mx+$mw -> $bw)"
	# presets 1/3, 1/2, 2/3 of 1262: from the resized width, next is 2/3, then round to 1/3
	ctl dispatch width > /dev/null; sleep 0.2
	read px pw1 <<< "$(geo "$f")"
	ctl dispatch width > /dev/null; sleep 0.2
	read px pw2 <<< "$(geo "$f")"
	[ "$pw1" = 841 ] && [ "$pw2" = 421 ] && ok "scroll: width steps through the presets" \
		|| bad "scroll: width steps through the presets ($fw2 -> $pw1 -> $pw2)"
	ctl dispatch workspace 2 > /dev/null; sleep 0.2
	ctl dispatch workspace 1 > /dev/null; sleep 0.3
	[ "$(focus_id)" = "$f" ] && ok "scroll: coming back keeps the column" || bad "scroll: coming back keeps the column"
	ctl dispatch layout manual > /dev/null
	sleep 0.3
	neg=$(ctl windows | awk 'NR > 1 { i = ($1 == "*") ? 2 : 1; if ($(i + 4) ~ /x[0-9]+-/) print "off" }')
	[ -z "$neg" ] && ok "scroll: leaving it restores the splits" || bad "scroll: leaving it restores the splits"
	c=$(client capture output 2>&1)
	case $c in *captured*) ok "scroll: screen capture still works" ;; *) bad "scroll: screen capture: $c" ;; esac
	ctl dispatch layout scroll > /dev/null
	# split down stacks the next window in the focused column, like tiling
	ctl dispatch split down > /dev/null
	client window 1 3 > "$T/stack.out" 2>&1 &
	CK=$!
	if wait_for "$T/stack.out" "1 windows open"; then
		sleep 0.3
		new=$(focus_id)
		ctl dispatch focus up > /dev/null
		above=$(focus_id)
		read nx nw <<< "$(geo "$new")"
		read ax aw <<< "$(geo "$above")"
		[ "$above" != "$new" ] && [ "$nx" = "$ax" ] && ok "scroll: split down stacks in the column" \
			|| bad "scroll: split down stacks in the column ($new at $nx, $above at $ax)"
	fi
	wait "$CK"
	ctl dispatch overview > /dev/null; sleep 0.6
	ctl dispatch overview > /dev/null; sleep 0.4
	alive
	ok "scroll: the overview shows the strip"
fi
wait "$CW" || bad "scroll client exited with an error"
config
sleep 0.3
alive

# 4g2. layout = canvas: every window floats on a plane, the screen a camera over it
config "layout = canvas" "focus_follows_mouse = false" "switcher_debounce_ms = 0"
sleep 0.3
# window N as "x y w h", from aroctl's WxH+X+Y column; x and y may be negative
cgeo() {
	ctl windows | awk -v id="$1" '{
		i = ($1 == "*") ? 2 : 1
		if ($i != id) next
		g = $(i + 4); match(g, /^[0-9]+x[0-9]+/); split(substr(g, 1, RLENGTH), wh, "x")
		r = substr(g, RLENGTH + 1); p = match(substr(r, 2), /[+-]/)
		print substr(r, 1, p) + 0, substr(r, p + 1) + 0, wh[1], wh[2]
	}'
}
client window 2 28 > "$T/canvas.out" 2>&1 &
CC=$!
if wait_for "$T/canvas.out" "2 windows open"; then
	sleep 0.4
	set -- $(ctl windows | awk 'NR > 1 { print ($1 == "*") ? $2 : $1 }' | sort -n)
	A=$1 B=$2
	[ "$(ctl windows | grep -c floating)" = 2 ] && ok "canvas: new windows float" \
		|| bad "canvas: new windows float: $(ctl windows | tr '\n' '|')"
	read ax ay aw ah <<< "$(cgeo "$A")"
	read bx by bw bh <<< "$(cgeo "$B")"
	[ $((bx - ax)) = 32 ] && [ $((by - ay)) = 32 ] && ok "canvas: a second window cascades off the first" \
		|| bad "canvas: a second window cascades off the first ($ax,$ay / $bx,$by)"
	client click left 40 600 240 650
	sleep 1.5                       # a fling dies down
	read mx my _ _ <<< "$(cgeo "$A")"
	[ $((mx - ax)) -ge 200 ] && [ $((my - ay)) -ge 50 ] \
		&& ok "canvas: dragging the desktop moves the plane ($((mx - ax)),$((my - ay)))" \
		|| bad "canvas: dragging the desktop moves the plane ($ax,$ay -> $mx,$my)"
	read mbx mby _ _ <<< "$(cgeo "$B")"
	[ $((mbx - mx)) = 32 ] && [ $((mby - my)) = 32 ] && ok "canvas: every window moves with it" \
		|| bad "canvas: every window moves with it ($mx,$my / $mbx,$mby)"
	ctl dispatch pan home > /dev/null; sleep 0.6
	read hx hy _ _ <<< "$(cgeo "$A")"
	[ "$hx,$hy" = "$ax,$ay" ] && ok "canvas: pan home brings it all back" \
		|| bad "canvas: pan home brings it all back ($ax,$ay -> $hx,$hy)"
	client click down 40 600
	sleep 0.3
	read sx sy _ _ <<< "$(cgeo "$A")"
	[ "$sy" -lt "$ay" ] && [ "$sx" = "$ax" ] && ok "canvas: the wheel over the desktop scrolls the plane" \
		|| bad "canvas: the wheel over the desktop scrolls the plane ($ax,$ay -> $sx,$sy)"
	ctl dispatch pan home > /dev/null; sleep 0.6
	for _ in 1 2 3 4 5; do ctl dispatch pan right > /dev/null; done
	sleep 0.7
	read ox _ _ _ <<< "$(cgeo "$A")"
	[ "$ox" -lt -400 ] && ok "canvas: pan right leaves the windows behind ($ox)" \
		|| bad "canvas: pan right leaves the windows behind ($ox)"
	f=$(focus_id)
	if [ "$f" = "$A" ]; then other=$B dir=right; else other=$A dir=left; fi
	ctl dispatch focus $dir > /dev/null; sleep 0.7
	read fx fy fw fh <<< "$(cgeo "$other")"
	[ "$(focus_id)" = "$other" ] && [ "$fx" -ge 0 ] && [ $((fx + fw)) -le 1280 ] && [ "$fy" -ge 0 ] \
		&& ok "canvas: focus flies the camera to a window off screen" \
		|| bad "canvas: focus flies the camera to a window off screen ($(focus_id) at $fx,$fy)"
	ctl dispatch move left > /dev/null; ctl dispatch move left > /dev/null; sleep 0.3
	read gx _ _ _ <<< "$(cgeo "$other")"
	[ "$gx" -lt "$fx" ] && ok "canvas: mod+shift moves a window on the plane" \
		|| bad "canvas: mod+shift moves a window on the plane ($fx -> $gx)"
	ctl dispatch layout manual > /dev/null; sleep 0.4
	[ "$(ctl windows | grep -c tiled)" = 2 ] && ok "canvas: leaving it tiles the windows again" \
		|| bad "canvas: leaving it tiles the windows again: $(ctl windows | tr '\n' '|')"
	ctl dispatch layout canvas > /dev/null; sleep 0.4
	read tx _ tw _ <<< "$(cgeo "$A")"
	[ "$(ctl windows | grep -c floating)" = 2 ] && [ "$tw" -lt 1200 ] \
		&& ok "canvas: coming back floats them where the tiles were" \
		|| bad "canvas: coming back floats them where the tiles were: $(ctl windows | tr '\n' '|')"
	# on a canvas mod+o is the map: a click on a card goes to its window
	f=$(focus_id)
	if [ "$f" = "$A" ]; then other=$B; else other=$A; fi
	ctl dispatch overview > /dev/null; sleep 0.8
	ctl dispatch overview > /dev/null; sleep 0.6
	ctl dispatch overview > /dev/null; sleep 0.8
	# a right click folds the map away, and nothing else happens
	client click right 5 5
	sleep 0.6
	[ "$(focus_id)" = "$f" ] && ok "canvas: mod+o opens the map and a right click folds it" \
		|| bad "canvas: mod+o opens the map and a right click folds it ($(focus_id) != $f)"
	# a drag on the map moves the map, not the plane, and picks nothing
	read mx0 _ _ _ <<< "$(cgeo "$A")"
	ctl dispatch overview > /dev/null; sleep 0.8
	client click left 640 600 300 560; sleep 0.3
	read mx1 _ _ _ <<< "$(cgeo "$A")"
	[ "$(focus_id)" = "$f" ] && [ "$mx1" = "$mx0" ] && ok "canvas: dragging the map moves only the map" \
		|| bad "canvas: dragging the map moves only the map ($mx0 -> $mx1, focus $(focus_id))"
	# a click on empty map flies the camera to that spot: everything moves away from it
	client click left 1250 80; sleep 0.9
	read mx2 _ _ _ <<< "$(cgeo "$A")"
	# the spot is right of every card: the camera goes right, the windows left
	[ "$mx2" -lt $((mx1 - 200)) ] && ok "canvas: a click on empty map flies the camera there ($mx1 -> $mx2)" \
		|| bad "canvas: a click on empty map flies the camera there ($mx1 -> $mx2)"
	ctl dispatch pan home > /dev/null; sleep 0.6
	# a window carried to the screen's edge: the plane slides in under it
	f=$(focus_id)
	if [ "$f" = "$A" ]; then held=$A rest=$B; else held=$B rest=$A; fi
	read hx hy hw _ <<< "$(cgeo "$held")"
	read rx0 _ _ _ <<< "$(cgeo "$rest")"
	client click left $((hx + hw / 2)) $((hy + 10)) 1279 $((hy + 10)) 700; sleep 0.4
	read rx1 _ _ _ <<< "$(cgeo "$rest")"
	[ "$rx1" -lt $((rx0 - 100)) ] && ok "canvas: a window held at the edge pans the plane ($rx0 -> $rx1)" \
		|| bad "canvas: a window held at the edge pans the plane ($rx0 -> $rx1)"
	ctl dispatch pan home > /dev/null; sleep 0.6
	# maximize fills the screen and goes back where it was
	f=$(focus_id)
	read qx qy qw qh <<< "$(cgeo "$f")"
	ctl dispatch maximize > /dev/null; sleep 0.4
	read Mx My Mw Mh <<< "$(cgeo "$f")"
	ctl dispatch maximize > /dev/null; sleep 0.4
	read bx2 by2 bw2 bh2 <<< "$(cgeo "$f")"
	[ "$Mw" -gt 1100 ] && [ "$bx2,$by2,$bw2,$bh2" = "$qx,$qy,$qw,$qh" ] && ok "canvas: maximize fills the screen and goes back" \
		|| bad "canvas: maximize fills the screen and goes back ($qx,$qy ${qw}x$qh -> ${Mw}x$Mh -> $bx2,$by2 ${bw2}x$bh2)"
	# pan center: the focused window to the middle
	ctl dispatch pan right > /dev/null; ctl dispatch pan down > /dev/null; sleep 0.6
	ctl dispatch pan center > /dev/null; sleep 0.6
	read cx _ cw _ <<< "$(cgeo "$f")"
	mid=$((cx + cw / 2))
	[ "$mid" -gt 600 ] && [ "$mid" -lt 680 ] && ok "canvas: pan center brings the window to the middle ($mid)" \
		|| bad "canvas: pan center brings the window to the middle ($mid)"
	ctl dispatch pan home > /dev/null; sleep 0.6
	# a window closing hands the focus to one still there, not to nothing
	client window 1 1 > /dev/null 2>&1
	sleep 0.4
	nf=$(focus_id)
	[ "$nf" = "$A" ] || [ "$nf" = "$B" ] && ok "canvas: closing a window focuses the one used before" \
		|| bad "canvas: closing a window focuses the one used before (focus '$nf')"
	# canvas_close_focus = false: nothing takes the focus, and the camera stays put
	config "layout = canvas" "focus_follows_mouse = false" "switcher_debounce_ms = 0" "canvas_close_focus = false"
	ctl reload > /dev/null; sleep 0.3
	client window 1 2 > /dev/null 2>&1 &
	CW1=$!
	sleep 0.8
	cam0=$(ctl camera | cut -d' ' -f1-4)
	wait "$CW1" 2> /dev/null; sleep 0.6
	nf=$(focus_id); cam1=$(ctl camera | cut -d' ' -f1-4)
	[ -z "$nf" ] && [ "$cam1" = "$cam0" ] && ok "canvas_close_focus = false: a close leaves no focus and the camera still" \
		|| bad "canvas_close_focus = false: a close leaves no focus and the camera still (focus '$nf', '$cam0' -> '$cam1')"
	config "layout = canvas" "focus_follows_mouse = false" "switcher_debounce_ms = 0"
	ctl reload > /dev/null; sleep 0.3
	alive
fi
pkill -P "$CC" 2> /dev/null; kill "$CC" 2> /dev/null; wait "$CC" 2> /dev/null   # the client under the subshell too
sleep 0.5

# 4g2b. zoom on a canvas: the camera steps back from the plane and in again
config "layout = canvas" "focus_follows_mouse = false" "switcher_debounce_ms = 0"
sleep 0.3
zoom() { ctl monitors | awk '$1 == "zoom" { print $2 }'; }
client window 2 28 > "$T/zoom.out" 2>&1 &
CC=$!
if wait_for "$T/zoom.out" "2 windows open"; then
	sleep 0.4
	set -- $(ctl windows | awk 'NR > 1 { print ($1 == "*") ? $2 : $1 }' | sort -n)
	A=$1 B=$2
	f=$(focus_id)
	read z0x z0y zw zh <<< "$(cgeo "$f")"
	ctl dispatch zoom out > /dev/null; sleep 0.4
	read z1x z1y _ _ <<< "$(cgeo "$f")"
	[ "$(zoom)" = 0.8 ] && [ "$z1x,$z1y" = "$z0x,$z0y" ] && ok "zoom: zoom out steps back about the middle ($(zoom))" \
		|| bad "zoom: zoom out steps back about the middle (zoom '$(zoom)', $z0x,$z0y -> $z1x,$z1y)"
	ctl dispatch zoom out > /dev/null; ctl dispatch zoom out > /dev/null; sleep 0.5
	[ "$(zoom)" = 0.512 ] && ok "zoom: quick presses add up ($(zoom))" \
		|| bad "zoom: quick presses add up ($(zoom))"
	# zoomed out, the wheel zooms about the pointer: the plane slides toward it
	client click down 40 600; sleep 0.5
	read z2x z2y _ _ <<< "$(cgeo "$f")"
	zz=$(zoom)
	awk -v z="$zz" 'BEGIN { exit !(z > 0.3 && z < 0.5) }' && [ "$z2x" -lt "$z0x" ] && [ "$z2y" -gt "$z0y" ] \
		&& ok "zoom: zoomed out, the wheel zooms about the pointer ($zz, $z0x,$z0y -> $z2x,$z2y)" \
		|| bad "zoom: zoomed out, the wheel zooms about the pointer ($zz, $z0x,$z0y -> $z2x,$z2y)"
	ctl dispatch zoom reset > /dev/null; sleep 0.5
	[ -z "$(zoom)" ] && ok "zoom: zoom reset comes back to 1" || bad "zoom: zoom reset comes back to 1 ($(zoom))"
	# a drag on the empty plane, zoomed out, moves the plane (both windows) by the drag over the zoom
	ctl dispatch pan center > /dev/null; sleep 0.6         # a camera left from 4g2: the windows in view
	read a0x a0y _ _ <<< "$(cgeo "$A")"
	read b0x _ _ _ <<< "$(cgeo "$B")"
	ctl dispatch zoom out > /dev/null; ctl dispatch zoom out > /dev/null; sleep 0.5
	client click left 60 650 160 650; sleep 0.4
	read a1x a1y _ _ <<< "$(cgeo "$A")"
	read b1x _ _ _ <<< "$(cgeo "$B")"
	d=$((a1x - a0x))
	[ "$d" -ge 140 ] && [ "$d" -le 170 ] && [ $((b1x - b0x)) = "$d" ] && [ "$a1y" = "$a0y" ] \
		&& ok "zoom: a drag on the empty plane moves it, scaled ($d)" \
		|| bad "zoom: a drag on the empty plane moves it, scaled ($d, B $((b1x - b0x)), $a0y -> $a1y)"
	# a drag on a window, zoomed out, carries only that window
	read b1x b1y _ _ <<< "$(cgeo "$B")"
	zc=$(zoom)
	read sx sy <<< "$(awk -v z="$zc" -v x=$((b1x + 60)) -v y=$((b1y + 60)) 'BEGIN { printf "%d %d", 640 + (x - 640) * z, 360 + (y - 360) * z }')"
	client click left "$sx" "$sy" $((sx + 64)) "$sy"; sleep 0.4
	read a2x _ _ _ <<< "$(cgeo "$A")"
	read b2x _ _ _ <<< "$(cgeo "$B")"
	db=$((b2x - b1x))
	[ "$a2x" = "$a1x" ] && [ "$db" -ge 90 ] && [ "$db" -le 110 ] && [ "$(focus_id)" = "$B" ] \
		&& ok "zoom: a drag on a window carries only it ($db)" \
		|| bad "zoom: a drag on a window carries only it (A $a1x -> $a2x, B +$db, focus $(focus_id))"
	# a click on a window comes back in to it, focused, all on screen: A's corner, clear of B
	ctl dispatch zoom out > /dev/null; sleep 0.5
	read a3x a3y aw ah <<< "$(cgeo "$A")"
	zc=$(zoom)
	read sx sy <<< "$(awk -v z="$zc" -v x="$a3x" -v y="$a3y" 'BEGIN { printf "%d %d", 640 + (x - 640) * z + 6, 360 + (y - 360) * z + 6 }')"
	client click left "$sx" "$sy"; sleep 0.6
	read q2x q2y q2w q2h <<< "$(cgeo "$A")"
	[ "$(focus_id)" = "$A" ] && [ -z "$(zoom)" ] && [ "$q2x" -ge 0 ] && [ "$q2y" -ge 0 ] && [ $((q2x + q2w)) -le 1280 ] && [ $((q2y + q2h)) -le 720 ] \
		&& ok "zoom: a click on a window comes back in to it" \
		|| bad "zoom: a click on a window comes back in to it (focus $(focus_id) want $A, zoom '$(zoom)', $q2x,$q2y ${q2w}x$q2h)"
	# zoom toggle: everything in view, then back
	ctl dispatch zoom toggle > /dev/null; sleep 0.5
	zt=$(zoom)
	ctl dispatch zoom toggle > /dev/null; sleep 0.5
	awk -v z="$zt" 'BEGIN { exit !(z > 0 && z <= 0.6) }' && [ -z "$(zoom)" ] && ok "zoom: toggle shows it all and comes back ($zt)" \
		|| bad "zoom: toggle shows it all and comes back ('$zt', then '$(zoom)')"
	# zoom_popup: the level shows at the bottom middle while it changes, and goes
	if command -v grim > /dev/null; then
		strip() { env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "490,600 300x110" -t ppm - 2>/dev/null | md5sum | cut -c1-12; }
		ctl dispatch zoom out > /dev/null; sleep 2         # zoomed out, no pill: the dots gone too
		p0=$(strip)
		ctl dispatch zoom out > /dev/null; sleep 0.35
		p1=$(strip)
		sleep 1.8
		p2=$(strip)
		[ "$p1" != "$p0" ] && [ "$p2" = "$p0" ] && ok "zoom_popup: the level pops up and fades out" \
			|| bad "zoom_popup: the level pops up and fades out ($p0 / $p1 / $p2)"
		ctl dispatch zoom reset > /dev/null; sleep 0.4
	else
		echo "skip  zoom_popup (no grim)"
	fi
	# a workspace switch or the map drop the zoom at once
	ctl dispatch zoom out > /dev/null; sleep 0.4
	ctl dispatch workspace 2 > /dev/null; sleep 0.3
	ctl dispatch workspace 1 > /dev/null; sleep 0.4
	[ -z "$(zoom)" ] && [ "$(ctl windows | grep -c floating)" = 2 ] && [ -n "$(focus_id)" ] && ok "zoom: a workspace switch drops it" \
		|| bad "zoom: a workspace switch drops it ($(zoom), focus '$(focus_id)')"
	ctl dispatch zoom out > /dev/null; sleep 0.4
	ctl dispatch overview > /dev/null; sleep 0.8
	zm=$(zoom)
	ctl dispatch overview > /dev/null; sleep 0.8
	[ -z "$zm" ] && ok "zoom: mod+o opens the map from the plane at 1" || bad "zoom: mod+o opens the map from the plane at 1 ($zm)"
	# right click, zoomed out, comes back in there
	ctl dispatch zoom out > /dev/null; sleep 0.4
	client click right 40 600; sleep 0.5
	[ -z "$(zoom)" ] && ok "zoom: a right click comes back in" || bad "zoom: a right click comes back in ($(zoom))"
	# mod+ctrl (the default pan, drag and wheel binds): a drag that starts on a window moves
	# the view, the window keeps its place on the plane; the wheel zooms
	if command -v wtype > /dev/null; then
		keys() { env -i PATH="$PATH" XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			wtype -M logo -M ctrl -s "$1" -m ctrl -m logo; }
		ctl dispatch pan center > /dev/null; sleep 0.6
		read a0x a0y _ _ <<< "$(cgeo "$A")"
		read b0x b0y _ _ <<< "$(cgeo "$B")"
		keys 1500 & KP=$!
		sleep 0.4
		client click left $((b0x + 100)) $((b0y + 100)) $((b0x + 300)) $((b0y + 150)); sleep 0.3
		wait "$KP"; sleep 1.2
		read a1x a1y _ _ <<< "$(cgeo "$A")"
		read b1x b1y _ _ <<< "$(cgeo "$B")"
		[ $((b1x - b0x)) -ge 150 ] && [ $((b1x - b0x)) = $((a1x - a0x)) ] && [ $((b1y - b0y)) = $((a1y - a0y)) ] \
			&& ok "pan, drag: mod+ctrl drag on a window moves the view, not the window ($((b1x - b0x)),$((b1y - b0y)))" \
			|| bad "pan, drag: mod+ctrl drag on a window moves the view, not the window (A +$((a1x - a0x)),$((a1y - a0y)) B +$((b1x - b0x)),$((b1y - b0y)))"
		keys 1000 & KP=$!
		sleep 0.4
		client click down $((b1x + 50)) $((b1y + 50)); sleep 0.5
		wait "$KP"
		zw=$(zoom)
		awk -v z="$zw" 'BEGIN { exit !(z > 0.8 && z < 0.95) }' && ok "zoom: mod+ctrl and the wheel zoom ($zw)" \
			|| bad "zoom: mod+ctrl and the wheel zoom ('$zw')"
		ctl dispatch zoom reset > /dev/null; sleep 0.4
	else
		echo "skip  pan, drag and mod+ctrl wheel (no wtype)"
	fi
	alive
fi
pkill -P "$CC" 2> /dev/null; kill "$CC" 2> /dev/null; wait "$CC" 2> /dev/null
sleep 0.5

# 4g3. sweep_new: a new window waits, told nothing, until a box is drawn for it
config "layout = canvas" "sweep_new = canvas" "rule = app_id:aro-test no_border no_header"
sleep 0.3
client window 1 3 patient > "$T/hold.out" 2>&1 &
CH=$!
sleep 0.8
grep -q "first buffer" "$T/hold.out" && bad "sweep_new: the window waits for a box" \
	|| ok "sweep_new: the window waits for a box"
client click left 300 200 800 600
if wait_for "$T/hold.out" "1 windows open"; then
	grep -q "first buffer 500x400" "$T/hold.out" && ok "sweep_new: it draws first at the box's size" \
		|| bad "sweep_new: it draws first at the box's size: $(tr '\n' ' ' < "$T/hold.out")"
	sleep 0.3
	ctl -j windows | grep -q '"x":300,"y":200,"width":500,"height":400' \
		&& ok "sweep_new: it opens where the box was" || bad "sweep_new: it opens where the box was: $(wbox)"
else
	bad "sweep_new: drawing the box opens the window"
fi
wait "$CH"
client window 1 1 patient > "$T/hold2.out" 2>&1 &
CH=$!
sleep 0.6
client click right 640 400
wait_for "$T/hold2.out" "1 windows open" && ok "sweep_new: another button lets it open as usual" \
	|| bad "sweep_new: another button lets it open as usual"
wait "$CH"
# a small window swept over a big one opens on top, focused, and stays there when the
# pointer (left on the box's far corner, just outside it) moves over the big one
config "layout = canvas" "sweep_new = always" "focus_follows_mouse = true"
sleep 0.3
client window 1 12 sub > "$T/big.out" 2>&1 &
CB=$!
sleep 0.6
client click left 100 100 1180 650
if wait_for "$T/big.out" "1 windows open"; then
	sleep 0.4
	client window 1 6 patient > "$T/small.out" 2>&1 &
	CH=$!
	sleep 0.6
	client click left 450 250 750 450
	if wait_for "$T/small.out" "1 windows open"; then
		sleep 0.5
		client click down 750 450; sleep 0.2      # a motion there, as any hand makes
		client click down 760 460; sleep 0.4
		small=$(ctl -j windows | grep -o '"id":[0-9]*,[^}]*"width":300,"height":200' | grep -o '^"id":[0-9]*' | cut -d: -f2)
		if command -v grim > /dev/null; then
			px=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
				grim -g "600,350 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')
		else
			px=203040
		fi
		[ -n "$small" ] && [ "$(focus_id)" = "$small" ] && [ "$px" = 203040 ] \
			&& ok "sweep_new: a window swept over a bigger one stays on top, focused" \
			|| bad "sweep_new: a window swept over a bigger one stays on top, focused (focus $(focus_id), small '$small', pixel $px)"
	else
		bad "sweep_new: the small window over the big one opens"
	fi
	wait "$CH"
fi
wait "$CB"
config "layout = canvas" "sweep_new = canvas" "rule = app_id:aro-test no_sweep"
sleep 0.3
client window 1 1 > "$T/hold3.out" 2>&1 &
CH=$!
wait_for "$T/hold3.out" "1 windows open" && ok "sweep_new: rule no_sweep opens at once" \
	|| bad "sweep_new: rule no_sweep opens at once"
wait "$CH"
config "sweep_new = canvas"
sleep 0.3
client window 1 1 > "$T/hold4.out" 2>&1 &
CH=$!
wait_for "$T/hold4.out" "1 windows open" && ok "sweep_new = canvas: tiling workspaces open at once" \
	|| bad "sweep_new = canvas: tiling workspaces open at once"
wait "$CH"
alive
config
sleep 0.3

# 4g4. desktop+ mouse binds: only a click on the empty desktop runs them
config "bind = desktop+mouse_right, spawn, touch $T/desk"
sleep 0.3
rm -f "$T/desk"
client click right 640 360
sleep 0.4
[ -f "$T/desk" ] && ok "desktop+: a click on the empty desktop runs it" || bad "desktop+: a click on the empty desktop runs it"
rm -f "$T/desk"
client window 1 3 > "$T/desk.out" 2>&1 &
CD=$!
if wait_for "$T/desk.out" "1 windows open"; then
	client click right 640 360
	sleep 0.4
	[ ! -f "$T/desk" ] && ok "desktop+: a click on a window goes to the window" || bad "desktop+: a click on a window goes to the window"
fi
wait "$CD"
printf '%s\n' "bind = desktop+q, close" > "$T/bad.conf"
"$ARO" -c "$T/bad.conf" > /dev/null 2>&1 && bad "desktop+: refused with a key" || ok "desktop+: refused with a key"
config
sleep 0.3

# 4j. an app's icon is drawn in its header, left of the title
client window 1 3 icon > "$T/icon.out" 2>&1 &
CI=$!
if wait_for "$T/icon.out" "1 windows open"; then
	if command -v grim > /dev/null; then
		sleep 0.5
		# the frame's corner, then border 2, text padding 10, half the 16 px icon; half the 26 px header
		read -r FX FY <<< "$(ctl windows | awk 'NR == 2 { g = ($1 == "*") ? $6 : $5; sub(/^[0-9]+x[0-9]+/, "", g); split(g, a, "+"); print a[2], a[3] }')"
		px=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$((FX + 20)),$((FY + 15)) 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')
		[ "$px" = "ff0000" ] && ok "app icon drawn in the header" || bad "app icon drawn in the header: pixel is '$px'"
	else
		echo "skip  app icon drawn in the header (no grim)"
	fi
else
	bad "icon window did not open: $(cat "$T/icon.out")"
fi
wait "$CI"

# 4i. aroctl subscribe: a line per change, and a subscriber that vanishes costs aro nothing
ctl subscribe > "$T/sub.txt" 2>&1 &
SUB=$!
ctl -j subscribe > "$T/sub.json" 2>&1 &
SUBJ=$!
ctl subscribe > /dev/null 2>&1 &
GONE=$!
sleep 0.3
kill "$GONE" 2> /dev/null
client window 1 2 > "$T/subwin.out" 2>&1 &
CS=$!
if wait_for "$T/subwin.out" "1 windows open"; then
	ctl dispatch layout monocle > /dev/null
	ctl dispatch workspace 2 > /dev/null
	ctl dispatch workspace 1 > /dev/null
	ctl dispatch layout manual > /dev/null
fi
wait "$CS"
sleep 0.3
alive
for ev in "^open [0-9]* aro-test" "^focus [0-9]* aro-test" "^layout [^ ]* 1 monocle" "^workspace [^ ]* 2" "^close [0-9]*" "^focus -"; do
	grep -q "$ev" "$T/sub.txt" && ok "subscribe: $ev" || bad "subscribe: $ev (got: $(tr '\n' '|' < "$T/sub.txt"))"
done
! grep -qv '^{"event":"[a-z]*".*}$' "$T/sub.json" && grep -q '"event":"open","id":[0-9]*,"app_id":"aro-test"' "$T/sub.json" \
	&& ok "subscribe: JSON lines" || bad "subscribe: JSON lines"
kill "$SUB" "$SUBJ" 2> /dev/null
wait "$SUB" "$SUBJ" 2> /dev/null

# 4i2. a drag is announced with the keys held during it: apps hear no keys mid-drag
ctl subscribe > "$T/drag-sub.txt" 2>&1 &
SUB=$!
ctl -j subscribe > "$T/drag-sub.json" 2>&1 &
SUBJ=$!
sleep 0.3
client dnd > "$T/dnd.out" 2>&1
client dnd text/plain > "$T/dnd-text.out" 2>&1
sleep 0.3
kill "$SUB" "$SUBJ" 2> /dev/null
wait "$SUB" "$SUBJ" 2> /dev/null
alive
grep -q '^dropped' "$T/dnd.out" || bad "drag: the client got to the drop: $(cat "$T/dnd.out")"
# the lines, in order, for the file drag; then the text drag says files 0
grep '^drag ' "$T/drag-sub.txt" | head -n 4 | awk '{ print $2, $3, $6 }' | tr '\n' '|' > "$T/drag-seq"
[ "$(cat "$T/drag-seq")" = "start 1 -|mods 1 shift|mods 1 alt+shift|mods 1 -|" ] \
	&& ok "subscribe: drag start, the keys held during it" \
	|| bad "subscribe: drag start, the keys held during it (got: $(cat "$T/drag-seq"))"
[ "$(grep -c '^drag end' "$T/drag-sub.txt")" -eq 2 ] && grep -q '^drag start 0 ' "$T/drag-sub.txt" \
	&& ok "subscribe: drag end, and a drag without files says so" \
	|| bad "subscribe: drag end, and a drag without files says so (got: $(tr '\n' '|' < "$T/drag-sub.txt"))"
grep -q '^{"event":"drag","change":"mods","files":1,"x":[0-9]*,"y":[0-9]*,"mods":"shift"}$' "$T/drag-sub.json" \
	&& ok "subscribe: drag as JSON" || bad "subscribe: drag as JSON (got: $(grep drag "$T/drag-sub.json" | tr '\n' '|'))"

# 4h. aroctl wallpaper: a file, relative to aroctl, kept over a reload until the config's line changes
printf 'x' > "$T/wp.png"
[ "$(ctl wallpaper)" = none ] && ok "wallpaper: shows the config's" || bad "wallpaper: shows the config's"
w=$(cd "$T" && ctl wallpaper wp.png)
[ "$w" = "$(realpath "$T/wp.png")" ] && ok "wallpaper: a relative file is set" || bad "wallpaper: a relative file is set ($w)"
ctl reload > /dev/null
[ "$(ctl wallpaper)" = "$w" ] && ok "wallpaper: a reload keeps it" || bad "wallpaper: a reload keeps it"
config "wallpaper = auto"
sleep 0.3
[ "$(ctl wallpaper)" = auto ] && ok "wallpaper: a changed config line wins" || bad "wallpaper: a changed config line wins"
ctl wallpaper "$T/missing.png" > /dev/null 2>&1 && bad "wallpaper: a missing file is refused" \
	|| ok "wallpaper: a missing file is refused"
config
sleep 0.3
alive

# 4f. a bound mouse button runs its action: the back button goes to workspace 3
config "bind = mouse_back, workspace, 3" "bind = mod+Return, spawn, foot"
sleep 0.3
client click back
sleep 0.3
[ "$(ctl workspaces | awk '$NF == "focused" { print $2 }')" = 3 ] && ok "mouse_back binding switches workspace" \
	|| bad "mouse_back binding switches workspace"
client click forward
sleep 0.2
[ "$(ctl workspaces | awk '$NF == "focused" { print $2 }')" = 3 ] && ok "an unbound button does nothing" \
	|| bad "an unbound button does nothing"
ctl dispatch workspace 1 > /dev/null
config
sleep 0.3
alive

# 4c. a fullscreen game asking to tear, with tearing allowed: the frame path must hold
config "allow_tearing = true"
sleep 0.3
client window 1 2 tear > "$T/tear.out" 2>&1 &
CT=$!
if wait_for "$T/tear.out" "1 windows open"; then
	sleep 0.3
	ctl windows | grep -q "fullscreen.*aro-test" && ok "tearing game goes fullscreen" \
		|| bad "tearing game goes fullscreen"
fi
wait "$CT" && ok "frames keep coming with tearing allowed" || bad "frames keep coming with tearing allowed"
config
sleep 0.3
alive

# 4b. an app that takes the shortcuts gets them while focused, and only then
focused_ws() { ctl workspaces | awk '$NF == "focused" { print $2 }'; }
if command -v wtype > /dev/null; then
	kb() { env -i PATH="$PATH" XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 wtype "$@"; }
	kb -s 7000 -k Shift_L &
	KB=$!
	sleep 0.5
	client inhibit 6 > "$T/inh.out" 2>&1 &
	CI=$!
	if wait_for "$T/inh.out" "^active"; then
		ok "shortcut inhibitor active while focused"
		kb -M logo -k 2 -m logo; sleep 0.3
		[ "$(focused_ws)" = 1 ] && ok "super+2 went to the app" || bad "super+2 went to the app"
		ctl dispatch workspace 2 > /dev/null; sleep 0.3
		tail -n 1 "$T/inh.out" | grep -q "^inactive" && ok "inhibitor dropped when focus leaves" \
			|| bad "inhibitor dropped when focus leaves"
		kb -M logo -k 1 -m logo; sleep 0.3
		[ "$(focused_ws)" = 1 ] && ok "super+1 works again" || bad "super+1 works again"
	else
		bad "shortcut inhibitor active while focused"
	fi
	wait "$CI" || bad "inhibit client exited with an error"
	kill "$KB" 2> /dev/null
	wait "$KB" 2> /dev/null
	alive
else
	echo "skip  shortcut inhibiting (no wtype)"
fi

fi

if [ "$MODE" = multi ]; then

# 4c2. a monitor rule opens the window on that screen
for m in HEADLESS-1 HEADLESS-2; do
	config "rule = app_id:aro-test monitor $m"
	sleep 0.3
	client window 1 2 > "$T/mon.out" 2>&1 &
	CO=$!
	if wait_for "$T/mon.out" "1 windows open"; then
		ctl -j windows | grep -q "\"output\":\"$m\"" && ok "rule: monitor $m" \
			|| bad "rule: monitor $m: $(ctl -j windows | grep -o '"output":"[^"]*"')"
	fi
	wait "$CO"
done
config
alive

# 4d. a workspace moves to the next monitor with its windows, and back
client window 2 4 > "$T/mv.out" 2>&1 &
CV=$!
if wait_for "$T/mv.out" "2 windows open"; then
	on() { ctl -j windows | grep -o '"output":"[^"]*"' | sort -u | tr -d '\n'; }
	start=$(on)
	moved=
	for dir in right left; do
		ctl dispatch move_workspace $dir > /dev/null
		sleep 0.3
		[ "$(on)" != "$start" ] && { moved=$dir; break; }
	done
	if [ -n "$moved" ]; then
		[ "$(ctl -j windows | grep -o '"output":"[^"]*"' | sort -u | wc -l)" -eq 1 ] \
			&& ok "workspace moves to the other monitor with both windows" \
			|| bad "workspace moves to the other monitor with both windows"
		back=left; [ "$moved" = left ] && back=right
		ctl dispatch move_workspace $back > /dev/null
		sleep 0.3
		[ "$(on)" = "$start" ] && ok "and moves back" || bad "and moves back"
	else
		bad "workspace moves to the other monitor"
	fi
fi
wait "$CV"
alive

# 4d2. a window dragged onto an empty monitor stays there
config "rule = app_id:aro-test monitor HEADLESS-1" "focus_follows_mouse = false"
sleep 0.3
client window 2 4 > "$T/drag.out" 2>&1 &
CD=$!
if wait_for "$T/drag.out" "2 windows open"; then
	# the pointer spans both monitors, 2560 wide, in click's 1280 units
	read -r x y w < <(ctl windows | awk 'NR == 2 { i = ($1 == "*") ? 2 : 1; split($(i + 4), a, "[x+]"); print a[3], a[4], a[1] }')
	ox=$(ctl -j monitors | tr '}' '\n' | grep '"name":"HEADLESS-1"' | grep -oE '"x":-?[0-9]+' | cut -d: -f2)
	other=$(( ox == 0 ? 1280 : 0 ))
	client click left $(( (x + w / 2) / 2 )) $((y + 12)) $(( (other + 640) / 2 )) 360
	sleep 0.5
	[ "$(ctl -j windows | grep -o '"output":"[^"]*"' | sort -u | wc -l)" -eq 2 ] \
		&& ok "drag: a window dropped on an empty monitor stays there" \
		|| bad "drag: a window dropped on an empty monitor stays there: $(ctl windows)"
fi
wait "$CD"
config
alive

# 4d3. the pointer crossing to the other monitor is announced, for bars that follow it
config "focus_follows_mouse = true"
sleep 0.3
ctl subscribe > "$T/mfocus.out" 2>&1 &
CS=$!
sleep 0.3
client click up 320 360 > /dev/null 2>&1
sleep 0.3
client click up 960 360 > /dev/null 2>&1
sleep 0.3
kill "$CS" 2>/dev/null; wait "$CS" 2>/dev/null
[ "$(grep -c '^monitor focus HEADLESS' "$T/mfocus.out")" -ge 1 ] \
	&& ok "subscribe: monitor focus follows the pointer" \
	|| bad "subscribe: monitor focus follows the pointer: $(tr '\n' '|' < "$T/mfocus.out")"
config
alive

# 4d4. a focused fullscreen game keeps the pointer on its monitor (games under Wine don't confine it)
for confine in true false; do
	config "focus_follows_mouse = true" "fullscreen_confine = $confine" "rule = app_id:aro-test monitor HEADLESS-1"
	sleep 0.3
	client window 1 3 tear > "$T/fsc.out" 2>&1 &
	CF=$!
	if wait_for "$T/fsc.out" "1 windows open"; then
		sleep 0.3
		ox=$(ctl -j monitors | tr '}' '\n' | grep '"name":"HEADLESS-1"' | grep -oE '"x":-?[0-9]+' | cut -d: -f2)
		here=$(( ox == 0 ? 320 : 960 )) there=$(( ox == 0 ? 960 : 320 ))
		client click up $here 360 > /dev/null 2>&1
		sleep 0.2
		client click up $there 360 > /dev/null 2>&1
		sleep 0.3
		f=$(ctl -j monitors | tr '}' '\n' | grep '"focused":true' | grep -o '"name":"[^"]*"' | cut -d'"' -f4)
		if [ $confine = true ]; then
			[ "$f" = HEADLESS-1 ] && ok "fullscreen_confine: the pointer stays with the game" \
				|| bad "fullscreen_confine: the pointer stays with the game (focus went to $f)"
		else
			[ "$f" != HEADLESS-1 ] && ok "fullscreen_confine = false: the pointer may leave" \
				|| bad "fullscreen_confine = false: the pointer may leave"
		fi
	fi
	wait "$CF"
done
config
alive

# 5b. a scroll strip on one monitor draws nothing on the monitor next to it
config "layout = scroll"
sleep 0.3
client window 4 5 > "$T/clip.out" 2>&1 &
CC=$!
if wait_for "$T/clip.out" "4 windows open"; then
	sleep 0.4
	mon=$(ctl -j windows | grep -o '"output":"[^"]*"' | head -n 1 | cut -d'"' -f4)
	ox=$(ctl -j monitors | tr '}' '\n' | grep "\"name\":\"$mon\"" | grep -oE '"x":-?[0-9]+' | cut -d: -f2)
	other=$(( ox == 0 ? 1280 : 0 ))
	if command -v grim > /dev/null; then
		px=$(env -i XDG_RUNTIME_DIR="$T/run" WAYLAND_DISPLAY=wayland-0 \
			grim -g "$((other + 640)),360 1x1" -t ppm - 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')
		[ "$px" != "203040" ] && ok "scroll strip stays on its own monitor ($px next door)" \
			|| bad "scroll strip drew on the other monitor"
	else
		echo "skip  scroll clipping (no grim)"
	fi
fi
wait "$CC"
config
sleep 0.3
alive


fi

if [ "$MODE" = main ]; then

# 4z. the wallpaper picker: aropaper makes its thumbnails, a reload rebuilds it
if [ -x "$(dirname "$ARO")/aropaper" ]; then
	art="$(dirname "$0")/../data/wallpaper"
	mkdir -p "$T/walls/more"
	cp "$art/aro-wallpaper-1920x1080.png" "$T/walls/one.png"
	cp "$art/aro-wallpaper-dwindle-1920x1080.png" "$T/walls/more/two.png"
	config "wallpaper_dir = $T/walls"
	sleep 0.3
	ctl dispatch wallpapers > /dev/null
	thumbs() { ls "$T/.cache/aro/thumbnails" 2>/dev/null | grep -c '\.png$'; }
	for _ in $(seq 100); do [ "$(thumbs)" -ge 2 ] && break; sleep 0.1; done
	[ "$(thumbs)" -eq 2 ] && ok "the wallpaper picker makes thumbnails" \
		|| bad "the wallpaper picker makes thumbnails: $(thumbs) of 2"
	config "wallpaper_dir = $T/walls" "font = Sans 11"
	sleep 0.3
	alive
	ok "the wallpaper picker survives a reload while open"
	ctl dispatch wallpapers > /dev/null
	ctl dispatch wallpapers > /dev/null
	ctl dispatch wallpapers > /dev/null
	sleep 0.5
	alive
	ok "the wallpaper picker opens again while it fades out"
	config
	sleep 0.3
else
	echo "skip  wallpaper picker (no aropaper)"
fi

# 5. saving the config while running: the reload freed strings still in use
before=$(grep -c "config reloaded" "$T/aro.log")
for c in "bar = false" "bar = true" "font = Monospace 11" "bar = auto" \
	"cursor_theme = 'No Such Theme'" "font_small = \"Sans 8\"" "layout = monocle" \
	"this line is wrong" "bar = false" "layout = dwindle"; do
	config "$c"
	sleep 0.3
	alive
done
after=$(grep -c "config reloaded" "$T/aro.log")
[ $((after - before)) -ge 10 ] && ok "ten live config reloads" \
	|| bad "ten live config reloads: only $((after - before)) happened"

fi

# 6. a clean shutdown, which runs every teardown step
ctl dispatch quit > /dev/null
for _ in $(seq 50); do
	kill -0 "$PID" 2>/dev/null || break
	sleep 0.1
done
if kill -0 "$PID" 2>/dev/null; then
	bad "aro quits when asked"
else
	wait "$PID"
	code=$?
	PID=
	[ "$code" -eq 0 ] && ok "aro quits cleanly" || bad "aro quits cleanly: exit code $code"
fi

if grep -qE "AddressSanitizer|runtime error|Assertion .* failed" "$T/aro.err"; then
	bad "no sanitizer or assertion reports"
	grep -E -A 15 "AddressSanitizer|runtime error|Assertion .* failed" "$T/aro.err" | head -n 40
else
	ok "no sanitizer or assertion reports"
fi

exit "$FAILED"
