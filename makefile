#
# FILE            makefile
#
# AUTHOR          Ken Zangelin
#
# Copyright 2026 Seamware
# SPDX-License-Identifier: Apache-2.0
#
# corTools - the command line tools built on the Cor-Libs. Generic: the functests use them, and so
# can anything else.
#
#   corRequest      a cor:// client - one request, like curl -i, or load, like wrk
#   corTestClient   the other end of a test: a notification receiver, a mock context source, an MQTT
#                   subscriber, and a host for the broker's bridge plugins (the peer a bridge talks to)
#   corMongoDrop    drop MongoDB databases or collections - what the functests did with mongosh, in
#                   ~8 ms instead of ~0.3 s. Built where libmongoc is (pkg-config mongoc2); skipped
#                   elsewhere, as nothing but a mongoc test run needs it
#
# They sit at the top of the stack - corRequest speaks NGSI-LD's cor:// codec (corNgsild), and
# corTestClient serves HTTP (corRest) - so corLibs builds this repo after every lib, and installs the
# tools into corLibs/bin, beside corTest.
#
#   make unit-test       the unit tests of the three (T=<text>: only those with the text in <file>.<test>)
#   make test-san        ... under the address and undefined-behaviour sanitizers
#   make test-valgrind   ... under valgrind
#   make coverage        ... and the lines of each source file they ran
#
# Every library is a SIBLING repo - `-I..` and `../<name>/lib<name>.a` is the layout, and it is part of
# the build contract rather than a convenience.
#
CC            = gcc
INCLUDE       = -I..
DFLAGS        =
#
# EXTRA_CFLAGS - the hook for a caller that needs to ADD flags to this build.
# Not DFLAGS: `make DFLAGS=...` REPLACES it, and a `DFLAGS +=` here would be
# ignored along with it, so a caller adding one flag would drop every default.
#
CFLAGS        = -std=gnu11 -O2 -Wall -Werror -fstack-protector-strong $(DFLAGS) $(INCLUDE) -MMD -MP $(EXTRA_CFLAGS)

BUILD        ?= debug

#
# Traces (COR_T) are compiled in for a debug build only - see corLog.h.
#
ifeq ($(BUILD),debug)
CFLAGS       += -DCOR_T_ON
endif

OBJDIR        = obj/$(BUILD)

#
# COR_HTTP_SERVER - the HTTP server corRest was built with: mhd (libmicrohttpd) or builtin (corHttp).
# It must be the one corRest's archive carries - corLibs passes the same value to both.
#
COR_HTTP_SERVER ?= mhd
ifeq ($(COR_HTTP_SERVER),mhd)
  HTTP_SERVER_LIBS = -lmicrohttpd
else ifeq ($(COR_HTTP_SERVER),builtin)
  HTTP_SERVER_LIBS = ../corHttp/libcorHttp.a
else
  $(error COR_HTTP_SERVER must be 'mhd' or 'builtin', not '$(COR_HTTP_SERVER)')
endif

#
# The libraries, by path rather than by -L/-l: the sibling checkout is the source of truth, and a -l
# would happily find an older copy installed somewhere on the system.
#
# WHOLE archives, and the symbols exported (-rdynamic): corTestClient dlopen()s the broker's bridge
# plugins, and a plugin calls into the libraries of whatever hosts it - a function the tool itself
# never calls would otherwise be missing from it, and the plugin would not load.
#
COR_LIBS      = ../corRest/libcorRest.a     \
                ../corNgsild/libcorNgsild.a \
                ../corJsonld/libcorJsonld.a \
                ../corPlugin/libcorPlugin.a \
                ../corBridge/libcorBridge.a \
                ../corProm/libcorProm.a     \
                ../corJson/libcorJson.a     \
                ../corTree/libcorTree.a     \
                ../corArgs/libcorArgs.a     \
                ../corLog/libcorLog.a       \
                ../corHash/libcorHash.a     \
                ../corAlloc/libcorAlloc.a   \
                ../corBase/libcorBase.a

LIBS          = -rdynamic -Wl,--whole-archive $(COR_LIBS) -Wl,--no-whole-archive $(HTTP_SERVER_LIBS) -lssl -lcrypto -lpthread -ldl -lm -lrt

TOOLS         = corRequest corTestClient

#
# corMongoDrop: only where libmongoc is - nothing else here needs it, and a corLibs build on a machine
# without it must not fail for a tool only a mongoc test run uses
#
MONGOC_FLAGS := $(shell pkg-config --cflags mongoc2 2>/dev/null)
MONGOC_LIBS  := $(shell pkg-config --libs mongoc2 2>/dev/null)
ifneq ($(MONGOC_LIBS),)
TOOLS        += corMongoDrop
endif

all: $(TOOLS:%=$(OBJDIR)/%)
	@for t in $(TOOLS); do cp -f $(OBJDIR)/$$t $$t; done
	@if [ -z "$(MONGOC_LIBS)" ]; then echo "corTools: no libmongoc (pkg-config mongoc2) - corMongoDrop not built"; fi

#
# $(OBJDIR)/.flags - rebuild when the COMPILE LINE changes
#
# A flag change is invisible to every timestamp: the sources are older than the objects and make sees
# nothing to do, so the build silently keeps objects compiled with the previous flags.
#
$(OBJDIR)/.flags: FORCE
	@mkdir -p $(OBJDIR)
	@echo '$(CFLAGS) $(LIBS)' | cmp -s - $@ || echo '$(CFLAGS) $(LIBS)' > $@

$(OBJDIR)/%.o: %.c $(OBJDIR)/.flags
	@mkdir -p $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

#
# Relinked whenever a library changed - a tool built against yesterday's corRest is yesterday's tool
#
$(OBJDIR)/corRequest: $(OBJDIR)/corRequest.o $(COR_LIBS)
	$(CC) -o $@ $< $(LIBS)

#
# libmosquitto: corTestClient subscribes to the MQTT broker the mqtt:// notification tests publish to
#
$(OBJDIR)/corTestClient: $(OBJDIR)/corTestClient.o $(COR_LIBS)
	$(CC) -o $@ $< $(LIBS) -lmosquitto

$(OBJDIR)/corMongoDrop: corMongoDrop.c $(OBJDIR)/.flags
	@mkdir -p $(OBJDIR)
	$(CC) $(CFLAGS) $(MONGOC_FLAGS) -o $@ $< $(MONGOC_LIBS)

#
# corToolsTest - the unit tests: test/<tool>Test.c, one per tool, with the tool's source in it, and the runner every cor
# library uses for its own (corBase/corUnitTest.c - in no archive). libmongoc is not linked: corMongoDrop's tests have
# functions of their own in its place (test/fake/mongoc), so they run where it is not installed, and reach no MongoDB.
# fakeBridge.so: the bridge plugin that corTestClient hosts in its tests.
#
TEST          = $(OBJDIR)/corToolsTest
TEST_SOURCES  = $(wildcard test/*Test.c)
TEST_OBJECTS  = $(TEST_SOURCES:%.c=$(OBJDIR)/%.o) $(OBJDIR)/test/corUnitTest.o
TEST_PLUGIN   = $(OBJDIR)/test/fakeBridge.so
TEST_FLAGS    = $(CFLAGS) -Itest/fake -DTEST_PLUGIN='"$(CURDIR)/$(TEST_PLUGIN)"'

$(OBJDIR)/test/%.o: test/%.c $(OBJDIR)/.flags
	@mkdir -p $(@D)
	$(CC) $(TEST_FLAGS) -c $< -o $@

$(OBJDIR)/test/corUnitTest.o: ../corBase/corUnitTest.c $(OBJDIR)/.flags
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -c $< -o $@

$(TEST_PLUGIN): test/fakeBridge.c $(OBJDIR)/.flags
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -fPIC -shared -o $@ $<

$(TEST): $(TEST_OBJECTS) $(COR_LIBS) $(TEST_PLUGIN)
	$(CC) -o $@ $(TEST_OBJECTS) $(LIBS) -lmosquitto $(TEST_LDFLAGS)

unit-test: $(TEST)
	$(TEST) $(T)

test-san:
	$(MAKE) BUILD=san EXTRA_CFLAGS="$(EXTRA_CFLAGS) -g -U_FORTIFY_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=undefined" \
	        TEST_LDFLAGS="-fsanitize=address,undefined" obj/san/corToolsTest
	obj/san/corToolsTest $(T)

#
# COR_TREE_HEAP=malloc: corTree's own heap reserves 64 GB, and valgrind would look through all of it for pointers
#
test-valgrind: $(TEST)
	COR_TREE_HEAP=malloc valgrind -q --suppressions=test/valgrind.supp --leak-check=full --errors-for-leak-kinds=definite,indirect --error-exitcode=9 $(TEST) $(T)

coverage:
	@rm -rf obj/cov/test/*.gcda
	$(MAKE) BUILD=cov EXTRA_CFLAGS="$(EXTRA_CFLAGS) --coverage -O0" TEST_LDFLAGS=--coverage obj/cov/corToolsTest
	obj/cov/corToolsTest > obj/cov/test.log || { cat obj/cov/test.log; exit 1; }
	@for f in corRequest corTestClient corMongoDrop; do                                                         \
	   gcov -n -o obj/cov/test/$${f}Test.o test/$${f}Test.c 2> /dev/null | grep -A1 "^File '\(.*/\)\?$$f.c'" |  \
	   sed -n "s!^Lines executed:\([0-9.]*\)% of \([0-9]*\)!\1 \2 $$f.c!p";                                   \
	 done | sort -n | awk '{ hit += $$1 * $$2 / 100; all += $$2; printf "%6.1f %%  %4d  %s\n", $$1, $$2, $$3 }    \
	                       END { printf "%6.1f %%  %4d  all\n", 100 * hit / all, all }'

#
# install - into bin/, where corLibs picks the tools up (corLibs/bin, beside corTest)
#
install: all
	@mkdir -p bin
	cp $(TOOLS) bin/

i:   install
di:  install
ci:  clean install
cdi: clean install
debug: all

clean:
	rm -rf obj bin $(TOOLS)

FORCE:

.PHONY: all unit-test test-san test-valgrind coverage install i di ci cdi debug clean FORCE

-include $(wildcard obj/*/*.d obj/*/test/*.d)
