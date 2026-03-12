CC      = gcc
TARGET  = hep-edit
SRC     = hep-edit.c

GTK_CFLAGS  := $(shell pkg-config --cflags gtk+-3.0 vte-2.91)
GTK_LIBS    := $(shell pkg-config --libs   gtk+-3.0 vte-2.91)

CFLAGS  = -O2 -Wall -Wextra -Wno-unused-parameter $(GTK_CFLAGS)
LIBS    = $(GTK_LIBS)

PREFIX  = /usr/local
BINDIR  = $(PREFIX)/bin

.PHONY: all clean install uninstall check-deps

all: check-deps $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)
	@echo "Built $(TARGET) successfully"

check-deps:
	@pkg-config --exists gtk+-3.0 || \
		(echo "ERROR: GTK3 not found. Run: sudo apt install libgtk-3-dev" && exit 1)
	@pkg-config --exists vte-2.91 || \
		(echo "ERROR: VTE not found. Run: sudo apt install libvte-2.91-dev" && exit 1)
	@echo "Dependencies OK"

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	@echo "Installed to $(DESTDIR)$(BINDIR)/$(TARGET)"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)

clean:
	rm -f $(TARGET)
