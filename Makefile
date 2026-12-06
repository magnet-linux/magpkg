CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra
CPPFLAGS += -D_GNU_SOURCE -Ilibmagpkg/include -Ilibmagpkg -Ilibjsonnet/include -Ilibjsonnet/vendor/rhash $(shell $(PKG_CONFIG) --cflags libcurl libarchive sqlite3)
LDLIBS += $(shell $(PKG_CONFIG) --libs libcurl libarchive sqlite3) -lm
OBJECTS = $(patsubst %.c,build/%.o,$(wildcard libmagpkg/*.c))
.PHONY: all test clean FORCE
all: build/magpkg
libjsonnet/build/libjsonnet.a: FORCE
	$(MAKE) -C libjsonnet build/libjsonnet.a
build/libmagpkg.a: $(OBJECTS)
	$(AR) rcs $@ $^
build/magpkg: build/cmd/magpkg.o build/cmd/evaluate.o build/libmagpkg.a libjsonnet/build/libjsonnet.a
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
build/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
test: all
	python3 tests/imports.py build/magpkg
	python3 tests/build.py build/magpkg
	python3 tests/install.py build/magpkg
	python3 tests/export.py build/magpkg
	python3 tests/venv.py build/magpkg
clean:
	$(RM) -r build
-include $(OBJECTS:.o=.d) build/cmd/magpkg.d build/cmd/evaluate.d

ZERO_DIR ?= $(HOME)/src/bootstrap3/zero
LISP_SEED ?= $(ZERO_DIR)/lisp/lisp
.PHONY: asm-seed
asm-seed:
	python3 tests/asm_seed.py "$(ZERO_DIR)" "$(LISP_SEED)" build/asm-seed/lisp
