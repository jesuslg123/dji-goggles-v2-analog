# Host build (macOS/Linux). The DSP build needs the CEVA toolchain; see hal/pigeon_hal.h.
CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Wconversion -Wno-sign-conversion
CPPFLAGS += -Iinclude -Isrc

LIB_SRC = src/fm_demod.c src/fir_decim.c src/cvbs_decoder.c src/analog_rx.c
TEST_SRC = test/test_analog_rx.c test/gen_signal.c

.PHONY: all test probe-test mailbox-test dsp-loop-test clean
all: build/test_analog_rx build/iq_find build/run_capture

build/test_analog_rx: $(LIB_SRC) $(TEST_SRC) include/*.h src/fir_taps_default.h src/fm_tables.h test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(LIB_SRC) $(TEST_SRC) -lm

test: build/test_analog_rx probe-test mailbox-test dsp-loop-test
	./build/test_analog_rx

# Frame mailbox (DSP -> Linux handoff)
build/test_mailbox: test/test_mailbox.c include/frame_mailbox.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_mailbox.c -lpthread

mailbox-test: build/test_mailbox
	./build/test_mailbox

# The DSP program (hal/dsp_main.c + hal/pigeon_hal.c) run on the host against a fake radio
build/test_dsp_loop: $(LIB_SRC) hal/pigeon_hal.c hal/dsp_main.c hal/target_config_hosttest.h hal/pigeon_hal.h test/test_dsp_loop.c test/gen_signal.c include/*.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ihal -Itest -DANALOG_TARGET_CONFIG='"target_config_hosttest.h"' $(CFLAGS) -o $@ $(LIB_SRC) hal/pigeon_hal.c test/test_dsp_loop.c test/gen_signal.c -lm

dsp-loop-test: build/test_dsp_loop
	./build/test_dsp_loop

# IQ finder for memory dumps taken with probe/iq_probe.sh
build/iq_find: probe/iq_find.c
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< -lm

build/test_iq_find: probe/iq_find.c probe/test_iq_find.c test/gen_signal.c test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iprobe -Itest $(CFLAGS) -o $@ probe/test_iq_find.c test/gen_signal.c -lm

probe-test: build/test_iq_find build/iq_find
	./build/test_iq_find

# Feed a real IQ capture through the pipeline
build/run_capture: $(LIB_SRC) test/run_capture.c include/*.h src/fir_taps_default.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(LIB_SRC) test/run_capture.c -lm

clean:
	rm -rf build
