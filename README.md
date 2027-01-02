<img src="data/underterm.svg" width="112" align="right" alt="underterm icon">

# underterm

A fast, light terminal for Wayland and X11.

It is built for pictures and video *under* the text: programs like [`yt`](https://github.com/tarilka0gg/ytcli) and [underlay](https://github.com/tarilka0gg/underlay) hand it a frame through shared memory and it shows that frame pixel for pixel, with the text on top.

## What it is

underterm is a small terminal written in C. It draws on the CPU straight into the window's buffers: no GPU needed, no toolkit. A window takes 5 to 6 MB when it is opened, about 10 when it is full of text and 6 to 7 once that is quiet, and a program inside it runs after 2 ms (4 to 5 the first time, before underterm has kept which fonts it was given).

Two programs are built from one source: `underterm`, a native Wayland client (no Xwayland), and `underterm-x11`. Where there is only X11, `underterm` starts the `underterm-x11` next to it. A third, `undertermclient`, asks a running `underterm --server` for a terminal.

What it does:

- **Kitty graphics protocol**, with frames taken from shared memory. A picture made for the window is drawn at its own size, pixel for pixel; larger or smaller ones are scaled as they are drawn. Pictures can sit under the text, which is how `yt` shows video. On Wayland with an Intel GPU a playing video goes to the compositor as it is, without a copy (`UNDERTERM_DIRECT=0` turns that off).
- **Scrollback** of 100,000 lines (set at build time) that scrolls line by line and re-wraps when the window changes size: the last 1,500 or so at once, the older ones when nothing else is to do or you scroll there, so dragging an edge does not wait for them.
- **A scroll bar** at the right edge, there while the view is scrolled back and under the pointer (under X11 only the first). Drag it, or click it and use the arrow keys.
- **Selecting past the edge**: hold the drag above the first row or below the last and the view scrolls on. That goes for programs with a screen of their own too (pagers, editors, chats, coding agents): underterm asks them to scroll, follows what they show and copies all of it, not only what is on the screen. The wheel does the same while the button is held. A double click takes the word, a triple click the line, also in a program that uses the mouse itself. What is selected is copied.
- **Synchronized output**, so full-screen programs redraw without tearing.
- **Search in the scrollback** (Ctrl+Shift+F): type, and the view goes to what is found as you type; Enter goes on to older text, Shift+Enter to newer, Escape ends it. Upper and lower case are one unless you type an upper case letter.
- **Pictures from the clipboard**: Ctrl+V with a picture copied reaches the program inside, so one that takes pictures (`chat`, for one) can fetch it.
- **Prompt marks** (OSC 133): Ctrl+Shift+Up and Ctrl+Shift+Down jump to the prompt before and after.
- **Ligatures**: `->`, `=>`, `!=` and the like as the font joins them (HarfBuzz); only runs with such pairs are shaped, so plain text costs nothing more.
- **Characters put together**: accents that come as characters of their own, emoji made of several (families, skin colours, flags, keys) and the marks of Thai, Hebrew or Arabic share the cell they belong to, and are copied as they came. Lines and blocks are drawn to the pixel, so frames and bars have no gaps.
- **Right-to-left text**: Persian, Arabic and Hebrew are shaped (so the letters join) and shown in reading order, numbers and embedded left-to-right words in their place. The cells stay in the order the program wrote them, so copying and searching still work on that order; the cursor, a selection and a click are on the glyph they are on, inside a right-to-left word too. `bidi = false` turns it off for programs that put right-to-left text in order themselves.
- **Icons of patched fonts** (Nerd Fonts) are whole: one wider than its cell goes on into a blank after it, whatever the colours are, and without room it is made to fit (on Wayland).
- **A cursor that blinks**, if you want, and **a trail** behind one that jumps: see [the cursor](#the-cursor).
- **Your kitty.conf**: `kitty-config = true` takes the fonts, colours, cursor and keys from it, see [from kitty](#from-kitty).
- **Kitty keyboard protocol**, for programs that ask for it (Neovim, Helix, fish, kakoune): Ctrl+I apart from Tab, key releases, all modifiers.
- **Nothing left behind by a program that was killed** or a connection that broke: the mouse, focus and keyboard reports it had asked for stop instead of being typed into the shell (`35;24;7M…`), and with prompt marks its screen is left too. With them it also works behind `ssh`, `script` and the like, where the terminal cannot see which program runs.
- **Clickable links**: Ctrl+click opens an address written in the text or a link a program marked (OSC 8, as `ls --hyperlink` prints); on Wayland, holding Ctrl over one underlines it.
- **A notice when text is copied**, in the bottom right corner for a moment.
- **Drag and drop**: dropped files come in as their paths, quoted for the shell.
- **Input methods** for other scripts: text-input-v3 on Wayland (fcitx5, IBus), XIM on X11.
- **Settings read again when they change**: edit the settings or colour file and the open windows follow.
- **True colour**, 256 colours, bold, faint, italic, underline styles and colours, wide and combining characters, colour emoji (a text-style character such as ❤ followed by U+FE0F is an emoji, two cells wide).
- **Memory for what is there:** on Wayland the window's picture ends below the last row with something on it, and the compositor fills in the background under it. A window that was just opened needs a sixteenth of a full picture. `UNDERTERM_BAND=0` turns that off: for windows the compositor blurs or makes see-through, where the end of the picture shows as a line. It takes some more memory.
- **Quiet when idle:** nothing is drawn and nothing wakes up while the screen does not change; a spare buffer is given back after two seconds (after 20 in the window you type in, if it is larger than 1 MB: the next key does not have to wait for a new one). On Wayland the window's own picture goes too after 20 more, if it is larger than 1 MB. Where the compositor has a copy of its own and gave the buffer back (sway), it is let go. Where the compositor keeps the buffer as well as a copy (niri, on an Intel GPU), it shows the window straight from that memory and the copy goes. The window is drawn whole at the next change, so the first key after such a rest takes 2 to 3 ms longer. Memory goes back to the system too: the decoded form of a picture once it is drawn, pictures out of sight (their files bring them back), a cleared scrollback.
- **A small scrollback:** rows are kept packed, and compressed once the window is quiet, about 1,000 at a time. 100,000 lines of `ls -lR` take 7 MB while they come in and 1.3 MB at rest. They are unpacked as you scroll to them.
- **A held key stops when you let go**: on Wayland each terminal repeats held keys itself, and goes on typing while a busy compositor is late to say that the key is up. underterm asks it first.
- On Wayland: fractional scaling, Braille and block characters drawn by the terminal itself (no gaps in art), Ctrl shortcuts that work on non-Latin keyboard layouts, primary selection and clipboard.

In process lists (`ps`, `btop`) both programs appear under the short name `undtrm`.

It identifies itself as `TERM=underterm-256color` (programs that judge colour support by the name look for that ending; `underterm` is the same description) with its own terminal description (`underterm.info`), and sets `COLORTERM=truecolor` and `TERM_PROGRAM=underterm`.

Show a local picture with `underterm-img photo.jpg` (needs ffmpeg). Programs can send PNGs inline with OSC 1337, too. A picture larger than the window is made to fit in it.

## One server for many windows

On Wayland, `underterm --server` runs without a window of its own and opens a terminal for each `undertermclient` that connects. The terminals live in one process, each with its own screen, scrollback and stack; the client returns their exit status, like `footclient` with `foot --server`.

```sh
underterm --server &                           # or --server=/path/of/socket
undertermclient                                # a shell in a new window
undertermclient -T build -D ~/src -e make
undertermclient -N -e underterm-img photo.jpg  # do not wait for it to close
undertermclient -E -e env                      # the client's environment
```

The default socket is `$XDG_RUNTIME_DIR/underterm-$WAYLAND_DISPLAY.sock`, or `$XDG_RUNTIME_DIR/underterm.sock` without `WAYLAND_DISPLAY`. A number given to `--server=` is taken as an already listening descriptor. `-D` chooses the working directory (by default that of `undertermclient`), `-E` passes the client's environment instead of the server's, `-N` returns at once, and the other arguments go to `underterm` for that window (`-T`, `-o`, `-g`, `-e` or a command). The client exits with the terminal's status, or 220 if it cannot reach the server. `SIGTERM` or `SIGINT` stops the server and removes its socket. It is Wayland only for now.

## Compared with other terminals

What each has, as shipped:

| | underterm | foot | st | kitty | Alacritty | Ghostty |
|---|---|---|---|---|---|---|
| Runs on | Wayland, X11 | Wayland | X11 | Wayland, X11, macOS | Wayland, X11, macOS, Windows | Wayland, X11, macOS |
| Draws with | CPU | CPU | CPU (Xft) | GPU | GPU | GPU |
| Pictures (kitty graphics protocol) | yes, also from shared memory | no (sixel) | no | yes (it is kitty's protocol) | no | yes |
| Video handed to the compositor without a copy | yes, on Wayland with an Intel GPU | no | no | no | no | no |
| Scrollback by default | 100,000 lines | 1,000 lines | none without a patch | 2,000 lines | 10,000 lines | 10 MB |
| Settings | a small file, keys too, read again when it changes | a file, read at start | `config.h` and a rebuild | a file, read again on request | a file, read again when it changes | a file, read again on request |
| Tabs and splits | no | no | no | yes | no | yes |
| Ligatures | yes | no | no | yes | no | yes |
| Kitty keyboard protocol | yes | yes | no | yes | yes | yes |
| Links | Ctrl+click (also OSC 8) | from the keyboard (also OSC 8) | no | yes | yes | yes |

Measured on 2026-12-25, all on one machine. Lower is better; the best of each row is bold, and so is what the spread of the runs does not tell from it:

| | underterm 1.3.3 | foot 1.29.0 | Alacritty 0.17.0 | kitty 0.51.1 | Ghostty 1.3.1 | st 0.9.3 | xterm 414 |
|---|---|---|---|---|---|---|---|
| Key press to changed picture | **4.8 ms** | 5.5 ms | 5.4 ms | 8.9 ms | 16 ms | 9.6 ms | 5.2 ms |
| Start, until a program inside has its first answer | **2 ms** | 9 ms | 41 ms | 113 ms | 166 ms | 16 ms | 22 ms |
| Memory, window just opened | **5.5 MB** | 11.5 MB | 65 MB | 192 MB | 168 MB | 7.5 MB | 10.8 MB |
| ... 25 quiet seconds later | **6.3 MB** | 12.4 MB | 96 MB | 179 MB | 122 MB | 7.4 MB | 10.8 MB |
| Memory after 5 x 6.9 MB of output | 9.7 MB | 17.6 MB | 138 MB | 174 MB | 179 MB | **7.2 MB** | 15.2 MB |
| ... 25 quiet seconds later | **6.6 MB** | 18.3 MB | 72 MB | 116 MB | 179 MB | 7.3 MB | 15.3 MB |
| 1M short lines, 6.9 MB | **0.25 s** | 0.26 s | **0.25 s** | 0.31 s | 0.71 s | 0.46 s | 0.53 s |
| Plain text, 8 MB | **65 ms** | **65 ms** | 71 ms | 70 ms | 620 ms | 105 ms | 182 ms |
| Coloured words, 8 MB | **34 ms** | **35 ms** | 60 ms | 79 ms | 910 ms | 91 ms | 150 ms |
| Mixed scripts, 8 MB | **60 ms** | 83 ms | 69 ms | 79 ms | 470 ms | 91 ms | 209 ms |
| Full-screen redraws in true colour, 8 MB | **13 ms** | 32 ms | 40 ms | 41 ms | 81 ms | 86 ms | 683 ms |
| Processor time for the short lines | **0.22 s** | 0.29 s | 0.23 s | 0.53 s | 0.63 s | 0.46 s | 0.53 s |
| Processor time for the plain text | **57 ms** | 73 ms | 74 ms | 101 ms | 151 ms | 105 ms | 181 ms |

Read these with their conditions in mind:

- An Intel i7-14650HX laptop, an unseen sway at 1920x1080, 165 Hz and scale 1.25, one window filling it (about 172x43 cells), JetBrains Mono at 11 points, everything else as each terminal ships. All ran on the same six processor threads, taking turns, while the laptop did some other work.
- With short lines underterm and Alacritty are level, with plain text and coloured words underterm and foot. The leads with the key delay are below a millisecond over xterm, Alacritty and foot. st needs less memory once more than about half of the window has text on it, until that is quiet: it keeps no scrollback, and its window's picture is with the X server, where underterm counts its own.
- The speeds are the time until the terminal has read everything and answered a question sent after it, not until every line was seen. They are medians of 84 runs for underterm, foot and Alacritty and of 24 for the others. Ghostty's varied up to fivefold from run to run (plain text 220 ms to 1.2 s): take them as a rough size.
- The key's delay is from a key sent to the compositor until its picture has changed, five rounds of 50 keys.
- The start is the median of 20 (Ghostty 12). underterm keeps which fonts it was given; without that file, as in the first window ever, it takes 4 to 5 ms.
- Memory is each program's own share (PSS), processor time that of all its threads. The GPU's memory and work are not in them. A library that other programs use too counts only in part, and Ghostty, on the host system, shared some with the desktop. So the same program differs by about 1 MB from one hour to the next; underterm, st, foot and xterm were measured in turns in one go. Alacritty, kitty and Ghostty were measured before that, and change by tens of MB from run to run.
- st and xterm ran through Xwayland, whose own time and memory are not counted.
- `underterm-x11`, measured the same way through Xwayland, reads text as fast as the Wayland program and takes 18 ms instead of 13 for the full-screen redraws. From key to picture it takes 5.1 ms, xterm 5.2, Alacritty on X11 7.4 and st 9.6.
- The rows on memory are from underterm 1.3.2, the others from 1.3.1: each version since then was measured in turns with the one before, and took as much memory and was as fast in these; kitty its own release; foot, Alacritty, st and xterm are Debian sid's builds. These ran in one container, Ghostty on the host system, where underterm was as fast as in the container.

**Video:** with [`yt`](https://github.com/tarilka0gg/ytcli) and its GPU helper, a video at 60 frames a second filling a 2560x1440 window takes about 1 % of one core in underterm, because the compositor shows the frames itself; `yt` and its helper take 3 to 4 % more.

## Install from a release

For Linux there are archives with both programs on the [releases page](https://github.com/tarilka0gg/underterm/releases/latest): `linux-x86_64` for any 64-bit Intel or AMD processor, `linux-aarch64` for 64-bit ARM.

```sh
tar xf underterm-1.11.0-linux-x86_64.tar.xz
underterm-1.11.0-linux-x86_64/install.sh      # into ~/.local: programs, terminal description, menu entry, icon, list of the settings
```

It needs glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39 and later; not Alpine, which has [its own package](#alpine-linux)) and the usual desktop libraries: Wayland, xkbcommon, pixman, fontconfig, freetype, HarfBuzz and libpng for `underterm`; Xlib, Xft, HarfBuzz and imlib2 for `underterm-x11`.

### Arch Linux

A package is with each release:

```sh
curl -LO https://github.com/tarilka0gg/underterm/releases/download/v1.11.0/underterm-1.11.0-1-x86_64.pkg.tar.zst
sudo pacman -U underterm-1.11.0-1-x86_64.pkg.tar.zst
```

or build it yourself:

```sh
git clone https://github.com/tarilka0gg/underterm
cd underterm/packaging/arch && makepkg -si
```

It is not in the AUR.

### Alpine Linux

A package is with each release, for Alpine 3.22 and newer on `x86_64` and `aarch64`:

```sh
wget https://github.com/tarilka0gg/underterm/releases/download/v1.11.0/underterm-1.11.0-r0-$(uname -m).apk
doas apk add --allow-untrusted ./underterm-1.11.0-r0-$(uname -m).apk
```

(`--allow-untrusted` because it is not from Alpine's own servers and signed with a key your system does not know.) To build it yourself, with `alpine-sdk` and your user in the group `abuild`:

```sh
git clone https://github.com/tarilka0gg/underterm
cd underterm/packaging/alpine && abuild -r
```

### NixOS and Nix

```sh
nix run github:tarilka0gg/underterm              # to try it
nix profile install github:tarilka0gg/underterm
```

In a flake it is `inputs.underterm.url = "github:tarilka0gg/underterm"` and `inputs.underterm.packages.${system}.default`.

### Updating

```sh
underterm --upgrade
```

It downloads the newest release, checks its SHA-256, installs it where `install.sh` did and lets the open windows go on as the new version (below). If the new version would not start on your system, everything stays as it was. It needs `curl` or `wget`. If underterm came with a package (pacman, apk, Nix), it changes nothing and shows the command that does; the same if you built it with a `config.h` of your own. It is there from 1.8.0 on: from an older version, get the archive once more and run its `install.sh`, or install the new package.

Nothing looks for new versions by itself: underterm goes online only when you run this.

### Updating without closing anything

`--upgrade` ends with this; after installing a new version in another way, run it yourself:

```sh
underterm --update
```

Every open `underterm` window goes on as the version you just installed: the same window in the same place, with the shell and the programs in it still running, its text, scrollback, images, title, zoom and clipboard. It takes a few hundredths of a second, and a program that prints meanwhile loses nothing. A selection on the screen goes.

Only windows opened with 1.5.0 or newer can do this; it leaves the others alone and says how many there are. For now it is for Wayland: `underterm-x11` windows have to be closed and opened.

## Build

```sh
make            # underterm, undertermclient and underterm-x11
make wayland    # only underterm and undertermclient
make x11        # only underterm-x11
make check      # model tests of the terminal core and the picture routines
sudo make install
```

`config.h` is made from `config.def.h` on the first build. It has most of the defaults of the [settings](#settings), which need no rebuild, and the few things that are not settings, like the sequences special keys send.

| Build | Needs |
|---|---|
| Wayland | wayland-client and wayland-cursor 1.21 or newer, wayland-protocols 1.32 or newer, wayland-scanner, xkbcommon, pixman, fontconfig, freetype, HarfBuzz, libpng, zlib; at build time also the Xlib headers (for key names; nothing of X is linked) |
| X11 | Xlib, Xft, Xrender, Xext, xcb, xcb-shm, imlib2, fontconfig, freetype, HarfBuzz, zlib |

GNOME draws no title bar for Wayland programs, so there underterm has its own, in the colours of the text: buttons to hide, maximize and close, dragging, a double click, the window menu on the right button, and the edges to resize by. `title-bar = false` takes it away. Desktops that have their own keep them. The icon comes with `install.sh` or `make install` (GNOME may need a few seconds to see it): a program only unpacked and started has none there.

`background-opacity = 0.85` lets some of what is behind the window through its background; text, pictures and cells with a background of their own stay solid. `background-blur = true` asks the desktop to blur it, which those with ext-background-effect do, niri 26.04 for one (there it is the wallpaper that shows, unless a window rule has `background-effect { xray false; }`); GNOME does not. Open windows follow at once, and it costs no more memory or processor time in underterm. On X11 `background-opacity` needs a compositor (picom, or that of the desktop), a window opened while it was 1 stays solid until a new one is opened, and there is no blur.

`background-image = ~/Pictures/terminal.png` puts a PNG behind the text, stretched over the window, and `background-tint` (0 to 1) says how much of it the background colour covers. It is a surface of its own that the compositor scales, so scrolling, clearing, full-screen programs and new window sizes leave it alone. It is for Wayland and takes the place of `background-opacity`. With `background-change = true` a program can change it for its window with iTerm2's sequence, an empty name brings back that of the settings (off by default, as anything shown in the window could do it, also from another machine):

```sh
printf '\e]1337;SetBackgroundImageFile=%s\a' "$(printf %s /path/to/picture.png | base64 -w0)"
```

`make install` also installs the terminal description `underterm.info` (with `tic` from ncurses), desktop entries for underterm, undertermclient and the server, and an icon.

### Android

The same core, drawn into an Android view, is the terminal of [homectl](https://github.com/tarilka0gg/homectl)'s phone app. It builds into three shared libraries for each ABI (arm64-v8a, x86_64; Android 8.0 and newer) with the Android NDK, meson and cmake:

```sh
ANDROID_NDK=/path/to/ndk sh android/deps.sh    # FreeType, HarfBuzz, fontconfig, expat, pixman, libpng, once
ANDROID_NDK=/path/to/ndk sh android/build.sh   # libutdeps.so, libutcore.so, libuthost.so in android/out/<abi>
```

`deps.sh` takes the libraries' release archives (`freetype-2.15.0.tar.xz` and the others named at its top) from `$DISTDIR`, `/var/cache/distfiles` by default, and builds them in `~/.cache/underterm-android`; it downloads nothing. The interface for the app is `android/android.h` (the core) and the JNI functions in `android/host.c`.

## Settings

Two optional files in `~/.config/underterm/`. Both are read at start and again whenever they change or are removed: open windows follow at once, nothing is built or started anew. A line left out means the value underterm was built with. A line that cannot be used is named in the corner of the window (and on stderr), and the others count.

`config` has the settings and the keys. [`data/config`](data/config) lists all of them with their defaults; copy it there and take the `#` away from what you want to change:

```
font = JetBrains Mono:size=12
padding-x = 12
cursor-shape = bar
scrollback = 500000
wheel-lines = 5
word-delimiters = " ,()"

key = ctrl+shift+k clear-scrollback
key = ctrl+shift+enter send make\r
key = ctrl+v none
mouse = back paste
mouse = right menu
```

| Settings | |
|---|---|
| Text | `font`, `cell-width`, `cell-height`, `bold-is-bright`, `text-gamma`, `faint-blend`, `ligatures`, `box-drawing`, `braille-dot`, `blink-time` |
| Colours | `background`, `foreground`, `cursor-color`, `cursor-text`, `selection-background`, `selection-foreground`, `palette` |
| Cursor | `cursor-shape`, `cursor-thickness`, `cursor-blink`, `cursor-blink-time`, `cursor-blink-stop`, `cursor-trail`, `cursor-trail-fast`, `cursor-trail-slow`, `cursor-trail-distance` |
| Window | `padding-x`, `padding-y`, `padding-extend`, `stretch`, `align-x`, `align-y`, `title-bar`, `background-opacity`, `background-blur`, `background-image`, `background-tint`, `background-change` |
| Scrollback, mouse, clipboard | `scrollback`, `wheel-lines`, `word-delimiters`, `double-click-time`, `triple-click-time`, `rectangle-select`, `mouse-override`, `scroll-bar`, `copy-on-select`, `copy-notice`, `clipboard-write`, `link-open` |
| Drawing | `min-latency`, `max-latency`, `resize-delay`, `picture-memory`, `picture-files` |
| Of windows opened from then on | `shell`, `term`, `columns`, `rows` |
| Another file | `kitty-config` |

A window is seldom a whole number of columns and rows, so a few pixels are left at the right and at the bottom. `stretch = true` shares them out: some columns and rows are a pixel larger, and what a program draws reaches the edge. With `padding-x = 0` and `padding-y = 0` nothing is left on any side.

`colors`, in the syntax of a Ghostty theme or a kitty one (it may be a link to one). The same lines may be in `config`, where they count over these:

```
palette = 0=#1d1f21
background = #16131a
foreground = #f2ecff
cursor-color = #f2ecff
selection-background = #424753
```

`$UNDERTERM_CONFIG` and `$UNDERTERM_COLORS` name other files. Both programs read them; `braille-dot` and `text-gamma` apply to the Wayland one.

### The cursor

```
cursor-blink = true
cursor-trail = 1
```

It stops blinking once it has stood still for 15 seconds (`cursor-blink-stop`). The trail follows a cursor that jumps further than `cursor-trail-distance` cells after it stood for `cursor-trail` milliseconds. Neither wakes anything up while the cursor is at rest.

### From kitty

`kitty-config = true` in `config` reads `~/.config/kitty/kitty.conf` (or give the path of another), with the files it includes, and follows it when it changes. Lines after it in `config` count over it. What is taken:

- `font_family`, `font_size`, `disable_ligatures`, `modify_font` for the size of the cell in %
- all colours but those of selections, marks and tabs
- `cursor_shape`, its thickness, `cursor_blink_interval`, `cursor_stop_blinking_after`, `cursor_trail` with its decay and threshold
- `scrollback_lines`, `wheel_scroll_multiplier`, `click_interval`, `open_url_with`, `shell` (a whole path)
- `background_opacity`, `background_blur`, `background_image` (PNG), `background_tint`, `window_padding_width`, `placement_strategy`, `hide_window_decorations`, `initial_window_width` and `_height` in cells
- `map` for copying, pasting, scrolling, the prompts, the size of the font, `send_text` and `kitty_mod`

The rest is passed over: tabs, layouts, kittens. kitty's strokes look fuller on a dark background; `text-gamma = 1.5` comes close.

The Wayland program keeps which fonts it was given in `~/.cache/underterm/fonts`, so that a window does not have to read the whole configuration of fontconfig to open. The file is made anew when that, a directory of fonts or the language changes, and can be deleted at any time.

## Keys

| Key | Does |
|---|---|
| Ctrl+C | copies the selection if there is one, otherwise interrupts |
| Ctrl+V | pastes |
| Ctrl+Shift+C / V | copy / paste |
| Shift+PageUp / PageDown, wheel | scroll back |
| Scroll bar at the right edge | drag it, or click it and use Up, Down, PageUp, PageDown, Home and End |
| Double / triple click, drag | selects a word / a line / what the pointer passes, and copies it; held past the first or last row, the view scrolls on, or the program in it does |
| Ctrl+Shift+Up / Down | to the prompt before / after |
| Ctrl+Shift+F | searches the scrollback: Enter or Up older, Shift+Enter or Down newer, Ctrl+C copies what was found, Escape ends |
| Ctrl+- / Ctrl+= / Ctrl+0 | smaller / larger / default font |
| Ctrl+click | opens the link under the pointer |
| Right click, once `mouse = right menu` is in the [settings](#settings) | a menu: copy, paste, select all, search, settings (with Shift in a program that uses the mouse) |

The keys can be changed, and others added, with `key` and `mouse` lines in the [settings](#settings).

For the prompt jump the shell has to mark its prompts, and for all of a killed program to go behind `ssh` or `script` also where a command starts and ends. In zsh (fish does it by itself):

```sh
preexec() { print -n '\e]133;C\e\\' }
precmd() { print -n '\e]133;D\e\\\e]133;A\e\\' }
```

## Over ssh

A machine you log in to needs the terminal description too, or programs there will not know `TERM=underterm-256color`. Either install it there once:

```sh
infocmp -x underterm-256color | ssh host 'tic -x -'
```

or start ssh with a description every machine has: `TERM=xterm-256color ssh host`.

## What it does not have

Tabs and splits (use the window manager).

## How the source is laid out

- `term.c`: the terminal itself: escape sequences, screen, scrollback. Shared by both programs.
- `front.h`, `front.c`: what the three builds share: drawing the cells, keys, mouse, fonts.
- `x.c`: the X11 window.
- `wl.c`, `wl-port/`: the Wayland window and drawing.
- `server.c`, `server.h`, `ipc.h`, `underterm.ld`: the server: terminal contexts, socket protocol and linker sections.
- `undertermclient.c`: the client that asks a server for a terminal.
- `settings.h`: the settings, keys and colours of the user's files. A part of `front.c`.
- `graphics.c`: the kitty graphics protocol; `wl-port/grwl.h` is its drawing on Wayland.
- `android/`: the same for Android: `android/android.c` puts it together; `android/host.c` runs any number of terminals in one process and draws them into Android surfaces.
- `tests/`: the terminal core run without a window against random streams, and the picture routines against reference results.

## Where it comes from

underterm started from [st](https://st.suckless.org) and the [kitty graphics patch for it](https://github.com/sergei-grechanik/st-graphics), and the escape-sequence core in `term.c` is still recognisably st's. The Wayland program, the drawing, the scrollback, the picture path, the settings files and the tests were written for underterm.

## Licence

MIT; see `LICENSE` for everyone's copyright.
