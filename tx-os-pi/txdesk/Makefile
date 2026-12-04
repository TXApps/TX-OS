CC ?= cc
CFLAGS ?= -O2
PKGS = cairo x11
ifneq ($(shell pkg-config --exists xcursor && echo y),)
PKGS += xcursor
CFLAGS += -DHAVE_XCURSOR
endif
LIBS = $(shell pkg-config --cflags --libs $(PKGS)) -lm
# make PI=1 builds the Raspberry Pi variant of the setup app (no disk installer)
ifdef PI
SETUP_FLAGS = -DTX_PI
endif
all: txdesk txsetup txstore txapplet txfiles
txdesk: txdesk.c
	$(CC) $(CFLAGS) -Wall -o $@ $< $(LIBS)
txsetup: txsetup.c
	$(CC) $(CFLAGS) $(SETUP_FLAGS) -Wall -o $@ $< $(shell pkg-config --cflags --libs cairo x11) -lm
txstore: txstore.c
	$(CC) $(CFLAGS) -Wall -o $@ $< $(shell pkg-config --cflags --libs cairo x11) -lm
txapplet: txapplet.c
	$(CC) $(CFLAGS) -Wall -o $@ $< $(shell pkg-config --cflags --libs cairo x11) -lm
txfiles: txfiles.c
	$(CC) $(CFLAGS) -Wall -o $@ $< $(shell pkg-config --cflags --libs cairo x11) -lm
install: all
	install -Dm755 txdesk $(DESTDIR)/usr/local/bin/txdesk
	install -Dm755 txsetup $(DESTDIR)/usr/local/bin/txsetup
	install -Dm755 txstore $(DESTDIR)/usr/local/bin/txstore
	install -Dm755 txapplet $(DESTDIR)/usr/local/bin/txapplet
	install -Dm755 txfiles $(DESTDIR)/usr/local/bin/txfiles
clean:
	rm -f txdesk txsetup txstore txapplet txfiles
