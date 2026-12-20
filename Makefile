CC      ?= gcc
CFLAGS  ?= -Wall -Wextra -O2
CFLAGS  += -MMD -MP
INCLUDES = -Iinclude

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

BUILD_DIR = build
BIN_DIR   = bin

TARGET = $(BIN_DIR)/glidefsctl
SRCS   = src/main.c src/cli.c src/util.c src/state.c src/hotspot.c src/share.c \
         src/dashboard.c src/client.c src/deps.c src/network.c
OBJS   = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS))

HOTSPOTCTL_DIR = third_party/hotspotctl
HOTSPOTCTL_BIN = $(HOTSPOTCTL_DIR)/hotspotctl
# hotspotctl is only needed on machines that HOST a hotspot. Client-only
# machines (and mesh-only hosts) can build without the git submodule.
HAVE_HOTSPOTCTL = $(wildcard $(HOTSPOTCTL_DIR)/[Mm]akefile)

.PHONY: all clean install uninstall hotspotctl test

all: $(TARGET) $(if $(HAVE_HOTSPOTCTL),hotspotctl,no-hotspotctl-note)

.PHONY: no-hotspotctl-note
no-hotspotctl-note:
	@echo "note: $(HOTSPOTCTL_DIR) is empty, so hotspotctl was not built."
	@echo "      That's fine for clients and --mesh-only hosts. To host a hotspot run:"
	@echo "        git submodule update --init --recursive && make"

$(TARGET): $(OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $(OBJS)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

# Regenerate the embedded dashboard whenever assets/dashboard.html changes,
# so editing the HTML can never silently leave a stale copy in the binary.
include/dashboard_html.h: assets/dashboard.html
	@echo "GEN  $@"
	@{ echo '#ifndef GLIDEFS_DASHBOARD_HTML_H'; \
	   echo '#define GLIDEFS_DASHBOARD_HTML_H'; \
	   echo '/* generated from assets/dashboard.html by the Makefile - do not edit */'; \
	   echo "static const unsigned int DASHBOARD_HTML_LEN = $$(wc -c < $<);"; \
	   echo 'static const char DASHBOARD_HTML[] = {'; \
	   od -An -v -tu1 $< | sed 's/^ *//; s/  */,/g; s/$$/,/'; \
	   echo '0'; echo '};'; echo '#endif'; } > $@

$(BUILD_DIR)/dashboard.o: include/dashboard_html.h

$(BUILD_DIR) $(BIN_DIR):
	mkdir -p $@

hotspotctl: $(HOTSPOTCTL_BIN) | $(BIN_DIR)
	cp -f $(HOTSPOTCTL_BIN) $(BIN_DIR)/hotspotctl

$(HOTSPOTCTL_BIN):
	$(MAKE) -C $(HOTSPOTCTL_DIR)

test: $(TARGET)
	bash tests/test_runner.sh

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)
	@if [ -n "$(HAVE_HOTSPOTCTL)" ]; then $(MAKE) -C $(HOTSPOTCTL_DIR) clean; fi

install: all
	install -Dm755 $(BIN_DIR)/glidefsctl $(DESTDIR)$(BINDIR)/glidefsctl
	@if [ -x $(BIN_DIR)/hotspotctl ]; then install -Dm755 $(BIN_DIR)/hotspotctl $(DESTDIR)$(BINDIR)/hotspotctl; fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/glidefsctl $(DESTDIR)$(BINDIR)/hotspotctl

-include $(OBJS:.o=.d)
