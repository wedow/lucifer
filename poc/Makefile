PYTHON ?= python3.14t
OUT ?= build/native-poc
CONFIG = $(PYTHON)-config
INCLUDES := $(shell $(CONFIG) --includes)
EXT := $(shell $(CONFIG) --extension-suffix)
CFLAGS = -O2 -DNDEBUG -fPIC -ffp-contract=off -Wall
shared = $(CC) $(CFLAGS) $(INCLUDES) -shared -o $@ $<
all: $(OUT)/native$(EXT) $(OUT)/_engine$(EXT) $(OUT)/_meter$(EXT)
fixture: $(OUT)/native$(EXT)
$(OUT):
	mkdir -p $@
$(OUT)/native$(EXT): poc/native.c poc/transfer.inc | $(OUT)
	$(shared)
	strip --strip-unneeded $@
$(OUT)/_engine$(EXT): poc/engine.c poc/transfer.inc | $(OUT)
	$(shared) -ldl
$(OUT)/_meter$(EXT): poc/measure.c | $(OUT)
	$(shared)
.PHONY: all fixture
OTHER_CC ?= clang
other: $(OUT)/_other$(EXT)
$(OUT)/_other$(EXT): poc/other.c | $(OUT)
	$(OTHER_CC) $(CFLAGS) $(INCLUDES) -shared -o $@ $<
	strip --strip-unneeded $@
.PHONY: other
