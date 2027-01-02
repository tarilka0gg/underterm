# underterm version
VERSION = 1.11.0

# Customize below to fit your system

# paths
PREFIX = /usr/local
MANPREFIX = $(PREFIX)/share/man

X11INC = /usr/X11R6/include
X11LIB = /usr/X11R6/lib

PKG_CONFIG = pkg-config

# lines of scrollback kept
HISTSIZE = 100000

# what both builds share
STCPPFLAGS = -DVERSION=\"$(VERSION)\" -D_XOPEN_SOURCE=600 -DHISTSIZE=$(HISTSIZE)

# CFLAGS come first in both: make's own default for them is -O1, which would
# undo the -O2 and -O3 here

# Wayland
WLPKGS = wayland-client wayland-cursor xkbcommon pixman-1 fontconfig freetype2 harfbuzz libpng zlib
WLPROTODIR = /usr/share/wayland-protocols
WLCFLAGS = $(CFLAGS) -O2 -pthread -DWAYLAND -DTTYPUMP -Iwlobj -I. `$(PKG_CONFIG) --cflags $(WLPKGS)` \
	$(STCPPFLAGS) -D_GNU_SOURCE $(CPPFLAGS) -fno-lto -fno-data-sections
WLLIBS = -pthread -lm -lrt -lutil `$(PKG_CONFIG) --libs $(WLPKGS)` $(LDFLAGS)

# X11
X11PKGS = imlib2 zlib fontconfig freetype2 harfbuzz
X11CFLAGS = $(CFLAGS) -O3 -flto -I$(X11INC) `$(PKG_CONFIG) --cflags $(X11PKGS)` \
	$(STCPPFLAGS) $(CPPFLAGS)
X11LIBS = -O3 -flto -L$(X11LIB) -lm -lrt -lX11 -lXext -lutil -lXft -lXrender \
	-lX11-xcb -lxcb -lxcb-shm `$(PKG_CONFIG) --libs $(X11PKGS)` $(LDFLAGS)

# compiler and linker
# CC = c99
