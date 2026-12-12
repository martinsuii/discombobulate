CXX      ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic
PREFIX   ?= /usr/local

# --fun needs libpng + libjpeg. Without them the tool still builds, it just
# reports that image support is missing. libwebp adds WebP input/output and is
# optional even when the other two are present.
IMGFLAGS :=
IMGLIBS  :=

IMG_PKGS := libpng libjpeg
HAVE_IMG := $(shell pkg-config --exists $(IMG_PKGS) 2>/dev/null && echo 1)
ifeq ($(HAVE_IMG),1)
  IMGFLAGS += -DDISCO_HAS_IMG $(shell pkg-config --cflags $(IMG_PKGS))
  IMGLIBS  += $(shell pkg-config --libs $(IMG_PKGS))
endif

WEBP_PKGS := libwebp
HAVE_WEBP := $(shell pkg-config --exists $(WEBP_PKGS) 2>/dev/null && echo 1)
ifeq ($(HAVE_WEBP),1)
  ifeq ($(HAVE_IMG),1)
    IMGFLAGS += -DDISCO_HAS_WEBP $(shell pkg-config --cflags $(WEBP_PKGS))
    IMGLIBS  += $(shell pkg-config --libs $(WEBP_PKGS))
  endif
endif

CPPFLAGS += $(IMGFLAGS)
LDLIBS   += $(IMGLIBS)

all: discombobulate

discombobulate: discombobulate.cpp corrupt.cpp corrupt.hpp fun.cpp fun.hpp disk.cpp disk.hpp banner.hpp taglines.hpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ discombobulate.cpp corrupt.cpp fun.cpp disk.cpp $(LDLIBS)

install: discombobulate
	install -Dm755 discombobulate $(DESTDIR)$(PREFIX)/bin/discombobulate

clean:
	rm -f discombobulate

.PHONY: all install clean
