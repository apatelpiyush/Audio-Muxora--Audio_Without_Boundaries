CXX      := g++
CXXFLAGS := -std=c++20 -O3 -Wall -Wextra -Wpedantic -pthread -Iengine
BUILD    := build

ENGINE_SRCS := engine/main.cpp engine/pipewire_backend.cpp engine/http_server.cpp
TEST_SRCS   := tests/test_dsp.cpp engine/pipewire_backend.cpp

.PHONY: all test clean run

all: $(BUILD)/multiaudio_engine

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/multiaudio_engine: $(ENGINE_SRCS) engine/audio_dsp.hpp engine/models.hpp engine/json.hpp engine/pipewire_backend.hpp engine/http_server.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(ENGINE_SRCS) -o $@

$(BUILD)/test_dsp: $(TEST_SRCS) engine/audio_dsp.hpp engine/models.hpp engine/json.hpp engine/pipewire_backend.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(TEST_SRCS) -o $@

test: $(BUILD)/test_dsp
	./$(BUILD)/test_dsp

run: all
	./$(BUILD)/multiaudio_engine --open

clean:
	rm -rf $(BUILD)
