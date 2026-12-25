# SPDX-License-Identifier: BSD-2-Clause-Patent
# Keep the SmartSens simulator and the Xiaomi board check in separate include directories.
CXX ?= c++
OUT ?= build
BOARD := ../../../boards/piano/board.toml
CPPFLAGS += -I. -I../../common/rpmh -I../../common/include
CXXFLAGS += -std=c++20 -O2 -Wall -Wextra -Werror
REF := piano/PianoCamera
HEADERS := $(wildcard *.h)
REF_HEADERS := $(wildcard $(REF)/*.h)
MODELS := $(addprefix $(OUT)/piano/,camera_pix_host camera_af_host camera_live_handover_host)
.PHONY: test
$(OUT)/piano/PianoCameraBoard.h: board-header.py $(BOARD)
	python3 board-header.py $(BOARD) $@
$(OUT)/piano/board: tests/board.cpp $(HEADERS) $(REF_HEADERS) $(OUT)/piano/PianoCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/piano $(CXXFLAGS) $< -o $@
$(OUT)/sim/PianoCameraBoard.h: board-header.py tests/smartsens.toml
	python3 board-header.py tests/smartsens.toml $@
$(OUT)/camera_host: tests/camera_host.cpp $(HEADERS) $(OUT)/sim/PianoCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/sim $(CXXFLAGS) $< -o $@
$(OUT)/camera_sensor_host: tests/camera_sensor_host.cpp $(HEADERS) $(OUT)/sim/PianoCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/sim $(CXXFLAGS) $< -o $@
$(MODELS): $(OUT)/piano/%: $(REF)/tests/%.cpp $(REF_HEADERS)
	mkdir -p $(OUT)/piano
	$(CXX) $(CXXFLAGS) -pthread -I$(REF) $< -o $@
test: test-identify test-preview test-pipeline $(OUT)/piano/board $(OUT)/camera_host $(OUT)/camera_sensor_host $(MODELS)
	$(OUT)/piano/board
	set -e; for model in $(MODELS); do "$$model"; done
	$(OUT)/camera_sensor_host
	$(OUT)/camera_host
	python3 tests/check-readonly.py

# Keep generated PianoRscIrq.h shim (backed by common/include/Sm8750RscIrq.h), piano/CmdDb.h bridge,
# and common/rpmh ahead of ORIGIN.toml's piano/include stub.
TABLES := piano/data/camera
GENERATOR := piano/tooling/camera/sensor-tables.py
CMD_DB := piano/CmdDb.h ../../common/rpmh/CmdDb.h
RSC_IRQ := $(OUT)/piano/PianoRscIrq.h
PIPELINE := $(OUT)/piano/pipeline
.PHONY: verify-camera-tables test-pipeline
verify-camera-tables:
	python3 $(GENERATOR) check $(TABLES)
$(OUT)/piano/CameraTables.h: $(GENERATOR) $(TABLES)/MANIFEST $(wildcard $(TABLES)/*.tbl) | verify-camera-tables
	mkdir -p $(@D)
	python3 $(GENERATOR) header $(TABLES) $@
$(RSC_IRQ): ../../common/include/Sm8750RscIrq.h Makefile
	mkdir -p $(@D)
	printf '%s\n' \
	  '// SPDX-License-Identifier: BSD-2-Clause-Patent' \
	  '#ifndef PIANO_RSC_IRQ_H' \
	  '#define PIANO_RSC_IRQ_H' \
	  '#include <Sm8750RscIrq.h>' \
	  '#define PIANO_RSC_IRQ_ARG SM8750_RSC_IRQ_ARG' \
	  'typedef Sm8750RscGuard PianoRscGuard;' \
	  'static inline void pianoRscDelivered(PianoRscGuard *g) { sm8750RscDelivered(g); }' \
	  'static inline int pianoRscMissed(PianoRscGuard *g, uint32_t limit) { return sm8750RscMissed(g, limit); }' \
	  'static inline int pianoRscWaitStep(int l, int d, uint32_t s, uint32_t r, uint32_t *w) { return sm8750RscWaitStep(l, d, s, r, w); }' \
	  '#endif' > $@
$(PIPELINE): $(REF)/tests/camera_host.cpp $(REF_HEADERS) $(wildcard piano/include/*.h) $(CMD_DB) $(RSC_IRQ) $(OUT)/piano/CameraTables.h Makefile
	$(CXX) $(CXXFLAGS) -O1 -I$(OUT)/piano -I$(REF) -I../../common/include -Ipiano -I../../common/rpmh -Ipiano/include $< -o $@
test-pipeline: $(PIPELINE)
	env -u PIANO_CAMERA_HOST_PIX_ONLY PIANO_CAMERA_MANIFEST=$(TABLES)/MANIFEST $(PIPELINE)

# Use Xiaomi's Board in a separate test binary. Do not add the SmartSens include path.
IDENTIFY := $(OUT)/piano/identify
.PHONY: test-identify
$(IDENTIFY): tests/sensor-identity.cpp Sm8750CameraIdentify.h $(REF)/tests/camera_host.cpp $(REF_HEADERS) $(wildcard piano/include/*.h) \
             $(CMD_DB) $(RSC_IRQ) ../../common/include/Sm8750MmVotes.h $(OUT)/piano/PianoCameraBoard.h $(OUT)/piano/CameraTables.h Makefile
	$(CXX) $(CXXFLAGS) -O0 -I$(OUT)/piano -I$(REF) -I../../common/include -Ipiano -I../../common/rpmh -Ipiano/include $< -o $@
test-identify: $(IDENTIFY)
	$(IDENTIFY)

PREVIEW := $(OUT)/piano/preview
.PHONY: test-preview
$(PREVIEW): tests/live-preview.cpp Sm8750CameraLive.h $(REF)/tests/camera_host.cpp $(REF_HEADERS) $(wildcard piano/include/*.h) \
            $(CMD_DB) $(RSC_IRQ) $(OUT)/piano/CameraTables.h Makefile
	$(CXX) $(CXXFLAGS) -O0 -I$(OUT)/piano -I$(REF) -I../../common/include -Ipiano -I../../common/rpmh -Ipiano/include $< -o $@
test-preview: $(PREVIEW)
	$(PREVIEW)
