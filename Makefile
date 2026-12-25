# underterm - a fast terminal for Wayland and X11
# See LICENSE file for copyright and license details.
.POSIX:

include config.mk

WLPROTOS = xdg-shell xdg-decoration-unstable-v1 viewporter fractional-scale-v1 \
	primary-selection-unstable-v1 cursor-shape-v1 tablet-v2 text-input-unstable-v3 \
	linux-dmabuf-v1
WLOBJ = wlobj/wl.o wlobj/term.o wlobj/rowcolumn_diacritics_helpers.o wlobj/graphics.o \
	wlobj/xdg-shell.o wlobj/xdg-decoration-unstable-v1.o wlobj/viewporter.o \
	wlobj/fractional-scale-v1.o wlobj/primary-selection-unstable-v1.o \
	wlobj/cursor-shape-v1.o wlobj/tablet-v2.o wlobj/text-input-unstable-v3.o \
	wlobj/linux-dmabuf-v1.o
WLPARTS = wl-port/mkwl.py wl-port/head.c wl-port/xwindow.c wl-port/shim.c \
	wl-port/fonts.c wl-port/curl.c wl-port/wlcode.c
X11OBJ = xobj/term.o xobj/x.o xobj/rowcolumn_diacritics_helpers.o xobj/graphics.o
HDR = arg.h config.h term.h win.h graphics.h khash.h kvec.h
XHDR = $(HDR) settings.h settle.h

# both programs; `make wayland` or `make x11` for one
all: wayland x11
wayland: underterm
x11: underterm-x11

config.h:
	cp config.def.h config.h

# Wayland: wl.c is x.c with what talks to X taken out and the Wayland code put in
wlobj/protocols.stamp:
	mkdir -p wlobj
	for p in $(WLPROTOS); do \
		x=`find $(WLPROTODIR) -name "$$p.xml" | head -n 1`; \
		[ -n "$$x" ] || [ $$p != linux-dmabuf-v1 ] || \
			x=`find $(WLPROTODIR) -name "linux-dmabuf-unstable-v1.xml" | head -n 1`; \
		[ -n "$$x" ] || x=`find $(WLPROTODIR) -name "tablet-unstable-v2.xml" | head -n 1`; \
		wayland-scanner client-header "$$x" wlobj/$$p.h && \
		wayland-scanner private-code "$$x" wlobj/$$p.c || exit 1; \
	done
	touch $@

wl.c: x.c $(WLPARTS)
	$(PYTHON) wl-port/mkwl.py

wlobj/wl.o: wl.c $(XHDR) config.mk wlobj/protocols.stamp
	$(CC) $(WLCFLAGS) -c wl.c -o $@
wlobj/term.o: term.c $(HDR) config.mk wlobj/protocols.stamp
	$(CC) $(WLCFLAGS) -c term.c -o $@
wlobj/rowcolumn_diacritics_helpers.o: rowcolumn_diacritics_helpers.c wlobj/protocols.stamp
	$(CC) $(WLCFLAGS) -c rowcolumn_diacritics_helpers.c -o $@
wlobj/graphics.o: graphics.c wl-port/grwl.h $(HDR) config.mk wlobj/protocols.stamp
	$(CC) $(WLCFLAGS) -c graphics.c -o $@
wlobj/xdg-shell.o wlobj/xdg-decoration-unstable-v1.o wlobj/viewporter.o \
wlobj/fractional-scale-v1.o wlobj/primary-selection-unstable-v1.o \
wlobj/cursor-shape-v1.o wlobj/tablet-v2.o wlobj/text-input-unstable-v3.o \
wlobj/linux-dmabuf-v1.o: wlobj/protocols.stamp
	$(CC) $(WLCFLAGS) -c $(@:.o=.c) -o $@

underterm: $(WLOBJ)
	$(CC) -o $@ $(WLOBJ) $(WLLIBS)

# X11
xobj/term.o: term.c $(HDR) config.mk
	mkdir -p xobj
	$(CC) $(X11CFLAGS) -c term.c -o $@
xobj/x.o: x.c $(XHDR) config.mk
	mkdir -p xobj
	$(CC) $(X11CFLAGS) -c x.c -o $@
xobj/rowcolumn_diacritics_helpers.o: rowcolumn_diacritics_helpers.c
	mkdir -p xobj
	$(CC) $(X11CFLAGS) -c rowcolumn_diacritics_helpers.c -o $@
xobj/graphics.o: graphics.c $(HDR) config.mk
	mkdir -p xobj
	$(CC) $(X11CFLAGS) -c graphics.c -o $@

underterm-x11: $(X11OBJ)
	$(CC) -o $@ $(X11OBJ) $(X11LIBS)

check:
	sh tests/run.sh

clean:
	rm -rf wlobj xobj wl.c underterm underterm-x11

# installs the programs that were built
install:
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANPREFIX)/man1
	for p in underterm underterm-x11; do \
		[ ! -f $$p ] || install -m 755 $$p $(DESTDIR)$(PREFIX)/bin/$$p; \
	done
	sed "s/VERSION/$(VERSION)/g; s:PREFIX:$(PREFIX):g" < underterm.1 > $(DESTDIR)$(MANPREFIX)/man1/underterm.1
	chmod 644 $(DESTDIR)$(MANPREFIX)/man1/underterm.1
	install -D -m 644 data/config $(DESTDIR)$(PREFIX)/share/underterm/config
	install -D -m 644 data/underterm.desktop $(DESTDIR)$(PREFIX)/share/applications/underterm.desktop
	install -D -m 644 data/underterm.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/underterm.svg
	tic -sx underterm.info

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/underterm $(DESTDIR)$(PREFIX)/bin/underterm-x11
	rm -f $(DESTDIR)$(PREFIX)/share/underterm/config
	rm -f $(DESTDIR)$(PREFIX)/share/applications/underterm.desktop
	rm -f $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/underterm.svg
	rm -f $(DESTDIR)$(MANPREFIX)/man1/underterm.1

.PHONY: all wayland x11 check clean install uninstall
