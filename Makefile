.PHONY: all test test-jsonnet test-jsonnet-reference test-jsonnet-upstream clean asm-seed
all:
	cargo build --locked --release -p magpkg

test-jsonnet:
	cargo build --locked -p magpkg --example jsonnet_probe
	python3 tests/jsonnet.py

# The graph ABI and historical fixtures are pinned together in this revision.
C_REFERENCE_REV := c8258a5b139c942fd31ad4bd5c5683e0bdbed2a5
C_REFERENCE_DIR := build/reference/$(C_REFERENCE_REV)
C_REFERENCE_LIB := $(C_REFERENCE_DIR)/libjsonnet/build/libjsonnet.so
$(C_REFERENCE_LIB):
	mkdir -p $(C_REFERENCE_DIR)
	git archive -o $(C_REFERENCE_DIR)/source.tar $(C_REFERENCE_REV) libjsonnet
	tar -xf $(C_REFERENCE_DIR)/source.tar -C $(C_REFERENCE_DIR)
	$(MAKE) -C $(C_REFERENCE_DIR)/libjsonnet build/libjsonnet.so

test-jsonnet-reference: $(C_REFERENCE_LIB)
	cargo build --locked -p magpkg --example jsonnet_probe
	python3 tests/jsonnet.py --c-library $(C_REFERENCE_LIB)

test-jsonnet-upstream:
	cargo build --locked -p magpkg --example jsonnet_probe
	sh tests/jsonnet-upstream.sh "$(JSONNET_REF)"

test: test-jsonnet
	python3 selfhost/rust/update-inputs.py --check
	cargo test --locked --workspace
	cargo build --locked -p magpkg
	python3 tests/imports.py target/debug/magpkg
	python3 tests/build.py target/debug/magpkg
	python3 tests/install.py target/debug/magpkg
	python3 tests/export.py target/debug/magpkg

clean:
	cargo clean

ZERO_DIR ?= $(HOME)/src/bootstrap3/zero
LISP_SEED ?= $(ZERO_DIR)/lisp/lisp
asm-seed:
	python3 tests/asm_seed.py "$(ZERO_DIR)" "$(LISP_SEED)" build/asm-seed/lisp
