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
$(OUT)/piano/ErhaiCameraBoard.h: board-header.py $(BOARD)
	python3 board-header.py $(BOARD) $@
$(OUT)/piano/board: tests/board.cpp $(HEADERS) $(REF_HEADERS) $(OUT)/piano/ErhaiCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/piano $(CXXFLAGS) $< -o $@
$(OUT)/sim/ErhaiCameraBoard.h: board-header.py tests/smartsens.toml
	python3 board-header.py tests/smartsens.toml $@
$(OUT)/camera_host: tests/camera_host.cpp $(HEADERS) $(OUT)/sim/ErhaiCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/sim $(CXXFLAGS) $< -o $@
$(OUT)/camera_sensor_host: tests/camera_sensor_host.cpp $(HEADERS) $(OUT)/sim/ErhaiCameraBoard.h
	$(CXX) $(CPPFLAGS) -I$(OUT)/sim $(CXXFLAGS) $< -o $@
$(MODELS): $(OUT)/piano/%: $(REF)/tests/%.cpp $(REF_HEADERS)
	mkdir -p $(OUT)/piano
	$(CXX) $(CXXFLAGS) -pthread -I$(REF) $< -o $@
test: $(OUT)/piano/board $(OUT)/camera_host $(OUT)/camera_sensor_host $(MODELS)
	$(OUT)/piano/board
	set -e; for model in $(MODELS); do "$$model"; done
	$(OUT)/camera_sensor_host
	$(OUT)/camera_host
	python3 tests/check-readonly.py
