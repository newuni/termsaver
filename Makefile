CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -Wall -Wextra -Wpedantic
PYTHON  ?= python3
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin

termsaver: termsaver.c
	$(CC) $(CFLAGS) -o $@ $<

test/unit: test/unit.c termsaver.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f termsaver test/unit

test: termsaver test/unit
	./test/unit
	$(PYTHON) test/smoke.py ./termsaver

# Aparte de test: el resultado depende de la carga y de la máquina.
bench: termsaver
	$(PYTHON) test/bench.py ./termsaver

install: termsaver
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 termsaver $(DESTDIR)$(BINDIR)/termsaver

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/termsaver

.PHONY: clean test bench install uninstall
