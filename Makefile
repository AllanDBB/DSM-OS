CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -pthread -Iinclude
LIBSRC   = src/util.c src/config.c src/network.c src/member.c src/pager.c src/sync.c src/dsm.c src/ctl.c src/http.c
LIBOBJ   = $(LIBSRC:.c=.o)
APPS     = apps/memnode apps/t_basic apps/t_counter apps/t_pingpong apps/t_e3 apps/t_fail apps/t_review apps/mm apps/sortdsm apps/filestore
.PHONY: all apps test clean
all: libdsm.a tools/dsmctl tools/dsmlaunch apps
apps: $(APPS)
libdsm.a: $(LIBOBJ)
	ar rcs $@ $^
src/%.o: src/%.c src/internal.h include/dsm.h include/dsm_types.h
	$(CC) $(CFLAGS) -c $< -o $@
tools/dsmctl: tools/dsmctl.c src/config.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^
tools/dsmlaunch: tools/dsmlaunch.c src/config.c src/util.c
	$(CC) $(CFLAGS) -o $@ $^
apps/%: apps/%.c apps/monitor.h libdsm.a
	$(CC) $(CFLAGS) -o $@ $< libdsm.a
test: all
	sh test/run2.sh
	sh test/run3.sh
clean:
	rm -f src/*.o libdsm.a tools/dsmctl tools/dsmlaunch $(APPS)
