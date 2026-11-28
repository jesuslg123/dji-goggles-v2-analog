# Host build (macOS/Linux). The DSP build needs the CEVA toolchain; see hal/pigeon_hal.h.
CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Wconversion -Wno-sign-conversion
CPPFLAGS += -Iinclude -Isrc

LIB_SRC = src/fm_demod.c src/fir_decim.c src/cvbs_decoder.c src/analog_rx.c
TEST_SRC = test/test_analog_rx.c test/gen_signal.c

.PHONY: all test clean
all: build/test_analog_rx

build/test_analog_rx: $(LIB_SRC) $(TEST_SRC) include/*.h src/fir_taps_default.h test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(LIB_SRC) $(TEST_SRC) -lm

test: build/test_analog_rx
	./build/test_analog_rx

clean:
	rm -rf build
