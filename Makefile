CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wpedantic
PYTHON  ?= python3
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin

termsaver: termsaver.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f termsaver

test: termsaver
	$(PYTHON) test/smoke.py ./termsaver

install: termsaver
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 termsaver $(DESTDIR)$(BINDIR)/termsaver

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/termsaver

.PHONY: clean test install uninstall
