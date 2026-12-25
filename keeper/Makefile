# The keeper: underterm's core without a window, for sessions that outlive
# their clients (keeper.h). GNU make.
#
#   make                  ut-keeper, ut-attach and libkeeper.a
#   make libkeeper.a      for a program that calls keeper_run itself: one
#                         object with one name; `make -s keeper-libs` says what
#                         it needs besides
#   make check            the tests (keeper/tests)
#   make sanitized        ut-keeper-san and ut-attach-san, with the address and
#                         undefined-behaviour sanitizers (they need files: only
#                         with --sandbox off)

include ../config.mk

CFLAGS ?= -O2 -g
# the end of the programs' names, for a build of its own beside the usual one
B =
O = obj$(B)
FLAGS = $(CFLAGS) -fPIE -fstack-protector-strong -Wall -Wextra -D_GNU_SOURCE $(STCPPFLAGS) \
	-I. -Ishim -I.. $(CPPFLAGS)
LIBS = -lm

CORE = core.c frame.c frame.h core.h keeper.h ../term.c ../term.h ../win.h ../graphics.h shim/pixman.h \
	$(wildcard gen/*)
LIBOBJ = $(O)/keeper.o $(O)/core.o $(O)/gstore.o $(O)/sandbox.o $(O)/proto.o $(O)/diacritics.o

all: ut-keeper$(B) ut-attach$(B) libkeeper$(B).a

$(O):
	mkdir -p $(O)

# term.c has functions a keeper never calls. The scrollback's limit is its
# memory: in rows, a client with narrow windows would cut it for all others
$(O)/core.o: $(CORE) Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -UHISTSIZE -DHISTSIZE=500000 -Wno-unused-function -Wno-sign-compare -Wno-unused-parameter -Wno-maybe-uninitialized \
		-Wno-unused-variable -Wno-type-limits -c core.c -o $@
$(O)/gstore.o: gstore.c core.h frame.h keeper.h ../term.h ../graphics.h Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -Wno-sign-compare -c gstore.c -o $@
$(O)/diacritics.o: ../rowcolumn_diacritics_helpers.c Makefile | $(O)
	$(CC) $(FLAGS) -c ../rowcolumn_diacritics_helpers.c -o $@
$(O)/keeper.o: core.h frame.h keeper.h proto.h sandbox.h
$(O)/sandbox.o: keeper.h sandbox.h
$(O)/proto.o: proto.h frame.h
$(O)/where.o: where.h
$(O)/ut-keeper.o: frame.h keeper.h proto.h sandbox.h where.h
$(O)/view.o: frame.h proto.h view.h gen/width.h
$(O)/attach.o: frame.h proto.h view.h where.h
$(O)/%.o: %.c Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -c $< -o $@

# one object, so that no name of underterm's can meet one of the program's
$(O)/libkeeper.o: $(LIBOBJ)
	$(LD) -r -o $@.all $(LIBOBJ)
	objcopy --keep-global-symbol=keeper_run $@.all $@
libkeeper$(B).a: $(O)/libkeeper.o
	rm -f $@
	$(AR) rcs $@ $(O)/libkeeper.o
keeper-libs:
	@echo $(LIBS)

ut-keeper$(B): $(O)/ut-keeper.o $(O)/where.o $(LIBOBJ)
	$(CC) $(CFLAGS) -pie -Wl,-z,relro,-z,now -o $@ $(O)/ut-keeper.o $(O)/where.o $(LIBOBJ) $(LIBS) $(LDFLAGS)
ATTACHOBJ = $(O)/attach.o $(O)/view.o $(O)/where.o $(O)/proto.o $(O)/diacritics.o
ut-attach$(B): $(ATTACHOBJ)
	$(CC) $(CFLAGS) -pie -Wl,-z,relro,-z,now -o $@ $(ATTACHOBJ) $(LDFLAGS)

# (memmove of nothing from NULL is no mistake that matters: C2y allows it)
sanitized:
	$(MAKE) B=-san CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-sanitize=nonnull-attribute" \
		ut-keeper-san ut-attach-san obj-san/fuzz-view

# frames from a keeper that lies, for ut-attach
$(O)/fuzz-view: tests/fuzz-view.c $(O)/view.o $(O)/proto.o $(O)/diacritics.o
	$(CC) $(FLAGS) -pie -o $@ tests/fuzz-view.c $(O)/view.o $(O)/proto.o $(O)/diacritics.o

check: all sanitized
	sh tests/run.sh

# for tests/measure.py
speed: tests/speed.c
	$(CC) -O2 -Wall -Wextra -o $@ tests/speed.c -lutil

clean:
	rm -rf obj obj-san libkeeper.a ut-keeper ut-attach ut-keeper-san ut-attach-san speed

.PHONY: all keeper-libs sanitized check clean
