# Build in the MSYS2 UCRT64 shell:
#   pacman -S --needed mingw-w64-ucrt-x86_64-gcc make \
#                      mingw-w64-ucrt-x86_64-zstd mingw-w64-ucrt-x86_64-zlib
#   make
# Produces:
#   vmaextract-gui.exe   Win32 GUI
#   vmaextract.exe       command line version
#
# zstd and zlib are linked statically, so the .exe files still need no DLLs.
# On Linux (libzstd-dev, zlib1g-dev), "make cli" builds the command line version only.

CXX      ?= g++
WINDRES  ?= windres
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
CORE     := src/vma.cpp src/md5.cpp
HDRS     := src/vma.hpp src/md5.hpp
LDFLAGS  ?=
COMPRESS := -lzstd -lz
RES      := res/vmaextract.rc res/vmaextract.manifest res/vmaextract-app.ico

ifeq ($(OS),Windows_NT)
all: vmaextract-gui.exe vmaextract.exe
else
all: cli
endif

res/gui.o: $(RES)
	$(WINDRES) -I res -O coff -i res/vmaextract.rc -o $@

res/cli.o: $(RES)
	$(WINDRES) -I res -DVMAX_CLI -O coff -i res/vmaextract.rc -o $@

vmaextract-gui.exe: $(CORE) src/gui_win32.cpp res/gui.o $(HDRS)
	$(CXX) $(CXXFLAGS) -D_WIN32_WINNT=0x0A00 -municode -mwindows -static -o $@ \
		$(CORE) src/gui_win32.cpp res/gui.o $(LDFLAGS) $(COMPRESS) \
		-lcomctl32 -lole32 -luuid -lshell32 -ldwmapi -luxtheme

vmaextract.exe: $(CORE) src/main_cli.cpp res/cli.o $(HDRS)
	$(CXX) $(CXXFLAGS) -municode -static -o $@ $(CORE) src/main_cli.cpp res/cli.o $(LDFLAGS) $(COMPRESS)

cli: vmaextract

vmaextract: $(CORE) src/main_cli.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -o $@ $(CORE) src/main_cli.cpp $(LDFLAGS) $(COMPRESS)

clean:
	rm -f vmaextract vmaextract.exe vmaextract-gui.exe res/gui.o res/cli.o

.PHONY: all cli clean
