# The keeper: underterm's core without a window, for sessions that outlive
# their clients (keeper.h). GNU make.
#
#   make                  ut-keeper, ut-attach and libkeeper.a
#   make libkeeper.a      for a program that calls keeper_run itself: one
#                         object with one name; `make -s keeper-libs` says what
#                         it needs besides
#   make check            the tests (keeper/tests)

include ../config.mk

CFLAGS ?= -O2 -g
O = obj
FLAGS = $(CFLAGS) -fPIE -fstack-protector-strong -Wall -Wextra -D_GNU_SOURCE $(STCPPFLAGS) \
	-I. -Ishim -I.. $(CPPFLAGS)
LIBS = -lm

CORE = core.c frame.c frame.h core.h keeper.h ../term.c ../term.h ../win.h ../graphics.h shim/pixman.h \
	$(wildcard gen/*)
LIBOBJ = $(O)/keeper.o $(O)/core.o $(O)/gstore.o $(O)/sandbox.o $(O)/proto.o $(O)/diacritics.o

all: ut-keeper ut-attach libkeeper.a

$(O):
	mkdir -p $(O)

# term.c has functions a keeper never calls
$(O)/core.o: $(CORE) Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -Wno-unused-function -Wno-sign-compare -Wno-unused-parameter -Wno-maybe-uninitialized \
		-Wno-unused-variable -c core.c -o $@
$(O)/gstore.o: gstore.c core.h frame.h keeper.h ../term.h ../graphics.h Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -Wno-sign-compare -c gstore.c -o $@
$(O)/diacritics.o: ../rowcolumn_diacritics_helpers.c Makefile | $(O)
	$(CC) $(FLAGS) -c ../rowcolumn_diacritics_helpers.c -o $@
$(O)/keeper.o: core.h frame.h keeper.h proto.h sandbox.h
$(O)/sandbox.o: keeper.h sandbox.h
$(O)/proto.o: proto.h frame.h
$(O)/where.o: where.h
$(O)/ut-keeper.o: frame.h keeper.h proto.h sandbox.h where.h
$(O)/attach.o: frame.h proto.h where.h
$(O)/%.o: %.c Makefile ../config.mk | $(O)
	$(CC) $(FLAGS) -c $< -o $@

# one object, so that no name of underterm's can meet one of the program's
$(O)/libkeeper.o: $(LIBOBJ)
	$(LD) -r -o $@.all $(LIBOBJ)
	objcopy --keep-global-symbol=keeper_run $@.all $@
libkeeper.a: $(O)/libkeeper.o
	rm -f $@
	$(AR) rcs $@ $(O)/libkeeper.o
keeper-libs:
	@echo $(LIBS)

ut-keeper: $(O)/ut-keeper.o $(O)/where.o $(LIBOBJ)
	$(CC) $(CFLAGS) -pie -Wl,-z,relro,-z,now -o $@ $(O)/ut-keeper.o $(O)/where.o $(LIBOBJ) $(LIBS) $(LDFLAGS)
ut-attach: $(O)/attach.o $(O)/where.o $(O)/proto.o
	$(CC) $(CFLAGS) -pie -Wl,-z,relro,-z,now -o $@ $(O)/attach.o $(O)/where.o $(O)/proto.o $(LDFLAGS)

check: all
	sh tests/run.sh

clean:
	rm -rf $(O) libkeeper.a ut-keeper ut-attach

.PHONY: all keeper-libs check clean
