<img src="data/underterm.svg" width="112" align="right" alt="underterm icon">

# underterm

A fast, light terminal for Wayland and X11.

It is built for pictures and video *under* the text: programs like [`yt`](https://github.com/tarilka0gg/ytcli) and [underlay](https://github.com/tarilka0gg/underlay) hand it a frame through shared memory and it shows that frame pixel for pixel, with the text on top.

## What it is

underterm is a small terminal written in C. It draws on the CPU straight into the window's buffers: no GPU needed, no toolkit. A window takes 5 to 6 MB when it is opened, about 10 when it is full of text and 6 to 7 once that is quiet, and a program inside it runs after 2 ms (4 to 5 the first time, before underterm has kept which fonts it was given).

Two programs are built from one source: `underterm`, a native Wayland client (no Xwayland), and `underterm-x11`.

What it does:

- **Kitty graphics protocol**, with frames taken from shared memory. A picture made for the window is drawn at its own size, pixel for pixel; larger or smaller ones are scaled as they are drawn. Pictures can sit under the text, which is how `yt` shows video. On Wayland with an Intel GPU a playing video goes to the compositor as it is, without a copy (`UNDERTERM_DIRECT=0` turns that off).
- **Scrollback** of 100,000 lines (set at build time) that scrolls line by line and re-wraps when the window changes size: the last 1,500 or so at once, the older ones when nothing else is to do or you scroll there, so dragging an edge does not wait for them.
- **A scroll bar** at the right edge, there while the view is scrolled back and under the pointer (under X11 only the first). Drag it, or click it and use the arrow keys.
- **Selecting past the edge**: hold the drag above the first row or below the last and the view scrolls on. A double click takes the word, a triple click the line, also in a program that uses the mouse itself. What is selected is copied.
- **Synchronized output**, so full-screen programs redraw without tearing.
- **Search in the scrollback** (Ctrl+Shift+F): type, and the view goes to what is found as you type; Enter goes on to older text, Shift+Enter to newer, Escape ends it. Upper and lower case are one unless you type an upper case letter.
- **Pictures from the clipboard**: Ctrl+V with a picture copied reaches the program inside, so one that takes pictures (`chat`, for one) can fetch it.
- **Prompt marks** (OSC 133): Ctrl+Shift+Up and Ctrl+Shift+Down jump to the prompt before and after.
- **Ligatures**: `->`, `=>`, `!=` and the like as the font joins them (HarfBuzz); only runs with such pairs are shaped, so plain text costs nothing more.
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
tar xf underterm-1.3.5-linux-x86_64.tar.xz
underterm-1.3.5-linux-x86_64/install.sh      # into ~/.local: programs, terminal description, menu entry, icon, list of the settings
```

It needs glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39 and later) and the usual desktop libraries: Wayland, xkbcommon, pixman, fontconfig, freetype, HarfBuzz and libpng for `underterm`; Xlib, Xft, HarfBuzz and imlib2 for `underterm-x11`.

## Build

```sh
make            # both programs
make wayland    # only underterm
make x11        # only underterm-x11
make check      # model tests of the terminal core and the picture routines
sudo make install
```

`config.h` is made from `config.def.h` on the first build. It has most of the defaults of the [settings](#settings), which need no rebuild, and the few things that are not settings, like the sequences special keys send.

| Build | Needs |
|---|---|
| Wayland | wayland-client and wayland-cursor 1.21 or newer, wayland-protocols 1.32 or newer, wayland-scanner, xkbcommon, pixman, fontconfig, freetype, HarfBuzz, libpng, zlib; at build time also python3 and the Xlib headers (for key names; nothing of X is linked) |
| X11 | Xlib, Xft, Xrender, Xext, xcb, xcb-shm, imlib2, fontconfig, freetype, HarfBuzz, zlib |

`make install` also installs the terminal description `underterm.info` (with `tic` from ncurses), a desktop entry and an icon.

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
```

| Settings | |
|---|---|
| Text | `font`, `cell-width`, `cell-height`, `bold-is-bright`, `faint-blend`, `ligatures`, `braille-dot`, `blink-time` |
| Cursor | `cursor-shape`, `cursor-thickness` |
| Window | `padding-x`, `padding-y`, `align-x`, `align-y` |
| Scrollback, mouse, clipboard | `scrollback`, `wheel-lines`, `word-delimiters`, `double-click-time`, `triple-click-time`, `rectangle-select`, `mouse-override`, `scroll-bar`, `copy-notice`, `clipboard-write`, `link-open` |
| Drawing | `min-latency`, `max-latency`, `picture-memory`, `picture-files` |
| Of windows opened from then on | `shell`, `term`, `columns`, `rows` |

`colors`, in the syntax of a Ghostty theme (it may be a link to one):

```
palette = 0=#1d1f21
background = #16131a
foreground = #f2ecff
cursor-color = #f2ecff
```

`$UNDERTERM_CONFIG` and `$UNDERTERM_COLORS` name other files. Both programs read them; `braille-dot` applies to the Wayland one.

The Wayland program keeps which fonts it was given in `~/.cache/underterm/fonts`, so that a window does not have to read the whole configuration of fontconfig to open. The file is made anew when that, a directory of fonts or the language changes, and can be deleted at any time.

## Keys

| Key | Does |
|---|---|
| Ctrl+C | copies the selection if there is one, otherwise interrupts |
| Ctrl+V | pastes |
| Ctrl+Shift+C / V | copy / paste |
| Shift+PageUp / PageDown, wheel | scroll back |
| Scroll bar at the right edge | drag it, or click it and use Up, Down, PageUp, PageDown, Home and End |
| Double / triple click, drag | selects a word / a line / what the pointer passes, and copies it; held past the first or last row, the view scrolls on |
| Ctrl+Shift+Up / Down | to the prompt before / after |
| Ctrl+Shift+F | searches the scrollback: Enter or Up older, Shift+Enter or Down newer, Ctrl+C copies what was found, Escape ends |
| Ctrl+- / Ctrl+= / Ctrl+0 | smaller / larger / default font |
| Ctrl+click | opens the link under the pointer |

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
- `x.c`: the X11 window and drawing.
- `wl-port/`: the Wayland window and drawing. `wl-port/mkwl.py` makes `wl.c` at build time from `x.c`, taking out what talks to X and putting these parts in, so shared drawing logic lives in one place.
- `settings.h`: the settings, keys and colours of the user's files. A part of `x.c`.
- `graphics.c`: the kitty graphics protocol; `wl-port/grwl.h` is its drawing on Wayland.
- `android/`: the same for Android: `android/mkandroid.py` makes `gen/android.c` from `x.c` with the Wayland drawing and `android/code.c`; `android/host.c` runs any number of terminals in one process and draws them into Android surfaces.
- `tests/`: the terminal core run without a window against random streams, and the picture routines against reference results.

## Where it comes from

underterm started from [st](https://st.suckless.org) and the [kitty graphics patch for it](https://github.com/sergei-grechanik/st-graphics), and the escape-sequence core in `term.c` is still recognisably st's. The Wayland program, the drawing, the scrollback, the picture path, the settings files and the tests were written for underterm.

## Licence

MIT; see `LICENSE` for everyone's copyright.
