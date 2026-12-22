<img src="data/underterm.svg" width="112" align="right" alt="underterm icon">

# underterm

A fast, light terminal for Wayland and X11.

It is built for pictures and video *under* the text: programs like [`yt`](https://github.com/tarilka0gg/ytcli) and [underlay](https://github.com/tarilka0gg/underlay) hand it a frame through shared memory and it shows that frame pixel for pixel, with the text on top.

## What it is

underterm is a small terminal written in C. It draws on the CPU straight into the window's buffers: no GPU, no toolkit, about 260 KB of program. A window takes a few tens of MB and is on the screen in about 50 ms.

Two programs are built from one source: `underterm`, a native Wayland client (no Xwayland), and `underterm-x11`.

What it does:

- **Kitty graphics protocol**, with frames taken from shared memory. A picture made for the window is drawn at its own size, pixel for pixel; larger or smaller ones are scaled as they are drawn. Pictures can sit under the text, which is how `yt` shows video.
- **Scrollback** of 100,000 lines (set at build time) that scrolls line by line and re-wraps when the window changes size.
- **Synchronized output**, so full-screen programs redraw without tearing.
- **Search in the scrollback** (Ctrl+Shift+F): type, and the view goes to what is found as you type; Enter goes on to older text, Shift+Enter to newer, Escape ends it. Upper and lower case are one unless you type an upper case letter.
- **Prompt marks** (OSC 133): Ctrl+Shift+Up and Ctrl+Shift+Down jump to the prompt before and after.
- **Ligatures**: `->`, `=>`, `!=` and the like as the font joins them (HarfBuzz); only runs with such pairs are shaped, so plain text costs nothing more.
- **Kitty keyboard protocol**, for programs that ask for it (Neovim, Helix, fish, kakoune): Ctrl+I apart from Tab, key releases, all modifiers.
- **Nothing left behind by a program that was killed** or a connection that broke: the mouse, focus and keyboard reports it had asked for stop instead of being typed into the shell (`35;24;7M…`), and with prompt marks its screen is left too.
- **Clickable links**: Ctrl+click opens an address written in the text or a link a program marked (OSC 8, as `ls --hyperlink` prints); on Wayland, holding Ctrl over one underlines it.
- **A notice when text is copied**, in the bottom right corner for a moment.
- **Drag and drop**: dropped files come in as their paths, quoted for the shell.
- **Input methods** for other scripts: text-input-v3 on Wayland (fcitx5, IBus), XIM on X11.
- **Settings read again when they change**: edit the settings or colour file and the open windows follow.
- **True colour**, 256 colours, bold, faint, italic, underline styles and colours, wide and combining characters, colour emoji (a text-style character such as ❤ followed by U+FE0F is an emoji, two cells wide).
- **Quiet when idle:** nothing is drawn and nothing wakes up while the screen does not change; a spare buffer is given back after two seconds.
- On Wayland: fractional scaling, Braille and block characters drawn by the terminal itself (no gaps in art), Ctrl shortcuts that work on non-Latin keyboard layouts, primary selection and clipboard.

In process lists (`ps`, `btop`) both programs appear under the short name `undtrm`.

It identifies itself as `TERM=underterm-256color` (programs that judge colour support by the name look for that ending; `underterm` is the same description) with its own terminal description (`underterm.info`), and sets `COLORTERM=truecolor` and `TERM_PROGRAM=underterm`.

## Compared with other terminals

What each has, as shipped:

| | underterm | st 0.9.3 | kitty | Alacritty |
|---|---|---|---|---|
| Runs on | Wayland, X11 | X11 | Wayland, X11, macOS | Wayland, X11, macOS, Windows |
| Draws with | CPU | CPU (Xft) | GPU (OpenGL) | GPU (OpenGL) |
| Pictures (kitty graphics protocol) | yes, also from shared memory | no | yes (it is kitty's protocol) | no |
| Scrollback | 100,000 lines, re-wrapped on resize | none without a patch | 2,000 lines by default | 10,000 lines by default |
| Settings | a small file, read again when it changes; `config.h` and a rebuild for keys | `config.h` and a rebuild | a file, read again on request | a file, read again when it changes |
| Drag and drop of files and text | yes, files as quoted paths | no | yes | yes |
| Tabs and splits | no | no | yes | no |
| Ligatures | yes | no | yes | no |
| Kitty keyboard protocol | yes | no | yes | yes |
| Clickable links | yes, Ctrl+click (also OSC 8) | no | yes | yes |

Measured on one machine (Intel i7-14650HX laptop, niri on Wayland, a 1013x1066 window at scale 1.25, JetBrains Mono, each terminal with its default settings apart from the font):

| | underterm | st 0.9.3 | kitty 0.51.1 | Alacritty 0.17.0 | Ghostty 1.3.1 |
|---|---|---|---|---|---|
| Memory, window just opened | 21 MB | 16 MB | 190 MB | 137 MB | 223 MB |
| Memory after 5 x 6.9 MB of output | 24 MB | 16 MB | 197 MB | 161 MB | 234 MB |
| 6.9 MB, 1M lines through `cat` | 0.31–0.39 s | 0.41–0.47 s | 0.29–0.35 s | 0.27–0.32 s | 0.39–0.50 s |
| Time until the window is on screen | about 50 ms | about 30–60 ms | about 120–170 ms | about 80–100 ms | about 770 ms |

Read these with their conditions in mind:

- st ran through Xwayland, the others as Wayland clients. st keeps no scrollback, so its memory does not grow; underterm's grows with its 100,000 lines.
- underterm's memory and `cat` figures were measured again on 2026-12-21, after its scrollback was packed tighter and rows began to be drawn only where they change, in a headless sway at the same window size and scale (39x103 cells); the other columns and the time to a window are from the first measurement.
- The scrollback keeps each line as little more than its text: 100,000 lines of 200-column text took 12.6 MB for plain English, 19.5 MB for Ukrainian and 19.8 MB for mixed scripts with Chinese and emoji (it was 14, 56 and 85 MB before).
- The window sizes in cells differed a little (40 to 49 rows, 90 to 105 columns), because the terminals size fonts differently.
- The time to a window includes about 20–30 ms of the measuring itself.
- kitty and Alacritty are faster at pouring text and can do much that underterm cannot. underterm's case is the other columns: it starts at once, stays small, needs no GPU, and shows pictures from shared memory.

With [`yt`](https://github.com/tarilka0gg/ytcli) playing 60 fps video in the same window, underterm, the player and ffmpeg together took about half of one CPU core; in Ghostty the same three took close to two cores, mostly because the player there cannot use the frame size and pixel format underterm accepts.

## Install from a release

For Linux x86_64 there is an archive with both programs on the [releases page](https://github.com/tarilka0gg/underterm/releases/latest):

```sh
tar xf underterm-1.1.0-linux-x86_64.tar.xz
underterm-1.1.0-linux-x86_64/install.sh      # into ~/.local: programs, terminal description, menu entry, icon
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

`config.h` is made from `config.def.h` on the first build; keys, default font and colours are set there.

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

Two optional files in `~/.config/underterm/`. Both are read at start and again whenever they change: open windows take the new font, padding, colours and the rest at once. A line left out means the value of `config.h`.

`config`:

```
font = JetBrains Mono:size=12
padding-x = 12
padding-y = 10
bold-is-bright = false
faint-blend = true
braille-dot = 0.36
# "->" and the like joined, as the font does it
ligatures = true
# "Copied 12 characters" in the corner after a copy
copy-notice = true
# what opens a Ctrl+clicked link
link-open = xdg-open
```

`colors`, in the syntax of a Ghostty theme (it may be a link to one):

```
palette = 0=#1d1f21
background = #16131a
foreground = #f2ecff
cursor-color = #f2ecff
```

`$UNDERTERM_CONFIG` and `$UNDERTERM_COLORS` name other files. Both programs read them; padding and Braille drawing apply to the Wayland one.

## Keys

| Key | Does |
|---|---|
| Ctrl+C | copies the selection if there is one, otherwise interrupts |
| Ctrl+V | pastes |
| Ctrl+Shift+C / V | copy / paste |
| Shift+PageUp / PageDown, wheel | scroll back |
| Ctrl+Shift+Up / Down | to the prompt before / after |
| Ctrl+Shift+F | searches the scrollback: Enter or Up older, Shift+Enter or Down newer, Ctrl+C copies what was found, Escape ends |
| Ctrl+- / Ctrl+= / Ctrl+0 | smaller / larger / default font |
| Ctrl+click | opens the link under the pointer |

For the prompt jump the shell has to mark its prompts. In zsh:

```sh
precmd() { print -n '\e]133;A\e\\' }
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
- `graphics.c`: the kitty graphics protocol; `wl-port/grwl.h` is its drawing on Wayland.
- `android/`: the same for Android: `android/mkandroid.py` makes `gen/android.c` from `x.c` with the Wayland drawing and `android/code.c`; `android/host.c` runs any number of terminals in one process and draws them into Android surfaces.
- `tests/`: the terminal core run without a window against random streams, and the picture routines against reference results.

## Where it comes from

underterm started from [st](https://st.suckless.org) and the [kitty graphics patch for it](https://github.com/sergei-grechanik/st-graphics), and the escape-sequence core in `term.c` is still recognisably st's. The Wayland program, the drawing, the scrollback, the picture path, the settings files and the tests were written for underterm.

## Licence

MIT; see `LICENSE` for everyone's copyright.
