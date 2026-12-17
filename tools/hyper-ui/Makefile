# Build the two original UI translation units, without packaging a runtime.
ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../../..)
HYPER ?= $(ROOT)/refs/ios-hyper
OUT ?= $(ROOT)/build-state/hyper-apps-f43bf47
REV := f43bf472260f9241f2be44fb9c05bf6f8fc8124a
SRC := $(HYPER)/components
CC := xcrun --sdk iphoneos clang
FLAGS := -target arm64-apple-ios27.0 -fobjc-arc -fblocks

.PHONY: all source
all: $(OUT)/storepages.o $(OUT)/sb_installer.o

source:
	@test "$$(git -C "$(HYPER)" rev-parse HEAD)" = "$(REV)"
	@git -C "$(HYPER)" diff --quiet HEAD -- components/store/storepages.m components/installer/sb_installer.m components/installer/zipread.h
	@mkdir -p "$(OUT)"

$(OUT)/storepages.o: $(SRC)/store/storepages.m Makefile | source
	$(CC) $(FLAGS) -c "$<" -o "$@"

$(OUT)/sb_installer.o: $(SRC)/installer/sb_installer.m $(SRC)/installer/zipread.h Makefile | source
	$(CC) $(FLAGS) -c "$<" -o "$@"
