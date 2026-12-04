CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -g
BUILD ?= build
CPPFLAGS += -Iinclude -Isrc -I$(BUILD) -Ivendor/rhash -Ivendor/tinygc -Ivendor/yyjson -Ivendor/libyaml
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -DYAML_VERSION_MAJOR=0 -DYAML_VERSION_MINOR=2 -DYAML_VERSION_PATCH=5 -DYAML_VERSION_STRING='"0.2.5"'
CFLAGS += -std=c11 -fPIC
LDLIBS += -lm
SRC = $(wildcard src/*.c) $(wildcard vendor/rhash/*.c) vendor/tinygc/tinygc.c vendor/yyjson/yyjson.c $(wildcard vendor/libyaml/*.c)
OBJ = $(patsubst %.c,$(BUILD)/%.o,$(SRC))

.PHONY: all clean test conformance fuzz fuzz-smoke
all: $(BUILD)/jsonnet $(BUILD)/libjsonnet.a $(BUILD)/libjsonnet.so
$(BUILD)/std.inc: stdlib/std.jsonnet
	@mkdir -p $(@D)
	od -An -v -tu1 $< | awk '{ for (i=1;i<=NF;i++) printf "%s,",$$i; print "" }' > $@.tmp
	mv $@.tmp $@
$(BUILD)/src/stdlib.o: $(BUILD)/std.inc
$(BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@
$(BUILD)/libjsonnet.a: $(OBJ)
	$(RM) $@
	$(AR) rcs $@ $^
$(BUILD)/libjsonnet.so: $(OBJ) exports.map
	$(CC) $(LDFLAGS) -shared -Wl,--version-script=exports.map -o $@ $(OBJ) $(LDLIBS)
$(BUILD)/jsonnet: $(BUILD)/cmd/jsonnet.o $(BUILD)/libjsonnet.a
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
$(BUILD)/test: $(BUILD)/tests/test.o $(BUILD)/libjsonnet.a
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)
test: $(BUILD)/test $(BUILD)/libjsonnet.so
	$(BUILD)/test
	python3 tests/bootstrap.py $(BUILD)/libjsonnet.so
conformance: $(BUILD)/jsonnet
	tests/conformance.sh "$(abspath $(BUILD)/jsonnet)" "$(JSONNET_REF)"
clean:
	$(RM) -r $(BUILD)
-include $(OBJ:.o=.d) $(BUILD)/cmd/jsonnet.d $(BUILD)/tests/test.d

FUZZ_CC ?= clang
FUZZ_BUILD = $(BUILD)/fuzzing
FUZZ_FLAGS = -O1 -g -std=c11 -fno-omit-frame-pointer -fsanitize-address-use-after-return=never -fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=all
fuzz:
	$(MAKE) CC="$(FUZZ_CC)" BUILD="$(FUZZ_BUILD)" CFLAGS="$(FUZZ_FLAGS)" "$(FUZZ_BUILD)/libjsonnet.a" "$(FUZZ_BUILD)/fuzz/fuzz.o" "$(FUZZ_BUILD)/fuzz/graph.o"
	$(FUZZ_CC) -fsanitize=fuzzer,address,undefined -o "$(FUZZ_BUILD)/fuzz-jsonnet" "$(FUZZ_BUILD)/fuzz/fuzz.o" "$(FUZZ_BUILD)/libjsonnet.a" -lm
	$(FUZZ_CC) -fsanitize=fuzzer,address,undefined -o "$(FUZZ_BUILD)/fuzz-graph" "$(FUZZ_BUILD)/fuzz/graph.o" "$(FUZZ_BUILD)/libjsonnet.a" -lm
fuzz-smoke: fuzz
	@mkdir -p "$(FUZZ_BUILD)/corpus"
	"$(FUZZ_BUILD)/fuzz-jsonnet" -runs=1000 -max_len=1024 -artifact_prefix="$(FUZZ_BUILD)/" "$(FUZZ_BUILD)/corpus" fuzz/seeds
	@mkdir -p "$(FUZZ_BUILD)/graphs"
	"$(FUZZ_BUILD)/fuzz-graph" -runs=1000 -max_len=8 -artifact_prefix="$(FUZZ_BUILD)/" "$(FUZZ_BUILD)/graphs"
