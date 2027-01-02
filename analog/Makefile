# SPDX-License-Identifier: GPL-2.0-only
# Host build (macOS/Linux). The DSP build needs the CEVA toolchain; see hal/pigeon_hal.h.
CC ?= cc
# Host tools use M_PI and POSIX APIs exposed by the system headers in GNU C99 mode.
CFLAGS ?= -O2 -std=gnu99 -Wall -Wextra -Wconversion -Wno-sign-conversion
CPPFLAGS += -Iinclude -Isrc -Itest -Iprobe -Ihal

LIB_SRC = src/fm_demod.c src/fir_decim.c src/cvbs_decoder.c src/analog_rx.c
TEST_SRC = test/test_analog_rx.c test/gen_signal.c

.PHONY: all test probe-test dmi-test mailbox-test video-ring-test xc-feed-test iq-ring-test dsp-loop-test dsp-ring-test kmod-sim-test timing-test cadence-test bench-dfe clean
all: build/test_analog_rx build/iq_find build/run_capture build/analog_tune build/r7_poke_test build/fm_offline

build/test_analog_rx: $(LIB_SRC) $(TEST_SRC) include/*.h src/fir_taps_default.h src/fm_tables.h test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(LIB_SRC) $(TEST_SRC) -lm

test: build/test_analog_rx build/test_push_stats build/test_icc_wait build/test_frame_cycle build/test_fast_render build/test_line_jobs build/test_sync_runs build/test_big build/test_strip_menu build/test_dvr_ctl build/test_dvr_rec probe-test dmi-test mailbox-test video-ring-test xc-feed-test xc-park-test xc-draw-test dsp-loop-test dsp-ring-test kmod-sim-test timing-test cadence-test build/test_pal_colour
	./build/test_push_stats
	./build/test_big
	./build/test_strip_menu
	./build/test_icc_wait
	./build/test_frame_cycle
	./build/test_analog_rx
	./build/test_fast_render
	./build/test_line_jobs
	./build/test_pal_colour
	./build/test_sync_runs
	./build/test_dvr_ctl
	./build/test_dvr_rec

build/test_fast_render: test/test_fast_render.c src/cvbs_decoder.c src/cvbs_fast_neon.h include/cvbs_decoder.h include/cvbs_line_job.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< -lm

build/test_dvr_ctl: test/test_dvr_ctl.c include/dvr_ctl.h include/xc_feed.h src/cvbs_decoder.c include/cvbs_decoder.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_dvr_ctl.c src/cvbs_decoder.c -lm

build/test_dvr_rec: test/test_dvr_rec.c view/dvr_rec.h include/j1_words.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_dvr_rec.c -lpthread

# The decoder twice: as it is, and with every sample through the plain rules.
PLAIN = -DCVBS_PLAIN_SYNC $(foreach f,init process set_low_latency set_jobs,-Dcvbs_decoder_$(f)=plain_$(f)) -Dcvbs_sine_q14=plain_sine_q14
build/test_sync_runs: test/test_sync_runs.c src/cvbs_decoder.c src/cvbs_fast_neon.h include/cvbs_decoder.h include/cvbs_line_job.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(PLAIN) -c -o build/cvbs_plain.o src/cvbs_decoder.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_sync_runs.c src/cvbs_decoder.c build/cvbs_plain.o -lm

build/test_line_jobs: test/test_line_jobs.c test/test_fast_render.c src/cvbs_line_draw.c src/cvbs_decoder.c src/cvbs_fast_neon.h include/cvbs_decoder.h include/cvbs_line_job.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Isrc -Itest $(CFLAGS) -o $@ test/test_line_jobs.c src/cvbs_line_draw.c -lm

.PHONY: xc-draw-test
xc-draw-test: test/test_xc_draw.c src/cvbs_decoder.c include/xc_draw.h include/cvbs_line_job.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=address,undefined -o build/test_xc_draw test/test_xc_draw.c src/cvbs_decoder.c -lm
	./build/test_xc_draw

build/test_pal_colour: test/test_pal_colour.c test/test_fast_render.c src/cvbs_decoder.c src/cvbs_fast_neon.h include/cvbs_decoder.h kmod/analog_neon.c kmod/analog_neon.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ikmod $(CFLAGS) -Wno-conversion -DIQ_RING_DECIM=1U -DFM_DECIM=4U -o $@ test/test_pal_colour.c kmod/analog_neon.c -lm

# The viewer's loop with both XC4500 made up, in real time: an ARM host, not too busy.
.PHONY: draw-view-test
draw-view-test: test/test_draw_view.c view/analog_view.c view/strip_menu.h
	@mkdir -p build/draw-view
	sed 's#"/blackbox/#"build/draw-view/#g' view/analog_view.c > build/draw-view/analog_view_host.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE -Itest/host -Iview -Ibuild/draw-view -Wno-conversion -Wno-unused-function -fsanitize=address,undefined \
	  -o build/draw-view/test test/test_draw_view.c src/analog_rx.c src/fm_demod.c src/fir_decim.c -lm -lpthread
	rm -f build/draw-view/analog_view.*
	./build/draw-view/test

# The DVR in the viewer's loop: buttons, encoder and card are made up.
.PHONY: dvr-view-test
dvr-view-test: test/test_dvr_view.c test/test_draw_view.c view/analog_view.c view/dvr_view.h view/dvr_rec.h include/dvr_ctl.h
	@mkdir -p build/draw-view
	sed 's#"/blackbox/#"build/draw-view/#g; s#"/dev/input/event0"#"build/draw-view/keys"#' view/analog_view.c > build/draw-view/analog_view_host.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE -Itest/host -Iview -Ibuild/draw-view -Wno-conversion -Wno-unused-function -fsanitize=address,undefined \
	  -o build/draw-view/dvr test/test_dvr_view.c src/analog_rx.c src/fm_demod.c src/fir_decim.c -lm -lpthread
	./build/draw-view/dvr

# Source "auto": the viewer and view/analog_dsp.c against made-up goggles. The memory is a file with holes.
.PHONY: dsp-auto-test
dsp-auto-test: test/test_dsp_auto.c test/test_draw_view.c view/analog_view.c view/analog_dsp.c view/dsp_helper.h
	@mkdir -p build/draw-view
	python3 -B probe/xc_image.py build/draw-view/analog_dsp.img
	python3 -B probe/xc_image.py build/draw-view/analog_dsp_big.img --big
	sed 's#"/blackbox/#"build/draw-view/#g; s#"/dev/mem"#"build/draw-view/memory"#g' view/analog_view.c > build/draw-view/analog_view_host.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE -Itest/host -Wno-conversion -fsanitize=address,undefined '-DMEMORY="build/draw-view/memory"' \
	  -o build/draw-view/analog_dsp view/analog_dsp.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE -Itest/host -Iview -Ibuild/draw-view -Wno-conversion -Wno-unused-function -fsanitize=address,undefined \
	  -o build/draw-view/auto test/test_dsp_auto.c src/analog_rx.c src/fm_demod.c src/fir_decim.c -lm -lpthread
	rm -f build/draw-view/analog_view.* build/draw-view/memory
	./build/draw-view/auto
	rm -f build/draw-view/memory

build/test_big: test/test_big.c include/cvbs_big.h include/cvbs_line_job.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=address,undefined -o $@ test/test_big.c

build/test_strip_menu: test/test_strip_menu.c view/strip_menu.h view/big_view.h include/mini_osd.h include/fpv_channels.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iview $(CFLAGS) -fsanitize=address,undefined -o $@ $<

build/xc_draw_dump: include/cvbs_big.h test/xc_draw_dump.c test/test_fast_render.c src/cvbs_line_draw.c src/cvbs_decoder.c src/cvbs_fast_neon.h include/cvbs_decoder.h include/cvbs_line_job.h include/xc_draw.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Isrc -Itest $(CFLAGS) -o $@ test/xc_draw_dump.c src/cvbs_line_draw.c -lm

build/test_frame_cycle: test/test_frame_cycle.c view/frame_cycle.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iview $(CFLAGS) -o $@ $< -lpthread

build/test_icc_wait: test/test_icc_wait.c view/icc_wait.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iview $(CFLAGS) -o $@ $< -lpthread

build/test_push_stats: test/test_push_stats.c view/push_stats.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iview $(CFLAGS) -o $@ $<

# analog_dma.ko producer without radio: synthetic VTX -> radio/ring model -> the module's own
# fm_slot.h + analog_neon.c (portable path) -> cvbs_decoder, once per supported module build.
KSIM_SRC = hal/dsp_slot.c test/test_kmod_sim.c kmod/analog_neon.c src/cvbs_decoder.c test/gen_signal.c
KSIM_DEP = kmod/fm_ratio.h hal/dsp_slot.h include/frame_mailbox.h $(KSIM_SRC) kmod/analog_neon.h kmod/fm_slot.h include/analog_fm_abi.h include/cvbs_decoder.h test/gen_signal.h
KSIM_CC = $(CC) $(CPPFLAGS) -Ikmod -Ihal -Itest $(CFLAGS) -o $@ $(KSIM_SRC) -lm
KSIM_BINS = build/test_kmod_sim_w3 build/test_kmod_sim_w4 build/test_kmod_sim_s4 build/test_kmod_sim_s6 build/test_xc4500

build/test_kmod_sim_w3: $(KSIM_DEP)
	@mkdir -p build
	$(KSIM_CC) -DIQ_RING_DECIM=1U -DFM_DECIM=3U
build/test_kmod_sim_w4: $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	@mkdir -p build
	$(KSIM_CC) -DIQ_RING_DECIM=1U -DFM_DECIM=4U -DTEST_DSP_FM hal/dsp_fm.c
XC_FLAGS = -DIQ_RING_DECIM=1U -DFM_DECIM=4U -DFM_XC_MODEL
# The unscaled control intentionally fails weak-carrier checks. Run separately.
build/test_xc4500_narrow: XC_FLAGS += -DFM_XC_NARROW
build/test_xc4500 build/test_xc4500_narrow: $(KSIM_DEP) hal/xc4500_iq.h hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	@mkdir -p build
	$(KSIM_CC) $(XC_FLAGS) -DTEST_DSP_FM hal/dsp_fm.c

build/test_kmod_sim_s4: $(KSIM_DEP)
	@mkdir -p build
	$(KSIM_CC) -DIQ_RING_DECIM=2U -DFM_DECIM=4U
build/test_kmod_sim_s6: $(KSIM_DEP)
	@mkdir -p build
	$(KSIM_CC) -DIQ_RING_DECIM=2U -DFM_DECIM=6U

bench-dfe: build/test_kmod_sim_w4 build/test_kmod_sim_s4
	@echo 'ring,decim,std,fields,psnr_db,fm_us_slot,cvbs_us_slot,publish_us_field,read_us_field,worker_us_slot,worker_p99_us'
	@for t in $^; do ./$$t --bench || exit 1; done

build/test_dsp_fm: test/test_dsp_fm.c hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h $(KSIM_DEP)
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ikmod -Ihal $(CFLAGS) -DFM_PORTABLE_C -DFM_DECIM=4U -o $@ test/test_dsp_fm.c hal/dsp_fm.c kmod/analog_neon.c

build/test_xc_angle: test/test_xc_angle.c hal/xc_angle.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ihal $(CFLAGS) -o $@ $<

build/test_fm_ratio: test/test_fm_ratio.c kmod/fm_ratio.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ikmod $(CFLAGS) -DFM_RECIPROCAL -DFM_PORTABLE_C -o $@ $<

build/test_dsp_fm_recip: test/test_dsp_fm.c hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h $(KSIM_DEP)
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ikmod -Ihal $(CFLAGS) -DFM_PORTABLE_C -DFM_RECIPROCAL -DFM_DECIM=4U -o $@ test/test_dsp_fm.c hal/dsp_fm.c kmod/analog_neon.c

build/xc_selftest.c: probe/xc_vectors.py hal/xc4500_iq.h
	@mkdir -p build
	python3 -B $< > $@.tmp && mv $@.tmp $@

build/xc_selftest: build/xc_selftest.c
	$(CC) $(CFLAGS) -o $@ $<

# Host-only alternative to hal/xc4500_iq.h. Keep the synthetic layout explicit.
build/xc-shuffle/xc4500_iq.h: probe/xc_shuffle.py probe/xc_schedule.py probe/xc_route.py probe/xc_filter_ops.py probe/xc_observe.py probe/xc_products.py
	@mkdir -p $(@D)
	python3 -B $< --synthetic > $@.tmp && mv $@.tmp $@

build/xc-native/phase.packets: probe/xc_native_phase.py probe/xc_phase.py probe/xc_packets.py probe/xc_schedule.py probe/xc_filter_ops.py probe/xc_products.py
	@mkdir -p $(@D)
	python3 -B $< $@

build/xc-native/xc_angle.h: build/xc-native/phase.packets
	python3 -B probe/xc_native_phase.py $< --replay $@

build/test_xc_native_phase: test/test_xc_angle.c build/xc-native/xc_angle.h
	$(CC) $(CPPFLAGS) -Ibuild/xc-native $(CFLAGS) -o $@ $<

.PHONY: xc-native-phase-test
xc-native-phase-test: build/test_xc_native_phase build/test_xc_native_pipeline
	python3 -B probe/test_xc_native_phase.py
	./build/test_xc_native_phase
	./build/test_xc_native_pipeline

build/xc-phase/xc_angle.h: probe/xc_phase.py probe/xc_packets.py probe/xc_schedule.py probe/xc_filter_ops.py probe/xc_products.py
	@mkdir -p $(@D)
	python3 -B $< > $@.tmp && mv $@.tmp $@

build/test_xc_phase: test/test_xc_angle.c build/xc-phase/xc_angle.h
	$(CC) $(CPPFLAGS) -Ibuild/xc-phase $(CFLAGS) -o $@ $<

build/test_xc_phase_video: build/xc-phase/xc_angle.h $(KSIM_DEP) build/xc-shuffle/xc4500_iq.h hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(CC) $(CPPFLAGS) -Ikmod -Ibuild/xc-phase -Ibuild/xc-shuffle -Ihal -Itest $(CFLAGS) $(XC_FLAGS) -DFM_XC_ANGLE -DTEST_DSP_FM -o $@ $(KSIM_SRC) hal/dsp_fm.c -lm

build/test_xc_shuffle_video: hal/xc_angle.h $(KSIM_DEP) build/xc-shuffle/xc4500_iq.h hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(CC) $(CPPFLAGS) -Ikmod -Ibuild/xc-shuffle -Ihal -Itest $(CFLAGS) $(XC_FLAGS) -DFM_XC_ANGLE -DTEST_DSP_FM -o $@ $(KSIM_SRC) hal/dsp_fm.c -lm

XC_PIPE = build/xc-pipeline/xc_watch4.c
XC_GEN = probe/xc_pipeline.py probe/xc_pipeline.c.in probe/xc_schedule.py probe/xc_phase.py probe/xc_packets.py \
         probe/xc_filter_ops.py probe/xc_route.py probe/xc_products.py probe/xc_observe.py
XC_CC = $(CC) $(CPPFLAGS) -Ikmod -Ihal -Itest $(CFLAGS) -DFM_DECIM=4U -DFM_PORTABLE_C
XC_REPLACE = -Dxc_demod=fm_neon_demod

$(XC_PIPE): $(XC_GEN) kmod/analog_neon.h
	@mkdir -p $(@D)
	python3 -B $< --synthetic > $@.tmp && mv $@.tmp $@

XC_JOIN_GEN = probe/xc_native_join.py probe/xc_native_call.py probe/xc_native_loop.py \
              probe/xc_native_io.py probe/xc_native_group.py probe/xc_native_phase.py \
              probe/xc_native_post.py probe/xc_native_post.c.in $(XC_GEN) kmod/analog_neon.h
XC_JOIN_CC = $(XC_CC) -DXC_NATIVE_POST_REPLAY

.PRECIOUS: build/xc-join-%/joined.c
build/xc-join-%/joined.c: $(XC_JOIN_GEN)
	python3 -B $< $(@D) $(if $(filter packed,$*),--packed)

build/test_xc_join_%: build/xc-join-%/joined.c test/test_xc4500.c $(KSIM_DEP)
	$(XC_JOIN_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_join_capture_%: build/xc-join-%/joined.c test/xc_capture.c $(KSIM_DEP)
	$(XC_JOIN_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/xc_join_video: build/xc-join-plain/joined.c $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_JOIN_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

# Runs on the goggles (NDK build). The host binary only checks the arithmetic.
build/xc_duty: probe/xc_duty.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $<

build/xc_msgs: probe/xc_msgs.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $<

build/xc_load: probe/xc_load.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $<

.PHONY: xc-native-join-test
xc-native-join-test: build/test_xc_join_plain build/test_xc_join_packed build/xc_join_video build/xc_duty build/xc_load build/xc_msgs build/xc_draw_dump
	python3 -B probe/test_xc_native_join.py
	python3 -B probe/test_xc_native_schedule.py
	python3 -B probe/test_xc_native_reorder.py
	python3 -B probe/test_xc_simulate.py
	python3 -B probe/test_xc_clock.py
	python3 -B probe/test_xc_native_dual.py
	python3 -B probe/test_xc_native_short.py
	python3 -B probe/test_xc_line_draw.py
	python3 -B probe/test_xc_big_draw.py
	python3 -B probe/test_xc_stream.py
	python3 -B probe/test_xc_dma_stub.py
	python3 -B probe/test_xc_idle_stub.py
	python3 -B probe/test_xc_pmem_stub.py
	python3 -B probe/test_xc_live_stub.py
	python3 -B probe/test_xc_live_run.py
	python3 -B probe/test_xc_core1.py
	python3 -B probe/test_xc_line_stub.py
	python3 -B probe/test_xc_draw_loop.py
	python3 -B probe/test_xc_big_loop.py
	python3 -B probe/test_xc_panel_run.py
	python3 -B probe/test_xc_bench_stub.py
	./build/xc_duty --selftest
	./build/xc_load --selftest
	./build/xc_msgs --selftest
	./build/test_xc_join_plain
	./build/test_xc_join_packed
	./build/xc_join_video

XC_POST = build/xc-post/xc_post_replay.h
XC_POST_CC = $(XC_CC) -Ibuild/xc-post -DXC_NATIVE_POST_REPLAY

$(XC_POST): probe/xc_native_post.py probe/xc_native_post.c.in probe/xc_native_group.py probe/xc_native_phase.py $(XC_GEN)
	python3 -B $< $(@D)

build/test_xc_vector_post: build/xc-call-packed/leaf.c $(XC_POST) test/test_xc4500.c $(KSIM_DEP)
	$(XC_POST_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_post_capture: build/xc-call-packed/leaf.c $(XC_POST) test/xc_capture.c $(KSIM_DEP)
	$(XC_POST_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/xc_post_video: build/xc-call-packed/leaf.c $(XC_POST) $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_POST_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

build/test_xc_vector_edges: build/xc-call-packed/leaf.c $(XC_POST) test/test_xc_post.c $(KSIM_DEP)
	$(XC_POST_CC) -o $@ $< test/test_xc_post.c

.PHONY: xc-native-post-test
xc-native-post-test: build/test_xc_vector_edges build/test_xc_vector_post build/xc_post_video
	python3 -B probe/test_xc_native_post.py
	./build/test_xc_vector_edges
	./build/test_xc_vector_post
	./build/xc_post_video

build/xc-call-%/leaf.c: probe/xc_native_call.py probe/xc_native_loop.py probe/xc_native_io.py probe/xc_native_group.py probe/xc_native_phase.py $(XC_GEN) kmod/analog_neon.h
	python3 -B $< $(@D) $(if $(filter plain,$*),--plain)

.PRECIOUS: build/xc-call-%/leaf.c
build/test_xc_post: build/xc-call-packed/leaf.c test/test_xc_post.c $(KSIM_DEP)
	$(XC_CC) -ffreestanding -DXC_POST_ONLY -c $< -o build/xc_post.o
	$(XC_CC) -o $@ test/test_xc_post.c build/xc_post.o

build/xc_call_capture_%: build/xc-call-%/leaf.c test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/test_xc_measure: test/test_xc_measure.c build/xc-call-packed/leaf.c
	$(CC) $(CFLAGS) -Ibuild/xc-call-packed -o $@ $<

.PHONY: xc-native-call-test
xc-native-call-test: build/test_xc_measure xc-native-loop-test build/test_xc_post build/xc-call-plain/leaf.c
	python3 -B probe/test_xc_native_call.py
	cmp build/xc-call-plain/leaf.c build/xc-loop-plain/chunk.c
	cmp build/xc-call-packed/leaf.c build/xc-loop-packed/chunk.c
	./build/test_xc_post
	./build/test_xc_measure

build/xc-loop-%/chunk.c: probe/xc_native_loop.py probe/xc_native_io.py probe/xc_native_group.py probe/xc_native_phase.py $(XC_GEN) kmod/analog_neon.h
	python3 -B $< $(@D) $(if $(filter plain,$*),--plain)

.PRECIOUS: build/xc-loop-%/chunk.c
build/test_xc_loop_%: build/xc-loop-%/chunk.c test/test_xc4500.c $(KSIM_DEP)
	$(XC_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_loop_capture_%: build/xc-loop-%/chunk.c test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/xc_loop_video_%: build/xc-loop-%/chunk.c $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

.PHONY: xc-native-loop-test
xc-native-loop-test: build/test_xc_loop_packed build/test_xc_loop_plain build/xc_loop_video_packed build/xc_loop_video_plain
	python3 -B probe/test_xc_native_loop.py
	./build/test_xc_loop_packed
	./build/test_xc_loop_plain
	./build/xc_loop_video_packed
	./build/xc_loop_video_plain

build/xc-io-%/group.c: probe/xc_native_io.py probe/xc_native_group.py probe/xc_native_phase.py $(XC_GEN) kmod/analog_neon.h
	python3 -B $< $(@D) $(if $(filter plain,$*),--plain)

.PRECIOUS: build/xc-io-%/group.c
build/test_xc_io_%: build/xc-io-%/group.c test/test_xc4500.c $(KSIM_DEP)
	$(XC_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_io_capture_%: build/xc-io-%/group.c test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/xc_io_video_%: build/xc-io-%/group.c $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

.PHONY: xc-native-io-test
xc-native-io-test: build/test_xc_io_packed build/test_xc_io_plain build/xc_io_video_packed build/xc_io_video_plain
	python3 -B probe/test_xc_native_io.py
	./build/test_xc_io_packed
	./build/test_xc_io_plain
	./build/xc_io_video_packed
	./build/xc_io_video_plain

build/xc-native/group.json: probe/xc_native_group.py probe/xc_native_phase.py $(XC_GEN)
	@mkdir -p $(@D)
	python3 -B $< $@

build/xc-native/group.c: build/xc-native/group.json kmod/analog_neon.h
	python3 -B probe/xc_native_group.py $< --replay $@

build/test_xc_native_group: build/xc-native/group.c test/test_xc4500.c $(KSIM_DEP)
	$(XC_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_group_capture: build/xc-native/group.c test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/test_xc_group_video: build/xc-native/group.c $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

.PHONY: xc-native-group-test
xc-native-group-test: build/test_xc_native_group build/test_xc_group_video
	python3 -B probe/test_xc_native_group.py
	./build/test_xc_native_group
	./build/test_xc_group_video

build/xc-native/watch4.c: $(XC_GEN) kmod/analog_neon.h build/xc-native/xc_angle.h
	python3 -B $< --synthetic --native-replay > $@.tmp && mv $@.tmp $@

build/xc_native_capture: build/xc-native/watch4.c test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/test_xc_native_pipeline: build/xc-native/watch4.c test/test_xc4500.c $(KSIM_DEP)
	$(XC_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/xc_capture: $(XC_PIPE) test/xc_capture.c $(KSIM_DEP)
	$(XC_CC) -o $@ $< test/xc_capture.c kmod/analog_neon.c -lm

build/test_xc_pipeline: $(XC_PIPE) test/test_xc4500.c $(KSIM_DEP)
	$(XC_CC) -DTEST_XC_PACKED -o $@ $< test/test_xc4500.c kmod/analog_neon.c

build/test_xc_slot: test/test_xc_slot.c $(XC_PIPE)
	$(CC) $(CFLAGS) -Ibuild/xc-pipeline -o $@ $<

build/test_xc_pipeline_ring: $(XC_PIPE) test/test_dsp_fm.c hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h $(KSIM_DEP)
	$(XC_CC) $(XC_REPLACE) -o $@ $< test/test_dsp_fm.c hal/dsp_fm.c

build/test_xc_pipeline_video: $(XC_PIPE) $(KSIM_DEP) hal/dsp_fm.c hal/dsp_fm.h include/video_ring.h
	$(XC_CC) $(XC_REPLACE) -DTEST_DSP_FM -o $@ $< $(filter-out kmod/analog_neon.c,$(KSIM_SRC)) hal/dsp_fm.c -lm

.PHONY: xc-pipeline-test
xc-pipeline-test: build/test_xc_slot build/test_xc_pipeline build/test_xc_pipeline_ring build/test_xc_pipeline_video
	./build/test_xc_slot
	./build/test_xc_pipeline
	./build/test_xc_pipeline_ring
	./build/test_xc_pipeline_video

build/xc_model.o: $(KSIM_DEP) hal/xc4500_iq.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ikmod -Ihal $(CFLAGS) $(XC_FLAGS) -Dfm_neon_demod=xc_demod -c kmod/analog_neon.c -o $@

build/test_xc_compare: test/test_xc4500.c build/xc_model.o
	$(CC) $(CPPFLAGS) -Ikmod $(CFLAGS) -DFM_PORTABLE_C -DFM_DECIM=4U -o $@ $^ kmod/analog_neon.c

kmod-sim-test: xc-pipeline-test $(KSIM_BINS) build/test_xc_phase build/test_xc_angle build/xc_selftest build/test_xc_compare build/test_dsp_fm build/test_fm_ratio build/test_dsp_fm_recip
	./build/test_xc_phase
	./build/test_xc_angle
	./build/xc_selftest
	./build/test_xc_compare
	./build/test_fm_ratio
	./build/test_dsp_fm_recip
	./build/test_dsp_fm
	@for t in $(KSIM_BINS); do ./$$t || exit 1; done

# Frame mailbox (DSP -> Linux handoff)
build/test_mailbox: test/test_mailbox.c include/frame_mailbox.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_mailbox.c -lpthread

mailbox-test: build/test_mailbox
	./build/test_mailbox

# Records of the XC4500 live loop -> time-continuous video -> cvbs_decoder
build/test_xc_feed: test/test_xc_feed.c include/xc_feed.h src/cvbs_decoder.c test/gen_signal.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_xc_feed.c src/cvbs_decoder.c test/gen_signal.c -lm

xc-feed-test: build/test_xc_feed build/xc_feed_offline
	./build/test_xc_feed

# When the live loop may park DJI's link search
build/test_xc_park: test/test_xc_park.c include/xc_park.h include/xc_feed.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_xc_park.c -lm

xc-park-test: build/test_xc_park
	./build/test_xc_park

build/xc_feed_offline: probe/xc_feed_offline.c include/xc_feed.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $<

# Phase 4 video ring (30.72 Msps IQ -> r7_fm_bridge + rta7_fm_worker + rta7_app_entry -> cvbs_decoder / LCDC)
build/test_video_ring: test/test_video_ring.c hal/r7_fm_bridge.c hal/rta7_fm_worker.c hal/rta7_app_entry.c src/fm_demod.c src/cvbs_decoder.c include/video_ring.h include/r7_fm_bridge.h include/rta7_fm_worker.h include/rta7_disp_abi.h include/rta7_app_entry.h test/gen_signal.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_video_ring.c hal/r7_fm_bridge.c hal/rta7_fm_worker.c hal/rta7_app_entry.c src/fm_demod.c src/cvbs_decoder.c test/gen_signal.c -lm -lpthread

video-ring-test: build/test_video_ring
	./build/test_video_ring
	@if command -v arm-none-eabi-gcc >/dev/null 2>&1; then \
	    mkdir -p build/rta7; \
	    RTA7_FLAGS="-mcpu=cortex-a7 -marm -mfpu=neon -mfloat-abi=softfp -O3 -ffreestanding -fno-builtin -Wall -Wextra -Iinclude -Isrc"; \
	    arm-none-eabi-gcc $$RTA7_FLAGS -c hal/rta7_app_entry.c -o build/rta7/rta7_app_entry.o && \
	    arm-none-eabi-gcc $$RTA7_FLAGS -c hal/rta7_fm_worker.c -o build/rta7/rta7_fm_worker.o && \
	    arm-none-eabi-gcc $$RTA7_FLAGS -c hal/r7_fm_bridge.c -o build/rta7/r7_fm_bridge.o && \
	    arm-none-eabi-gcc $$RTA7_FLAGS -c src/fm_demod.c -o build/rta7/fm_demod.o && \
	    arm-none-eabi-gcc $$RTA7_FLAGS -c src/cvbs_decoder.c -o build/rta7/cvbs_decoder.o && \
	    arm-none-eabi-ld -r build/rta7/rta7_app_entry.o build/rta7/rta7_fm_worker.o build/rta7/r7_fm_bridge.o build/rta7/fm_demod.o build/rta7/cvbs_decoder.o -o build/rta7/rta7_full_bundle.o && \
	    test -z "$$(arm-none-eabi-nm -u build/rta7/rta7_full_bundle.o)" && \
	    arm-none-eabi-size build/rta7/rta7_full_bundle.o; \
	fi

# Follower of the radio IQ ring (include/iq_ring.h) against a simulated 30.72 Msps writer
build/test_iq_ring: test/test_iq_ring.c include/iq_ring.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_iq_ring.c -lpthread

iq-ring-test: build/test_iq_ring
	./build/test_iq_ring

# The DSP program (hal/dsp_main.c + hal/pigeon_hal.c) run on the host against a fake radio
build/test_dsp_loop: $(LIB_SRC) hal/pigeon_hal.c hal/dsp_main.c hal/target_config_hosttest.h hal/pigeon_hal.h test/test_dsp_loop.c test/gen_signal.c include/*.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ihal -Itest -DANALOG_TARGET_CONFIG='"target_config_hosttest.h"' $(CFLAGS) -o $@ $(LIB_SRC) hal/pigeon_hal.c test/test_dsp_loop.c test/gen_signal.c -lm

dsp-loop-test: build/test_dsp_loop
	./build/test_dsp_loop

# Everything the DSP runs, in real time, against a simulated radio ring (default HAL path)
build/test_dsp_ring: $(LIB_SRC) test/test_dsp_ring.c hal/dsp_main.c hal/pigeon_hal.c hal/target_config.h include/*.h test/gen_signal.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Ihal -Itest $(CFLAGS) -o $@ $(LIB_SRC) test/test_dsp_ring.c test/gen_signal.c -lm -lpthread

dsp-ring-test: build/test_dsp_ring
	./build/test_dsp_ring

# IQ finder for memory dumps taken with probe/iq_probe.sh
build/iq_find: probe/iq_find.c
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< -lm

build/test_iq_find: probe/iq_find.c probe/test_iq_find.c test/gen_signal.c test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) -Iprobe -Itest $(CFLAGS) -o $@ probe/test_iq_find.c test/gen_signal.c -lm

probe-test: build/test_iq_find build/iq_find
	./build/test_iq_find
	sh probe/test_venc_look.sh
	python3 -B probe/test_fm_rate.py
	python3 -B probe/test_radio_debug.py
	python3 -B probe/test_xc_products.py
	python3 -B probe/test_xc_observe.py
	python3 -B probe/test_xc_fir.py
	python3 -B probe/test_xc_filter_ops.py
	python3 -B probe/test_xc_shuffle.py
	python3 -B probe/test_xc_pipeline.py

# Decode a /dev/analog_fm dump (real, or test_kmod_sim_XX --dump) to PNGs
build/fm_offline: probe/fm_offline.c src/cvbs_decoder.c include/cvbs_decoder.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ probe/fm_offline.c src/cvbs_decoder.c

# Feed a real IQ capture through the pipeline
build/run_capture: $(LIB_SRC) test/run_capture.c include/*.h src/fir_taps_default.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(LIB_SRC) test/run_capture.c -lm

# Silent RX-only radio tuner (/dev/dmi_msg_local_cmd)
build/analog_tune: probe/analog_tune.c include/dmi_cmd.h include/fpv_channels.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ probe/analog_tune.c

build/r7_poke_test: probe/r7_poke_test.c include/dmi_cmd.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ probe/r7_poke_test.c

# Stage 0 (offline): R7 SDR_DEBUG_READ hot-patch. Assemble the stub, generate
# its words header, build the loader. Host-only; no device access.
probe/r7_read_stub_words.h: probe/r7_read_stub.S probe/r7_read_stub_words.py
	python3 probe/r7_read_stub_words.py

probe/r7_launch_stub_words.h: probe/r7_launch_stub.S probe/r7_launch_stub_words.py
	python3 probe/r7_launch_stub_words.py

build/r7_read_patch: probe/r7_read_patch.c probe/r7_read_stub_words.h \
  probe/r7_launch_stub_words.h include/dmi_cmd.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ probe/r7_read_patch.c

r7-read-stub: build/r7_read_patch
	./build/r7_read_patch --verify --dry-run

r7-launch-stub: build/r7_read_patch
	./build/r7_read_patch --launch --worker 0x10E42000 --dry-run
	./build/r7_read_patch --unlaunch --dry-run

# Stage 0 (offline): CVBS decode budget per 1 ms slot at both candidate rates.
build/cvbs_budget_768: probe/bench/cvbs_budget.c src/cvbs_decoder.c src/fm_demod.c \
  hal/r7_fm_bridge.c test/gen_signal.c include/cvbs_decoder.h include/r7_fm_bridge.h \
  include/video_ring.h test/gen_signal.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DCVBS_BUDGET_FS=7680000 -o $@ probe/bench/cvbs_budget.c \
	  src/cvbs_decoder.c src/fm_demod.c hal/r7_fm_bridge.c test/gen_signal.c -lm

cvbs-budget: build/cvbs_budget_768
	./build/cvbs_budget_768

build/test_dmi_cmd: test/test_dmi_cmd.c include/dmi_cmd.h include/fpv_channels.h
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/test_dmi_cmd.c

dmi-test: build/test_dmi_cmd build/analog_tune build/r7_poke_test
	./build/test_dmi_cmd
	./build/analog_tune R1 --dry-run
	./build/r7_poke_test --verify-ddr --dry-run

clean:
	rm -rf build

# Host replay of the actual follower. Extract only portable functions, leaving
# the ARM kernel ABI, memory mappings and inline assembly out of the host TU.
build/follower.inc: kmod/analog_dma.c Makefile
	@mkdir -p build
	@sed -n -e '/^#define IQ_NUM_SLOTS /p' -e '/^#define FM_.*_NS /p' \
	    -e '/^static inline .* slot_head_/,/^}/p' -e '/^static int fm_sync_edge(/,/^}/p' \
	    -e '/^static int fm_thread_fn(/,/^}/p' $< | \
	    awk '/^static int fm_thread_fn/ {print "#ifdef FM_SCAN_TRIAL\n#include \"fm_follow_scan.h\"\n#endif"} {print}' > $@

build/test_follower_trial: CPPFLAGS += -DFM_SCAN_TRIAL
build/test_follower build/test_follower_trial: test/test_follower.c kmod/fm_follow_scan.h build/follower.inc kmod/fm_slot.h kmod/analog_neon.h include/analog_fm_abi.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -Ikmod -Ibuild -DIQ_RING_DECIM=2U -DFM_DECIM=4U -o $@ $<

timing-test: build/test_follower build/test_follower_trial
	./build/test_follower
	./build/test_follower_trial

build/scan_cadence: probe/scan_cadence.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $<

cadence-test: build/scan_cadence
	python3 -B probe/test_scan_cadence.py
