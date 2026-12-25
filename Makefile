CC64 := x86_64-w64-mingw32-gcc
CC32 := i686-w64-mingw32-gcc

LJP_VER := 3.2.2
LJP_DIR := third_party/libjpeg-turbo
CFLAGS := -O2 -Wall -Wextra -Wno-cast-function-type -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -I$(LJP_DIR)/include
LDFLAGS := -shared -static-libgcc -Wl,--kill-at -Wl,--enable-stdcall-fixup
LIBS := -luser32 -lcomctl32 -lole32 -loleaut32 -luuid -lwindowscodecs

SRCS := src/ifcover.c src/config.c src/config_dlg.c src/dib.c src/badge.c \
        src/pdf_handler.c src/zip_reader.c src/archive_handler.c src/mobi_handler.c \
        src/fb2_handler.c src/cad_handler.c src/raw_handler.c src/audio_handler.c \
        src/thumb_handler.c
DEF  := src/ifcover.def

VERSION ?= v1.3.1

.PHONY: all clean x64 x86 deps dist

all: x64 x86

x64: build/ifcover.sph

x86: build/ifcover.spi

deps:
	@mkdir -p $(LJP_DIR)/include $(LJP_DIR)/lib64 $(LJP_DIR)/lib32
	@tmp=$$(mktemp -d); \
	trap 'rm -rf "$$tmp"' EXIT; \
	base="https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/$(LJP_VER)"; \
	curl -fsSL -o "$$tmp/x64.exe" "$$base/libjpeg-turbo-$(LJP_VER)-gcc-x64.exe"; \
	curl -fsSL -o "$$tmp/x86.exe" "$$base/libjpeg-turbo-$(LJP_VER)-gcc-x86.exe"; \
	7z x -y -o"$$tmp/x64" "$$tmp/x64.exe" "include/turbojpeg.h" "lib/libturbojpeg.a" "doc/LICENSE.md" "doc/README.ijg" >/dev/null; \
	7z x -y -o"$$tmp/x86" "$$tmp/x86.exe" "lib/libturbojpeg.a" >/dev/null; \
	cp "$$tmp/x64/include/turbojpeg.h" "$(LJP_DIR)/include/turbojpeg.h"; \
	cp "$$tmp/x64/lib/libturbojpeg.a" "$(LJP_DIR)/lib64/libturbojpeg.a"; \
	cp "$$tmp/x86/lib/libturbojpeg.a" "$(LJP_DIR)/lib32/libturbojpeg.a"; \
	cp "$$tmp/x64/doc/LICENSE.md" "$(LJP_DIR)/LICENSE.md"; \
	cp "$$tmp/x64/doc/README.ijg" "$(LJP_DIR)/README.ijg"

build:
	mkdir -p build

build/ifcover.sph: $(SRCS) $(DEF) $(LJP_DIR)/lib64/libturbojpeg.a | build
	$(CC64) $(CFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(DEF) $(LJP_DIR)/lib64/libturbojpeg.a $(LIBS)
	x86_64-w64-mingw32-strip --strip-unneeded $@

build/ifcover.spi: $(SRCS) $(DEF) $(LJP_DIR)/lib32/libturbojpeg.a | build
	$(CC32) $(CFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(DEF) $(LJP_DIR)/lib32/libturbojpeg.a $(LIBS)
	i686-w64-mingw32-strip --strip-unneeded $@

dist: all
	@mkdir -p dist
	@stage=$$(mktemp -d); \
	trap 'rm -rf "$$stage"' EXIT; \
	mkdir -p "$$stage/third_party/libjpeg-turbo"; \
	cp build/ifcover.sph build/ifcover.spi README.md LICENSE THIRD_PARTY_LICENSES.md "$$stage/"; \
	cp $(LJP_DIR)/LICENSE.md $(LJP_DIR)/README.ijg "$$stage/third_party/libjpeg-turbo/"; \
	rm -f "dist/ifcover-$(VERSION).zip"; \
	(cd "$$stage" && 7z a -tzip -mx=9 "$(CURDIR)/dist/ifcover-$(VERSION).zip" . >/dev/null); \
	echo "Created dist/ifcover-$(VERSION).zip"

clean:
	rm -rf build dist
