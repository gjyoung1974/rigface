# Rigface, C++ version.
#
#   make            build everything that can be built (see below)
#   make sim        build/rigface-sim   the simulated radio; no dependencies
#   make gui        build/rigface       the front panel; needs GTK 4 and GStreamer
#   make test       the rigctld, DSP, keyer, QMX CAT and spot tests, and that the shared
#                   operating logic builds without GTK; no display or packages needed
#   make check      that, then the front panel's smoke test (needs a display)
#   make sanitize   make test again, built with the address and undefined-behaviour sanitizers
#   make fuzz       the parsers of untrusted input (rigctld port, DX cluster, POTA feed, QMX
#                   replies, JSON) fed mutated input under the sanitizers; see tests/fuzz/
#   make hwtest     build/hw_qmx, which tests a real QMX and TRANSMITS (see tests/hw_qmx.cpp)
#   make install    into PREFIX (/usr/local), or DESTDIR/PREFIX for packaging
#   make deb        build/rigface_<version>_<arch>.deb (needs dpkg-dev)
#   make appimage   rigface-<version>-<arch>.AppImage (see packaging/build-appimage.sh)
#   make app        build/Rigface.app, self-contained (macOS; see packaging/build-macapp.sh)
#   make dmg        that, in build/rigface-<version>-macos-<arch>.dmg
#   make clean
#
# Packages needed for the front panel (Debian / Ubuntu / Raspberry Pi OS):
#   sudo apt install g++ make pkg-config libgtk-4-dev libgstreamer1.0-dev
# and on macOS (Xcode command line tools, Homebrew; the last two are for make app):
#   brew install make pkg-config gtk4 gstreamer glib-networking librsvg

CXX      ?= g++
CXXFLAGS ?= -O2 -g
WARN     := -Wall -Wextra
STD      := -std=c++20
BUILD    := build
PKGS     := gtk4 gstreamer-1.0
PREFIX   ?= /usr/local
DESTDIR  ?=

# Finding a QMX on USB is the one part written per system.
ifeq ($(shell uname -s),Darwin)
  OS_SKIP := src/qmx_usb_linux.cpp
  # the header room is for packaging/macbundle.py, which rewrites the library paths
  OS_LIBS := -framework IOKit -framework CoreAudio -framework CoreFoundation -Wl,-headerpad_max_install_names
else
  OS_SKIP := src/qmx_usb_mac.cpp
  OS_LIBS :=
endif

SIM_SRC := src/sim_main.cpp src/sim.cpp
GUI_SRC := $(filter-out $(SIM_SRC) $(OS_SKIP),$(wildcard src/*.cpp))
SIM_OBJ := $(SIM_SRC:src/%.cpp=$(BUILD)/%.o)
GUI_OBJ := $(GUI_SRC:src/%.cpp=$(BUILD)/%.o)

# Only the front panel needs GTK and GStreamer: the simulator builds without
# them, so their absence is an error only when the front panel is asked for.
ifneq ($(filter gui check hwtest install deb appimage app dmg $(BUILD)/rigface $(BUILD)/smoke_gui $(BUILD)/hw_qmx,$(MAKECMDGOALS))$(if $(MAKECMDGOALS),,$(wildcard src/app.cpp)),)
  MISSING := $(strip $(foreach p,$(PKGS),$(if $(shell pkg-config --exists $(p) && echo ok),,$(p))))
  ifneq ($(MISSING),)
    $(error Missing development packages for: $(MISSING). See the top of this Makefile)
  endif
endif
PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS) 2>/dev/null)
PKG_LIBS   := $(shell pkg-config --libs $(PKGS) 2>/dev/null)

# The front panel is only part of the default build once its sources exist.
ifneq ($(wildcard src/app.cpp),)
all: sim gui
else
all: sim
	@echo "Built the simulator only: src/app.cpp does not exist yet, so there is no front panel to build."
endif

sim: $(BUILD)/rigface-sim
gui: $(BUILD)/rigface $(BUILD)/rigface-sim      # --demo runs the simulator

$(BUILD)/rigface-sim: $(SIM_OBJ)
	$(CXX) $(LDFLAGS) -o $@ $^ -pthread

$(BUILD)/rigface: $(GUI_OBJ)
	@if [ ! -f src/app.cpp ]; then \
	  echo "error: src/app.cpp is missing (app.h declares run_app but nothing defines it, and there is no main)"; \
	  exit 1; fi
	$(CXX) $(LDFLAGS) -o $@ $^ $(PKG_LIBS) $(OS_LIBS) -pthread -lm

# style.css is compiled into the program through this generated header.
$(BUILD)/style_css.h: src/style_css.h.in src/style.css | $(BUILD)
	awk 'NR == FNR { css = css $$0 "\n"; next } \
	     { i = index($$0, "@RIGFACE_STYLE_CSS@"); \
	       if (i) print substr($$0, 1, i - 1) css substr($$0, i + 19); else print }' \
	    src/style.css src/style_css.h.in > $@

$(GUI_OBJ): | $(BUILD)/style_css.h

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -I$(BUILD) -Isrc $(PKG_CFLAGS) -pthread -MMD -MP -c -o $@ $<

# The smoke test is the front panel with its own main().
$(BUILD)/smoke_gui: $(BUILD)/smoke_gui.o $(filter-out $(BUILD)/main.o,$(GUI_OBJ)) $(BUILD)/rigface-sim
	$(CXX) $(LDFLAGS) -o $@ $(filter %.o,$^) $(PKG_LIBS) $(OS_LIBS) -pthread -lm

$(BUILD)/smoke_gui.o: tests/smoke_gui.cpp | $(BUILD) $(BUILD)/style_css.h
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -I$(BUILD) -Isrc $(PKG_CFLAGS) -pthread -MMD -MP -c -o $@ $<

# The rigctld protocol alone: no GTK, GStreamer or display.
$(BUILD)/test_rigctl: tests/test_rigctl.cpp src/rigctl.cpp src/radio.cpp src/rigctl.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -Isrc -o $@ tests/test_rigctl.cpp src/rigctl.cpp src/radio.cpp

# The noise blanker, noise reduction and transmit DSP alone, likewise.
$(BUILD)/test_dsp: tests/test_dsp.cpp src/dsp.cpp src/radio.cpp src/dsp.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -Isrc -o $@ tests/test_dsp.cpp src/dsp.cpp src/radio.cpp -lm

# The CW keyer's timing alone.
$(BUILD)/test_keyer: tests/test_keyer.cpp src/keyer.cpp src/radio.cpp src/keyer.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -Isrc -o $@ tests/test_keyer.cpp src/keyer.cpp src/radio.cpp -pthread

# QMX CAT replies, CW text and menu discovery alone.
$(BUILD)/test_qmx: tests/test_qmx.cpp src/qmx_cat.cpp src/qmx_cat.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -Isrc -o $@ tests/test_qmx.cpp src/qmx_cat.cpp

# DX cluster and POTA spot parsing alone.
$(BUILD)/test_spots: tests/test_spots.cpp src/spots.cpp src/json.cpp src/radio.cpp src/spots.h src/json.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -Isrc -o $@ tests/test_spots.cpp src/spots.cpp src/json.cpp src/radio.cpp

# The operating logic (core.cpp) is shared with the iPad app, so it must not
# need GTK or GStreamer: compiled here with neither on the include path.
$(BUILD)/core_portable.stamp: src/core.cpp $(wildcard src/*.h) | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CPPFLAGS) -Isrc -fsyntax-only src/core.cpp
	@touch $@

test: $(BUILD)/core_portable.stamp $(BUILD)/test_rigctl $(BUILD)/test_dsp $(BUILD)/test_keyer $(BUILD)/test_qmx $(BUILD)/test_spots
	$(BUILD)/test_rigctl
	$(BUILD)/test_dsp
	$(BUILD)/test_keyer
	$(BUILD)/test_qmx
	$(BUILD)/test_spots

check: test $(BUILD)/smoke_gui
	$(BUILD)/smoke_gui

# ---- security testing --------------------------------------------------------
# Memory errors and undefined behaviour stop the program where they happen.
SAN := -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer

# The unit tests once more, in their own directory so the normal build stays as it is.
sanitize:
	$(MAKE) test BUILD=$(BUILD)/san CXXFLAGS="-O1 -g $(SAN)"

# One harness for each kind of input that comes from outside the program
# (tests/fuzz/fuzz_<name>.cpp), with the sources it needs.
FUZZ_rigctl  := src/rigctl.cpp src/radio.cpp
FUZZ_json    := src/json.cpp
FUZZ_spots   := src/spots.cpp src/json.cpp src/radio.cpp
FUZZ_qmx_cat := src/qmx_cat.cpp
FUZZ_NAMES   := rigctl json spots qmx_cat
FUZZ_BINS    := $(FUZZ_NAMES:%=$(BUILD)/fuzz/fuzz_%)

# standalone: tests/fuzz/standalone.cpp replays the corpus and mutates it at
#             random; any compiler. FUZZ_RUNS mutations for each harness.
# libfuzzer:  coverage-guided, for FUZZ_TIME seconds each; needs a clang that
#             has libFuzzer (not Apple's): make fuzz CXX=clang++ FUZZ_ENGINE=libfuzzer
FUZZ_ENGINE ?= standalone
FUZZ_RUNS   ?= 200000
FUZZ_TIME   ?= 60
ifeq ($(FUZZ_ENGINE),libfuzzer)
  FUZZ_DRIVER :=
  FUZZ_SAN    := -fsanitize=fuzzer $(SAN)
  # what it finds worth keeping goes to build/, the seeds are only read
  fuzz_run = mkdir -p $(BUILD)/fuzz/corpus/$(1) && cd $(BUILD)/fuzz && \
             ./fuzz_$(1) -max_total_time=$(FUZZ_TIME) -timeout=10 -rss_limit_mb=2048 -max_len=16384 \
               -print_final_stats=1 corpus/$(1) $(CURDIR)/tests/fuzz/corpus/$(1)
else
  FUZZ_DRIVER := tests/fuzz/standalone.cpp
  FUZZ_SAN    := $(SAN)
  fuzz_run = cd $(BUILD)/fuzz && ./fuzz_$(1) -runs=$(FUZZ_RUNS) -timeout=10 $(CURDIR)/tests/fuzz/corpus/$(1)
endif

define FUZZ_RULE
$(BUILD)/fuzz/fuzz_$(1): tests/fuzz/fuzz_$(1).cpp $$(FUZZ_$(1)) $(FUZZ_DRIVER) tests/fuzz/fuzz.h $(wildcard src/*.h) | $(BUILD)/fuzz
	$$(CXX) $$(STD) $$(WARN) -O1 -g $$(FUZZ_SAN) $$(CPPFLAGS) -Isrc -o $$@ tests/fuzz/fuzz_$(1).cpp $$(FUZZ_$(1)) $(FUZZ_DRIVER) -lm
endef
$(foreach f,$(FUZZ_NAMES),$(eval $(call FUZZ_RULE,$(f))))

# A failing input is left in build/fuzz/ as crash-*; run it again with
#   build/fuzz/fuzz_<name> build/fuzz/crash-<...>
fuzz: $(FUZZ_BINS)
	@set -e; for f in $(FUZZ_NAMES); do echo "== fuzz_$$f"; ( $(call fuzz_run,$$f) ); done

$(BUILD)/fuzz:
	mkdir -p $@

# A real QMX on a dummy load: built here, run by hand (it transmits). The
# front panel's own hardware test is tests/hw_gui.py, and tests/hw_hpsdr.py
# for a Radioberry or other HPSDR radio.
hwtest: $(BUILD)/hw_qmx
	@echo "Built $<. It TRANSMITS: dummy load on, then run it; stages are listed in tests/hw_qmx.cpp"

$(BUILD)/hw_qmx: tests/hw_qmx.cpp $(BUILD)/qmx.o $(BUILD)/qmx_serial.o $(BUILD)/qmx_cat.o $(filter $(BUILD)/qmx_usb_%.o,$(GUI_OBJ)) $(BUILD)/audio.o $(BUILD)/radio.o $(BUILD)/dsp.o
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -I$(BUILD) -Isrc $(PKG_CFLAGS) $(LDFLAGS) -o $@ $^ $(PKG_LIBS) $(OS_LIBS) -pthread -lm

# --demo finds rigface-sim next to rigface, so both go in the same directory.
install: gui
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/applications \
	    $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps $(DESTDIR)$(PREFIX)/share/doc/rigface
	install -m755 $(BUILD)/rigface $(DESTDIR)$(PREFIX)/bin/rigface
	install -m755 $(BUILD)/rigface-sim $(DESTDIR)$(PREFIX)/bin/rigface-sim
	install -m644 packaging/rigface.desktop $(DESTDIR)$(PREFIX)/share/applications/io.github.rigface.desktop
	install -m644 packaging/rigface.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/io.github.rigface.svg
	install -m644 README.md $(DESTDIR)$(PREFIX)/share/doc/rigface/README.md

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/rigface $(DESTDIR)$(PREFIX)/bin/rigface-sim \
	      $(DESTDIR)$(PREFIX)/share/applications/io.github.rigface.desktop \
	      $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/io.github.rigface.svg
	rm -rf $(DESTDIR)$(PREFIX)/share/doc/rigface

deb: gui
	packaging/build-deb.sh

appimage: gui
	packaging/build-appimage.sh

app: gui
	packaging/build-macapp.sh

dmg: gui
	packaging/build-macapp.sh --dmg

# The iPad and Android apps (ios/, android/), built by Xcode and Gradle.
ipa:
	packaging/build-ipa.sh

apk:
	packaging/build-apk.sh

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)

.PHONY: all sim gui test check sanitize fuzz hwtest install uninstall deb appimage app dmg ipa apk clean
-include $(wildcard $(BUILD)/*.d)
