<p align="center">
  <img src="docs/aro-banner.svg" alt="aro" width="100%">
</p>

<p align="center">
  A simple tiling window manager for Wayland, built on wlroots.<br>
  Minimal, flat, one accent colour, spring-animated.
</p>

<p align="center">
  <a href="https://github.com/simeulinuxkaliaiwr/aro/actions/workflows/build.yml"><img alt="build" src="https://img.shields.io/github/actions/workflow/status/simeulinuxkaliaiwr/aro/build.yml?branch=main&label=build&labelColor=12161d"></a>
  <a href="LICENSE"><img alt="license: MIT" src="https://img.shields.io/badge/license-MIT-222a35?labelColor=12161d"></a>
  <img alt="wlroots 0.20" src="https://img.shields.io/badge/wlroots-0.20-222a35?labelColor=12161d">
  <img alt="written in C" src="https://img.shields.io/badge/written_in-C-222a35?labelColor=12161d">
</p>

<p align="center">
  <a href="https://aur.archlinux.org/packages/aro-git"><img alt="Arch: AUR" src="https://img.shields.io/badge/Arch-AUR-222a35?logo=archlinux&labelColor=12161d&logoColor=e6a54b"></a>
  <a href="https://github.com/simeulinuxkaliaiwr/aro-overlay"><img alt="Gentoo: aro-overlay" src="https://img.shields.io/badge/Gentoo-aro--overlay-222a35?logo=gentoo&labelColor=12161d&logoColor=e6a54b"></a>
  <a href="https://copr.fedorainfracloud.org/coprs/simeulinuxkaliaiwr/aro/"><img alt="Fedora: COPR" src="https://img.shields.io/badge/Fedora-COPR-222a35?logo=fedora&labelColor=12161d&logoColor=e6a54b"></a>
  <a href="#installing"><img alt="NixOS: flake" src="https://img.shields.io/badge/NixOS-flake-222a35?logo=nixos&labelColor=12161d&logoColor=e6a54b"></a>
</p>

*aro* is Portuguese for the rim of a pair of glasses.

## What it does

- **Tiling, split on demand.** New windows open beside the focused one, or
  wherever `mod+v` / `mod+s` said; `dwindle` splits along the longer axis
  instead, so the layout spirals on its own, `monocle` shows one
  window at a time without losing the splits underneath, and `scroll`
  puts windows in columns on a strip the screen slides along.
- **Or no tiling at all.** `canvas` floats every window on an endless
  plane, the screen a camera over it: drag the empty desktop (or anywhere
  with mod+shift), scroll or swipe to look around, and a flick keeps
  gliding. Carry a window to the screen's edge and the plane follows. Focus a window off
  screen and the camera flies to it; switch back to a tiling layout and
  the windows tile again. `mod+o` there is a map of the plane: live cards
  joined by soft lines; drag or scroll it like the canvas, click to go anywhere.
  The camera zooms too: `mod+ctrl+minus` / `mod+ctrl+equal` step back and
  in, `mod+z` stands back far enough to see every window, mod+wheel,
  mod+ctrl+wheel or a pinch zoom about the pointer, and mod+ctrl+drag
  moves the view from anywhere, over windows too (`pan, drag` on any
  mouse button, `zoom` on `wheel_up` / `wheel_down`). Zoomed out, windows stay live (the
  focused one keeps the keyboard); click one to come back in to it, drag
  one to move it, drag the empty plane to look around. A small pill shows
  the level while it changes (`zoom_popup = false` hides it).
- **Draw where a window opens.** `mod+shift+Return` turns the cursor into a
  crosshair; drag a box and foot opens in it, floating. The box is drawn
  before the window exists, so the very first size the app is told is the
  box's — it never shows up at its own size and jumps. `sweep` without a
  command leaves the box for whatever opens next, from a launcher or a
  terminal. With `sweep_new = canvas` (or `always`) every new window waits
  for its box, told nothing until you draw one.
- **Spatial focus.** `mod+hjkl` moves to the window that is actually up,
  left or right on screen, not to the next one in a tree, and across
  monitors by the same rule.
- **Drag to rearrange.** Pull a tiled window loose and a preview shows the
  slot it would drop into. Drag a border to move the boundary two windows
  share — both sides follow the cursor at once.
- **Tabs.** Several windows can share one tile, one showing at a time,
  their titles as tabs in its header: `mod+alt+hjkl`, or drag a window by
  its title onto another's.
- **One workspace set per monitor**, sway-style, created as you use them.
  A VT switch, or unplugging the only screen, keeps layouts and split
  ratios intact.
- **A window switcher.** `mod+tab` walks every window in recently-used
  order; a quick tap swaps back without the card ever appearing.
- **Live config.** Saving the file applies immediately; a line that does
  not parse says so on screen, with its line number.
- **Scriptable.** `aroctl` lists windows, workspaces and monitors, runs
  any action, and `aroctl subscribe` prints a line for each change, for
  bar modules and scripts.
- **Its own wallpaper**, drawn by `aropaper` at each screen's exact
  resolution, with a picker on `mod+w`, and a status bar (workspaces, title, battery, clock) that
  steps aside on its own when waybar or quickshell starts.
- **Window rules**, monitor configuration, an exit prompt, rounded
  corners and blur behind see-through windows through [SceneFX](https://github.com/wlrfx/scenefx),
  Aero-style glass headers (in the overview too), and opacity for focused and unfocused windows. Layer shell,
  XWayland, session lock, idle inhibit, clipboard, drag and drop,
  screencopy and xdg-decoration all work, and so do drawing tablets and
  touchscreens: apps that take touch get it, and elsewhere a finger is a
  mouse. Apps that send an icon get it in their title bar, and with the
  Vulkan renderer, colour-managed apps and HDR monitors (`hdr = on`) work
  too.

## Installing

On Arch, from the AUR:

```sh
paru -S aro-git   # or: yay -S aro-git
```

It builds the latest commit and pulls in SceneFX itself.

On Gentoo, from [aro-overlay](https://github.com/simeulinuxkaliaiwr/aro-overlay):

```sh
eselect repository add aro git https://github.com/simeulinuxkaliaiwr/aro-overlay.git
emaint sync -r aro
echo "gui-wm/aro **" >> /etc/portage/package.accept_keywords/aro
emerge -av gui-wm/aro
```

Rounded corners need `USE=effects` and SceneFX from GURU; the overlay's
README has the details.

On Fedora 44 and newer, from [COPR](https://copr.fedorainfracloud.org/coprs/simeulinuxkaliaiwr/aro/):

```sh
sudo dnf copr enable simeulinuxkaliaiwr/aro
sudo dnf install aro
```

Rounded corners are included; SceneFX comes from Fedora itself.

On NixOS, from this repository's flake:

```nix
# flake.nix
inputs.aro.url = "github:simeulinuxkaliaiwr/aro";

# configuration.nix, with aro passed in as a module argument
imports = [ aro.nixosModules.default ];
programs.aro.enable = true;
```

That installs aro, lists it in your display manager and sets up the
portals. To just try it: `nix run github:simeulinuxkaliaiwr/aro`.
Elsewhere, build it from source as below.

## Building

Needs **wlroots 0.20**, **SceneFX 0.5**, wayland-protocols, libxkbcommon,
pixman and pangocairo; `aropaper` also needs gdk-pixbuf. On Arch:

```sh
pacman -S --needed base-devel meson ninja wayland wayland-protocols \
    wlroots0.20 libxkbcommon pixman pango cairo gdk-pixbuf2 librsvg
# scenefx is in the AUR: scenefx or scenefx-git
```

`librsvg` is only what lets `aropaper` read SVG. Without it the default
wallpaper falls back to the bundled 4K PNG, and SVG wallpapers of your
own will not load.

Screen sharing and screenshots go through `xdg-desktop-portal-wlr`, and
file pickers through `xdg-desktop-portal-gtk`. aro hands its display to
the portals itself, so installing them is all it takes. Single windows can
be captured too, through `ext-image-capture`, on every build, effects included,
and through Hyprland's toplevel export, which Quickshell's live window
previews use.

```sh
# installing it system-wide
meson setup build --prefix=/usr --buildtype=release
ninja -C build
sudo ninja -C build install

# just building it
meson setup build
ninja -C build
```

Options:

- `-Deffects=false` builds against plain `wlr_scene`: no rounded corners,
  no SceneFX needed.
- `-Dxwayland=disabled` drops X11 support.
- `-Dwallpaper=disabled` skips `aropaper`.
- `-Dcompositor=false` builds only what needs no wlroots: `aro-layout`, the
  layout tree's test harness, and `aropaper`.

## Running

From a TTY:

```sh
aro # if installed, if not: ./build/aro
```

Nested inside another compositor, to try it out:

```sh
aro -m alt -s foot # If not installed, ./build/aro
```

`-m alt` because your main compositor is already using the SUPER key.

### Logs

aro writes its log to `~/.local/state/aro/aro.log` (under
`$XDG_STATE_HOME` if you set it), and the previous session's to
`aro.log.old` — a crash is explained by the log of the session that
crashed, and the next start must not overwrite it. A nested aro writes
`aro-nested.log` instead, so trying a build never pushes your real
session's log aside. Everything also still goes to stderr.

`aroctl log` prints it, so there is no path to remember:

```sh
aroctl log
aroctl log -f
aroctl log --old
aroctl log --path
```

`-f` follows it as it is written, and carries on into the next session
when aro restarts. `--old` is the previous session's log. `--path` only
says where the file is. With aro not running — after a crash, say — there
is nobody to ask, so `aroctl` reads `aro.log` directly and says so.

A different file, or none at all:

```sh
aro -l /tmp/aro.log
aro -l none
```

For a bug report, attach the output of `aroctl log --old` if aro crashed
and you have started it again, and `aroctl log` otherwise.

## Configuration

`~/.config/aro/config`, `key = value`, watched: saving applies it. Copy
[`config.example`](data/config.example) — installed to
`/usr/share/doc/aro/config.example` — and delete what you do not want.

```
mod = super
gaps = 9
accent = 0xe6a54bff
wallpaper = ~/pictures/wallpaper.jpg
cursor_theme = Adwaita
cursor_size = 24
bar = false
monitor eDP-1 {
    scale = auto
    position = auto
}
rule = app_id:mpv  workspace 3
rule = app_id:firefox  title:Picture-in-Picture  float
bind = mod+Return, spawn, foot
```

Every window logs `map: app_id="…" title="…"` and every screen logs
`output: name="…" desc="…"` as they appear, which is how you find what to
write a rule or a monitor block against.

### Wallpaper

aro runs `aropaper` itself, so there is a wallpaper with no config at all.
To change it, run `aropaper ~/pictures/wallpaper.jpg` (or `aroctl wallpaper`
with the same path): aro switches to it and remembers it across sessions.
Any PNG, JPEG or SVG works, covering the screen and cropping the overflow.

Or press `mod+w` for the picker: a strip of your wallpapers, each cut to
the screen's shape, with search as you type. It lists `~/Pictures/Wallpapers`
(or `~/Pictures`) and
aro's own wallpapers; `wallpaper_dir = ~/pictures/walls` lines choose the
folders instead. `aropaper` makes the thumbnails in the background, and
they are cached, so the second time is instant.

The config's `wallpaper` line is only for pinning one in your dotfiles, and
editing it replaces the remembered one. `wallpaper = none` leaves the
background to you — `exec = swaybg -i …`, for instance.

Three more come with aro, in `/usr/share/backgrounds/aro/`: `dwindle`,
the layout aro's dwindle mode builds, as a small mark; `rim`, a focused
frame's border and inner ring, tilted; and `lenses`, the logo's glasses.

```sh
aropaper /usr/share/backgrounds/aro/aro-wallpaper-rim-3840x2160.png
```

Each comes as a PNG at 1920x1080, 2560x1440 and 3840x2160, and as an SVG
if you have librsvg.

`aropaper` is an ordinary layer-shell client, so it also works on any compositor that has layer shell — sway, Hyprland, niri and river among them, though not GNOME. There it simply draws the file for as long as it runs.

### Using another bar

aro's bar hides itself on any screen where another bar is running, so
waybar, quickshell or yambar need no config at all. A bar is recognised by
what it asks for rather than by its name: any layer-shell client that
reserves space along a screen edge counts, which covers bars nobody has
written yet. When the other bar goes, aro's comes back half a second later
— long enough that restarting waybar does not flash it.

`bar = auto` is that behaviour, and the default. `bar = true` keeps aro's
bar beside the other one, which is what you want when the thing reserving
space is a dock or an on-screen keyboard rather than a bar; `bar = false`
never draws it.

aro publishes its workspaces through the standard ext-workspace protocol,
so a bar can show them and switch on click. In waybar, use the
`ext/workspaces` module:

```jsonc
"modules-left": ["ext/workspaces"],
"ext/workspaces": { "format": "{name}", "on-click": "activate" }
```

It lists the same workspaces as aro's own bar: the configured count, plus
the current one and any with windows on it.

### Default bindings

Mod is Super, or Alt with `mod = alt`. The first `bind` line in your config
replaces this table entirely.

| bind | action |
| --- | --- |
| `mod+Return` / `mod+d` | foot / fuzzel |
| `mod+shift+Return` | draw a box, and foot opens in it |
| `mod+v` / `mod+s` | next window opens right / below (one-shot) |
| `mod+hjkl` | move focus |
| `mod+shift+hjkl` | move the window |
| `mod+ctrl+hjkl` | resize |
| `mod+tab` / `mod+shift+tab` | window switcher, recently used order |
| `mod+o` | overview: every workspace, zoomed out |
| `mod+w` | wallpaper picker: arrows browse, type to search, enter applies |
| `mod+t` | cycle this workspace's layout: manual, dwindle, monocle, scroll, canvas |
| `mod+arrows` / `mod+Home` | canvas: pan the camera / back home |
| `mod+ctrl+minus` / `mod+ctrl+equal` / `mod+ctrl+0` | canvas: zoom out / in / back to 1 |
| `mod+z` | canvas: zoom out to see every window, or back |
| `mod+m` | scroll layout: column fills the screen, or goes back |
| `mod+r` | scroll layout: next preset column width |
| `mod+shift+minus` / `mod+minus` | into the scratchpad / show or hide it |
| `mod+alt+hjkl` | into the tile that way as a tab |
| `mod+[` / `mod+]` / `mod+shift+g` | previous / next tab / out of the tabs |
| `mod+space` | toggle floating |
| `mod+f` | toggle fullscreen |
| `mod+1..4` | workspace |
| `mod+shift+1..4` | send window to workspace |
| `mod+q` | close |
| `mod+shift+e` | quit (asks first) |
| `mod+drag` | move; a tiled window tears out of the tree |
| `mod+right-drag` | resize |
| drag a header / a border | move / resize, no modifier |
| `mod+shift+drag` / `mod+ctrl+drag` | canvas: pan from anywhere, over windows too |
| `mod+wheel` / `mod+ctrl+wheel` / pinch | canvas: zoom about the pointer (a pinch over an app is the app's, unless mod is held) |
| `mod+m` / `mod+o` | maximize (a column, or a floating window) / overview, a map on a canvas |

Mouse binds can carry `desktop+`, acting only on a click on the empty
desktop: `bind = desktop+mouse_right, spawn, foot` opens a terminal there,
while windows keep their right clicks.

## Getting help

Questions, ideas and setups you want to show off go in
[Discussions](https://github.com/simeulinuxkaliaiwr/aro/discussions).
Bugs go in [issues](https://github.com/simeulinuxkaliaiwr/aro/issues), with the log
attached: `aroctl log --old` if aro crashed and you have started it
again, `aroctl log` otherwise.

## License

MIT — see [LICENSE](LICENSE).
