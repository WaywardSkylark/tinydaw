VERSION := $(shell cat VERSION)
# build the files side by side unless told otherwise (make -j1)
MAKEFLAGS += -j$(shell nproc 2>/dev/null || echo 4)
CC      ?= cc
CXX     ?= c++
CFLAGS  ?= -O2 -g
CXXFLAGS ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -Ithird_party/vst3
PKGS     = sdl2 SDL2_ttf sndfile samplerate
# MIDI input uses the ALSA sequencer when its headers are installed
ifeq ($(shell pkg-config --exists alsa && echo yes),yes)
PKGS    += alsa
CFLAGS  += -DHAVE_ALSA
endif
CFLAGS  += $(shell pkg-config --cflags $(PKGS))
LDLIBS   = $(shell pkg-config --libs $(PKGS)) -lm -lpthread -ldl
CFLAGS  += -DTINYDAW_VERSION='"$(VERSION)"'
VERNUM   = $(subst ., ,$(VERSION))

SRC = src/arrange.c src/audio_io.c src/canvas.c src/console.c src/workspace.c src/workspace_presets.c src/drums_ui.c src/edit_input.c src/editor.c src/files.c src/history.c src/inspector.c src/live.c src/main.c src/panels.c src/roll.c src/selftest.c src/session.c src/synth_panel.c src/theory_ui.c src/ui_core.c src/visual.c src/audio.c src/fx.c src/analysis.c src/scenes.c src/theory.c src/project.c src/midi.c src/midi_out.c src/sf.c src/sf2.c src/sfz.c src/sf_instrument.c src/recovery.c src/tuning.c src/synth.c src/voice.c src/midifile.c src/loudness.c src/harmony.c src/parts.c src/bend.c src/plugin.c src/protected.c src/plugin_host.c src/prot_platform.c src/plug_clap.c src/plug_vst3.c src/stress.c
HDR = src/daw.h src/theory.h src/midi.h src/midi_out.h src/sf.h src/tuning.h src/scenes.h src/midifile.h src/ui.h src/workspace.h src/workspace_presets.h src/plugin.h src/plugin_impl.h src/protected.h src/recovery.h src/world_bridge.h

# Checked builds, each in a folder of its own: make TRACE=1 checks every plugin call against
# docs/plugin-contract.md; make SAN=realtime or SAN=thread builds with clang's sanitizers.
OBJDIR = build
EXE = tinydaw
ifeq ($(TRACE),1)
CFLAGS  += -DPLUG_TRACE
OBJDIR   = build-trace
EXE      = tinydaw-trace
endif
# make FUZZ=1 fuzz: libFuzzer (with AddressSanitizer and UBSan) on the project loader's plugin-state paths
ifeq ($(FUZZ),1)
SAN      = fuzzer-no-link,address,undefined
endif
ifneq ($(SAN),)
CC       = clang
CXX      = clang++
CFLAGS  += -fsanitize=$(SAN) -fno-omit-frame-pointer -Wno-function-effects
CXXFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
LDLIBS  += -fsanitize=$(SAN)
OBJDIR   = build-$(SAN)
EXE      = tinydaw-$(SAN)
endif
ifeq ($(FUZZ),1)
OBJDIR   = build-fuzz
EXE      = build-fuzz/fuzz-project
endif

# WORLD (third_party/world) is vendored source: no download and no test dependency.  It and the
# C++ bridge are compiled into objects of their own and linked into the program.
OBJ = $(SRC:src/%.c=$(OBJDIR)/%.o)
WORLD_SRC = third_party/world/src/common.cpp third_party/world/src/fft.cpp \
            third_party/world/src/matlabfunctions.cpp third_party/world/src/dio.cpp third_party/world/src/harvest.cpp \
            third_party/world/src/stonemask.cpp third_party/world/src/cheaptrick.cpp \
            third_party/world/src/d4c.cpp third_party/world/src/synthesis.cpp
WORLD_HDR = $(wildcard third_party/world/src/world/*.h)
WORLD_OBJ = $(WORLD_SRC:third_party/world/src/%.cpp=$(OBJDIR)/world/%.o) $(OBJDIR)/world_bridge.o
OBJ += $(WORLD_OBJ)

TEST_VST3 = build/tinydaw-test.vst3/Contents/x86_64-linux/tinydaw-test.so

ifeq ($(FUZZ),1)
fuzz: $(EXE)
$(EXE): $(filter-out $(OBJDIR)/main.o,$(OBJ)) tests/fuzz-project.c build/tinydaw-test.clap $(TEST_VST3)
	$(CC) $(CFLAGS) -fsanitize=fuzzer -Isrc -o $@ tests/fuzz-project.c $(filter-out $(OBJDIR)/main.o,$(OBJ)) $(LDLIBS) -lstdc++ -fsanitize=fuzzer
else
$(EXE): $(OBJ) build/tinydaw-test.clap $(TEST_VST3) build/tinydaw-crash.clap build/tinydaw-hang.clap build/tinydaw-protected.clap
	$(CXX) $(CXXFLAGS) -static-libstdc++ -o $@ $(OBJ) $(LDLIBS)
endif

# a tiny CLAP plugin (a gain) that the self-test hosts
build/tinydaw-protected.clap: tests/test-protected.c | build
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -shared -fPIC -o $@ $<

build/tinydaw-test.clap: tests/test-plugin.c | build
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -Ithird_party/vst3 -shared -fPIC -o $@ $<

# and two that misbehave while scanned (a crash, a hang)
build/tinydaw-crash.clap: tests/test-bad.c | build
	$(CC) -O0 -std=gnu11 -Ithird_party/clap/include -shared -fPIC -o $@ $<
build/tinydaw-hang.clap: tests/test-bad.c | build
	$(CC) -O0 -std=gnu11 -DHANG -Ithird_party/clap/include -shared -fPIC -o $@ $<

# and a VST3 one, as a bundle
$(TEST_VST3): tests/test-vst3.c | build
	mkdir -p $(dir $@)
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/vst3 -shared -fPIC -fvisibility=hidden -o $@ $< -lm

# the live Synth's CPU cost: 16 voices of every preset (a developer's measure; see tests/bench-synth.c)
bench-synth: tests/bench-synth.c src/synth.c src/daw.h | build
	$(CC) -O3 -std=gnu11 -I src -o build/bench-synth tests/bench-synth.c src/synth.c src/tuning.c -lm
	./build/bench-synth

bench-sf2: tests/bench-sf2.c src/sf.c src/sf2.c src/sf.h | build
	$(CC) -O3 -std=gnu11 -I src -o build/bench-sf2 tests/bench-sf2.c src/sf.c src/sf2.c src/tuning.c -lm
	./build/bench-sf2

# each file compiled on its own: make -j builds them side by side, and an edit rebuilds only its file
$(OBJDIR)/%.o: src/%.c $(HDR) src/plug_trace.h src/compat.h VERSION | $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

# the self-test is one long function: optimizing it hard only makes it slow to build
$(OBJDIR)/selftest.o: CFLAGS += -O1
# the synth's per-sample loop gains from -O3
$(OBJDIR)/synth.o: CFLAGS += -O3

# WORLD and its C bridge are C++; compile them once each (the vendored code keeps its own warnings)
$(OBJDIR)/world/%.o: third_party/world/src/%.cpp $(WORLD_HDR) | $(OBJDIR)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -std=c++11 -Ithird_party/world/src -c -o $@ $<

$(OBJDIR)/world_bridge.o: src/world_bridge.cpp src/world_bridge.h $(WORLD_HDR) | $(OBJDIR)
	$(CXX) $(CXXFLAGS) -std=c++11 -Wall -Wextra -Ithird_party/world/src -c -o $@ $<

$(OBJDIR):
	mkdir -p $@
ifneq ($(OBJDIR),build)
build:
	mkdir -p build
endif

clean:
	rm -rf tinydaw tinydaw-trace tinydaw-realtime tinydaw-thread build build-trace build-realtime build-thread build-fuzz win/build

.PHONY: clean

# ---- Windows, cross-compiled with llvm-mingw against MSYS2's libraries (see win/README.md)
# The 8 MB stack: the self-test is one function with about 1 MB of locals, and Windows gives 1 MB by default.
LLVM_MINGW ?= $(HOME)/.local/opt/llvm-mingw
WINCC     = $(LLVM_MINGW)/bin/x86_64-w64-mingw32-clang
WINCXX    = $(LLVM_MINGW)/bin/x86_64-w64-mingw32-clang++
WINRC     = $(LLVM_MINGW)/bin/x86_64-w64-mingw32-windres
WINROOT   = win/sysroot/clang64
WINPC     = PKG_CONFIG_LIBDIR=$(WINROOT)/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$(CURDIR)/win/sysroot pkg-config
WINPKGS   = sdl2 SDL2_ttf sndfile samplerate
WORLD_WIN_OBJ = $(WORLD_SRC:third_party/world/src/%.cpp=win/build/world/%.o) win/build/world_bridge.o

WIN_TEST_VST3 = win/build/tinydaw-test.vst3/Contents/x86_64-win/tinydaw-test.vst3

# the Windows build's self-test on a real Windows PC over SSH (WINTEST_HOST, default lenovo): see win/test-on-windows.sh
windows-test: windows
	win/test-on-windows.sh

windows: win/build/tinydaw.exe win/build/tinydaw-test.clap $(WIN_TEST_VST3) win/build/tinydaw-crash.clap win/build/tinydaw-hang.clap win/build/tinydaw-protected.clap

win/build/tinydaw-protected.clap: tests/test-protected.c
	mkdir -p win/build
	$(WINCC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -shared -o $@ $<

win/build/tinydaw-crash.clap: tests/test-bad.c
	mkdir -p win/build
	$(WINCC) -O0 -std=gnu11 -Ithird_party/clap/include -shared -o $@ $<
win/build/tinydaw-hang.clap: tests/test-bad.c
	mkdir -p win/build
	$(WINCC) -O0 -std=gnu11 -DHANG -Ithird_party/clap/include -shared -o $@ $<

$(WIN_TEST_VST3): tests/test-vst3.c
	mkdir -p $(dir $@)
	$(WINCC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/vst3 -shared -o $@ $<

win/build/tinydaw-test.clap: tests/test-plugin.c
	mkdir -p win/build
	$(WINCC) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -Ithird_party/vst3 -shared -o $@ $<

win/build/world/%.o: third_party/world/src/%.cpp $(WORLD_HDR)
	@mkdir -p $(dir $@)
	$(WINCXX) -O2 -std=c++11 -Ithird_party/world/src -c -o $@ $<

win/build/world_bridge.o: src/world_bridge.cpp src/world_bridge.h $(WORLD_HDR)
	@mkdir -p $(dir $@)
	$(WINCXX) -O2 -std=c++11 -Wall -Wextra -Ithird_party/world/src -c -o $@ $<

win/build/tinydaw.exe: $(SRC) $(HDR) src/compat.h VERSION win/tinydaw.rc win/tinydaw.manifest win/tinydaw.ico $(WORLD_WIN_OBJ)
	@test -d $(WINROOT) || { echo "run: python3 -I win/fetch-deps.py"; exit 1; }
	mkdir -p win/build
	$(WINRC) -I win -DVER_STR='\"$(VERSION)\"' -DVER_MAJ=$(word 1,$(VERNUM)) -DVER_MIN=$(word 2,$(VERNUM)) \
	    -DVER_PAT=$(word 3,$(VERNUM)) win/tinydaw.rc -O coff -o win/build/resources.o
	$(WINCXX) -O2 -std=gnu11 -Wall -Wextra -Ithird_party/clap/include -Ithird_party/vst3 -DTINYDAW_VERSION='"$(VERSION)"' $(shell $(WINPC) --cflags $(WINPKGS)) \
	    -o $@ -x c $(SRC) -x none win/build/resources.o $(WORLD_WIN_OBJ) $(shell $(WINPC) --libs $(WINPKGS)) -Wl,-Bstatic -lc++ -lunwind -Wl,-Bdynamic -lwinmm -lcomdlg32 -ladvapi32 -mwindows -Wl,--stack,8388608

dist-windows: windows
	python3 -I win/package.py $(VERSION)

test-protected: $(EXE) build/tinydaw-protected.clap
	CLAP_PATH=$(CURDIR)/build ./tests/test-protected.sh

.PHONY: windows dist-windows windows-test test-protected
