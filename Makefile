CC ?= cc
CFLAGS ?= -O2
PKGS = cairo x11
ifneq ($(shell pkg-config --exists xcursor && echo y),)
PKGS += xcursor
CFLAGS += -DHAVE_XCURSOR
endif
txdesk: txdesk.c
	$(CC) $(CFLAGS) -Wall -o $@ $< $(shell pkg-config --cflags --libs $(PKGS)) -lm
install: txdesk
	install -Dm755 txdesk $(DESTDIR)/usr/local/bin/txdesk
clean:
	rm -f txdesk
