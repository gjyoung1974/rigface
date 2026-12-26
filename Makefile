# Rigface, C++ version.
#
#   make            build everything that can be built (see below)
#   make sim        build/rigface-sim   the simulated radio; no dependencies
#   make gui        build/rigface       the front panel; needs GTK 4 and GStreamer
#   make test       the rigctld, flrig, Hamlib client, DSP, keyer, QMX CAT and spot tests, and that the shared
#                   operating logic builds without GTK; no display or packages needed
#   make check      that, then the front panel's smoke test (needs a display)
#   make sanitize   make test again, built with the address and undefined-behaviour sanitizers
#   make fuzz       the parsers of untrusted input (rigctld and flrig ports, DX cluster, POTA feed, QMX
#                   replies, JSON) fed mutated input under the sanitizers; see tests/fuzz/
#   make hwtest     build/hw_qmx, which tests a real QMX and TRANSMITS (see tests/hw_qmx.cpp)
#   make install    into PREFIX (/usr/local), or DESTDIR/PREFIX for packaging
#   make deb        build/rigface_<version>_<arch>.deb (needs dpkg-dev)
#   make appimage   rigface-<version>-<arch>.AppImage (see packaging/build-appimage.sh)
#   make app        build/Rigface.app, self-contained (macOS; see packaging/build-macapp.sh)
#   make dmg        that, in build/rigface-<version>-macos-<arch>.dmg
#   make windows    build/windows/rigface.exe, cross-compiled here for 64-bit Windows
#   make winzip     that with its DLLs, in build/rigface-<version>-windows-x64.zip
#                   (see "Windows" below and packaging/build-winzip.sh)
#   make wininstaller  that as rigface-<version>-windows-x64-setup.exe (needs NSIS)
#   make clean
#
# Packages needed for the front panel (Debian / Ubuntu / Raspberry Pi OS):
#   sudo apt install g++ make pkg-config libgtk-4-dev libgstreamer1.0-dev
# and on macOS (Xcode command line tools, Homebrew; the last two are for make app):
#   brew install make pkg-config gtk4 gstreamer glib-networking librsvg
#
# Windows. Either on Windows itself, in an MSYS2 UCRT64 shell, where the
# targets above work as they are (winzip in place of deb):
#   pacman -S make zip mingw-w64-ucrt-x86_64-{gcc,pkgconf,gtk4,gstreamer,gst-plugins-base,gst-plugins-good,gst-plugins-bad,glib-networking,librsvg,adwaita-icon-theme}
# (and mingw-w64-ucrt-x86_64-nsis for the installer, -imagemagick for the icon)
# or from Linux, with a cross compiler and MSYS2's builds of the libraries,
# which packaging/fetch-win-sysroot.py downloads (into WIN_SYSROOT):
#   sudo apt install g++-mingw-w64-ucrt64 zstd zip          (nsis for the installer)
#   make windows        (or any other target with CROSS=x86_64-w64-mingw32ucrt-)
# With Wine installed, `make windows-test` runs the unit tests on the result.

# CROSS: the prefix of a cross compiler's programs, e.g. x86_64-w64-mingw32ucrt-
CROSS    ?=
ifneq ($(CROSS),)
  CXX    := $(CROSS)g++
else
  CXX    ?= g++
endif
CXXFLAGS ?= -O2 -g
WARN     := -Wall -Wextra
STD      := -std=c++20
BUILD    := build
PKGS     := gtk4 gstreamer-1.0
PREFIX   ?= /usr/local
DESTDIR  ?=

# The system the programs are for: the compiler says, so that a cross
# compiler's answer is its target's.
MACHINE := $(shell $(CXX) -dumpmachine 2>/dev/null)
ifneq ($(findstring mingw,$(MACHINE)),)
  OS := windows
else ifneq ($(findstring darwin,$(MACHINE)),)
  OS := mac
else
  OS := linux
endif

# Finding a QMX on USB and opening its serial port are the parts written per
# system. (The *_win.cpp files are empty anywhere else, for the iPad app's
# project, which takes every file in src/.)
WIN_ONLY := $(wildcard src/*_win.cpp)
PKG_CONFIG := pkg-config
EXE :=
RUN :=
ifeq ($(OS),mac)
  OS_SKIP := src/qmx_usb_linux.cpp $(WIN_ONLY)
  # the header room is for packaging/macbundle.py, which rewrites the library paths
  OS_LIBS := -framework IOKit -framework CoreAudio -framework CoreFoundation -Wl,-headerpad_max_install_names
else ifeq ($(OS),windows)
  OS_SKIP := src/qmx_usb_linux.cpp src/qmx_usb_mac.cpp src/qmx_serial.cpp
  EXE     := .exe
  # M_PI and its like are not ISO C++, and MinGW's <cmath> keeps to that
  CPPFLAGS += -D_USE_MATH_DEFINES
  SYS_LIBS := -lws2_32 -lwinmm
  # the compiler's own libraries inside the programs: the DLLs shipped
  # alongside are MSYS2's, built with another version of it
  LDFLAGS += -static-libgcc -static-libstdc++
  # -mwindows: no console window behind the panel (main.cpp finds the
  # console again when it was started from one)
  OS_LIBS := $(SYS_LIBS) -lsetupapi -lcfgmgr32 -mwindows
  ifneq ($(CROSS),)
    WIN_SYSROOT ?= $(HOME)/.cache/rigface/win-sysroot
    PKG_CONFIG := env PKG_CONFIG_SYSROOT_DIR=$(WIN_SYSROOT) \
        PKG_CONFIG_LIBDIR=$(WIN_SYSROOT)/ucrt64/lib/pkgconfig:$(WIN_SYSROOT)/ucrt64/share/pkgconfig pkg-config
    # the tests are Windows programs too; the DLLs are found through WINEPATH
    RUN := env WINEDEBUG=-all WINEPATH=$(WIN_SYSROOT)/ucrt64/bin wine
  endif
else
  OS_SKIP := src/qmx_usb_mac.cpp $(WIN_ONLY)
  OS_LIBS :=
endif
SYS_LIBS ?=

SIM_SRC := src/sim_main.cpp src/sim.cpp
GUI_SRC := $(filter-out $(SIM_SRC) $(OS_SKIP),$(wildcard src/*.cpp))
SIM_OBJ := $(SIM_SRC:src/%.cpp=$(BUILD)/%.o)
GUI_OBJ := $(GUI_SRC:src/%.cpp=$(BUILD)/%.o)
RIGFACE := $(BUILD)/rigface$(EXE)
SIM     := $(BUILD)/rigface-sim$(EXE)

# Only the front panel needs GTK and GStreamer: the simulator builds without
# them, so their absence is an error only when the front panel is asked for.
ifneq ($(filter gui check hwtest install deb appimage app dmg winzip wininstaller $(RIGFACE) $(BUILD)/smoke_gui$(EXE) $(BUILD)/hw_qmx$(EXE),$(MAKECMDGOALS))$(if $(MAKECMDGOALS),,$(wildcard src/app.cpp)),)
  MISSING := $(strip $(foreach p,$(PKGS),$(if $(shell $(PKG_CONFIG) --exists $(p) && echo ok),,$(p))))
  ifneq ($(MISSING),)
    $(error Missing development packages for: $(MISSING). See the top of this Makefile)
  endif
endif
PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS) 2>/dev/null)
PKG_LIBS   := $(shell $(PKG_CONFIG) --libs $(PKGS) 2>/dev/null)

# The front panel is only part of the default build once its sources exist.
ifneq ($(wildcard src/app.cpp),)
all: sim gui
else
all: sim
	@echo "Built the simulator only: src/app.cpp does not exist yet, so there is no front panel to build."
endif

sim: $(SIM)
gui: $(RIGFACE) $(SIM)                          # --demo runs the simulator

$(SIM): $(SIM_OBJ)
	$(CXX) $(LDFLAGS) -o $@ $^ $(SYS_LIBS) -pthread

# Windows: the icon and the manifest go into the program itself.
ifeq ($(OS),windows)
RES_OBJ := $(BUILD)/resources.o

# drawn from the SVG when there is something to draw it with (ImageMagick)
$(BUILD)/rigface.ico: packaging/rigface.svg | $(BUILD)
	@im=$$(command -v magick || command -v convert) && $$im -version 2>/dev/null | grep -q ImageMagick && \
	  $$im -background none $< -define icon:auto-resize=256,64,48,32,16 $@ 2>/dev/null \
	  || { echo "no ImageMagick: rigface.exe gets the default icon" >&2; cp /dev/null $@; }

$(RES_OBJ): packaging/windows/rigface.rc packaging/windows/rigface.exe.manifest $(BUILD)/rigface.ico
	$(CROSS)windres $$(test -s $(BUILD)/rigface.ico && echo -DRIGFACE_ICON) \
	    -I$(BUILD) -Ipackaging/windows -O coff -o $@ $<
else
RES_OBJ :=
endif

$(RIGFACE): $(GUI_OBJ) $(RES_OBJ)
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

# The version shown in the window's title and by --version: the tag, or the
# commits since it and the commit's hash (packaging/version.sh). Looked up on
# every build, and written only when it has changed.
$(BUILD)/version.h: FORCE | $(BUILD)
	@echo "#define RIGFACE_VERSION \"$$(packaging/version.sh)\"" > $@.new; \
	  if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

$(BUILD)/app.o: $(BUILD)/version.h
FORCE:

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -I$(BUILD) -Isrc $(PKG_CFLAGS) -pthread -MMD -MP -c -o $@ $<

# The smoke test is the front panel with its own main().
$(BUILD)/smoke_gui$(EXE): $(BUILD)/smoke_gui.o $(filter-out $(BUILD)/main.o,$(GUI_OBJ)) $(SIM)
	$(CXX) $(LDFLAGS) -o $@ $(filter %.o,$^) $(PKG_LIBS) $(OS_LIBS) -pthread -lm

$(BUILD)/smoke_gui.o: tests/smoke_gui.cpp | $(BUILD) $(BUILD)/style_css.h
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) -I$(BUILD) -Isrc $(PKG_CFLAGS) -pthread -MMD -MP -c -o $@ $<

# The rigctld protocol alone: no GTK, GStreamer or display.
$(BUILD)/test_rigctl$(EXE): tests/test_rigctl.cpp src/rigctl.cpp src/radio.cpp src/rigctl.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_rigctl.cpp src/rigctl.cpp src/radio.cpp

# flrig's XML-RPC protocol alone, likewise.
$(BUILD)/test_flrig$(EXE): tests/test_flrig.cpp src/flrig.cpp src/rigctl.cpp src/radio.cpp src/flrig.h src/rigctl.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_flrig.cpp src/flrig.cpp src/rigctl.cpp src/radio.cpp

# The Hamlib backend's rigctld client, against the server above and the panel's receiver.
$(BUILD)/test_hamlib$(EXE): tests/test_hamlib.cpp src/hamlib_ctl.cpp src/rigctl.cpp src/dsp.cpp src/radio.cpp src/hamlib_ctl.h src/rigctl.h src/dsp.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_hamlib.cpp src/hamlib_ctl.cpp src/rigctl.cpp src/dsp.cpp src/radio.cpp -lm

# The noise blanker, noise reduction and transmit DSP alone, likewise.
$(BUILD)/test_dsp$(EXE): tests/test_dsp.cpp src/dsp.cpp src/radio.cpp src/dsp.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_dsp.cpp src/dsp.cpp src/radio.cpp -lm

# The CW keyer's timing alone.
$(BUILD)/test_keyer$(EXE): tests/test_keyer.cpp src/keyer.cpp src/radio.cpp src/keyer.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_keyer.cpp src/keyer.cpp src/radio.cpp $(SYS_LIBS) -pthread

# QMX CAT replies, CW text and menu discovery alone.
$(BUILD)/test_qmx$(EXE): tests/test_qmx.cpp src/qmx_cat.cpp src/qmx_cat.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_qmx.cpp src/qmx_cat.cpp

# DX cluster and POTA spot parsing alone.
$(BUILD)/test_spots$(EXE): tests/test_spots.cpp src/spots.cpp src/json.cpp src/radio.cpp src/spots.h src/json.h src/radio.h | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CXXFLAGS) $(CPPFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_spots.cpp src/spots.cpp src/json.cpp src/radio.cpp

# The operating logic (core.cpp) is shared with the iPad app, so it must not
# need GTK or GStreamer: compiled here with neither on the include path.
$(BUILD)/core_portable.stamp: src/core.cpp $(wildcard src/*.h) | $(BUILD)
	$(CXX) $(STD) $(WARN) $(CPPFLAGS) -Isrc -fsyntax-only src/core.cpp
	@touch $@

TESTS := $(patsubst %,$(BUILD)/test_%$(EXE),rigctl flrig hamlib dsp keyer qmx spots)
test: $(BUILD)/core_portable.stamp $(TESTS)
	$(RUN) $(BUILD)/test_rigctl$(EXE)
	$(RUN) $(BUILD)/test_flrig$(EXE)
	$(RUN) $(BUILD)/test_hamlib$(EXE)
	$(RUN) $(BUILD)/test_dsp$(EXE)
	$(RUN) $(BUILD)/test_keyer$(EXE)
	$(RUN) $(BUILD)/test_qmx$(EXE)
	$(RUN) $(BUILD)/test_spots$(EXE)

check: test $(BUILD)/smoke_gui$(EXE)
	$(RUN) $(BUILD)/smoke_gui$(EXE)

# ---- security testing --------------------------------------------------------
# Memory errors and undefined behaviour stop the program where they happen.
SAN := -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer

# The unit tests once more, in their own directory so the normal build stays as it is.
sanitize:
	$(MAKE) test BUILD=$(BUILD)/san CXXFLAGS="-O1 -g $(SAN)"

# One harness for each kind of input that comes from outside the program
# (tests/fuzz/fuzz_<name>.cpp), with the sources it needs.
FUZZ_rigctl  := src/rigctl.cpp src/radio.cpp
FUZZ_flrig   := src/flrig.cpp src/rigctl.cpp src/radio.cpp
FUZZ_hamlib  := src/hamlib_ctl.cpp src/radio.cpp
FUZZ_json    := src/json.cpp
FUZZ_spots   := src/spots.cpp src/json.cpp src/radio.cpp
FUZZ_qmx_cat := src/qmx_cat.cpp
FUZZ_NAMES   := rigctl flrig hamlib json spots qmx_cat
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
hwtest: $(BUILD)/hw_qmx$(EXE)
	@echo "Built $<. It TRANSMITS: dummy load on, then run it; stages are listed in tests/hw_qmx.cpp"

$(BUILD)/hw_qmx$(EXE): tests/hw_qmx.cpp $(BUILD)/qmx.o $(BUILD)/qmx_cat.o $(filter $(BUILD)/qmx_serial%.o $(BUILD)/qmx_usb_%.o,$(GUI_OBJ)) $(BUILD)/audio.o $(BUILD)/radio.o $(BUILD)/dsp.o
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

# For Windows from here: the same Makefile again with the cross compiler, in
# its own build directory. WIN_CROSS names another compiler.
WIN_CROSS ?= x86_64-w64-mingw32ucrt-
WIN_MAKE   = $(MAKE) CROSS=$(WIN_CROSS) BUILD=$(BUILD)/windows

# Debian 13's g++-mingw-w64-ucrt64 has its libraries without their symbol
# tables, and nothing links against them like that; said here, since the
# linker's own message does not say how little it takes.
windows:
	@lib=$$($(WIN_CROSS)g++ -print-file-name=libstdc++.a) || { \
	  echo "No $(WIN_CROSS)g++: see \"Windows\" at the top of this Makefile"; exit 1; }; \
	$(WIN_CROSS)nm -s "$$lib" 2>/dev/null | grep -q 'Archive index' || { \
	  echo "$$lib has no symbol table (a fault in the distribution's package). Once:"; \
	  echo "  sudo $(WIN_CROSS)ranlib $$(dirname "$$lib")/*.a"; exit 1; }
	packaging/fetch-win-sysroot.py $(WIN_SYSROOT) >/dev/null
	$(WIN_MAKE) gui

windows-test:
	$(WIN_MAKE) test

ifeq ($(OS),windows)
winzip: gui
	BUILD=$(BUILD) WIN_SYSROOT=$(WIN_SYSROOT) OBJDUMP=$(CROSS)objdump packaging/build-winzip.sh

wininstaller: winzip
	BUILD=$(BUILD) packaging/build-wininstaller.sh
else
winzip: windows
	$(WIN_MAKE) winzip

wininstaller: windows
	$(WIN_MAKE) wininstaller
endif

# The iPad and Android apps (ios/, android/), built by Xcode and Gradle.
ipa:
	packaging/build-ipa.sh

apk:
	packaging/build-apk.sh

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)

.PHONY: FORCE all sim gui test check sanitize fuzz hwtest install uninstall deb appimage app dmg windows windows-test winzip wininstaller ipa apk clean
-include $(wildcard $(BUILD)/*.d)
