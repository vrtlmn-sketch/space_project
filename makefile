APP      := blackholesim
CXX      := g++
WARN_FLAGS := -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wformat=2 \
              -Wnull-dereference -Wduplicated-cond -Wduplicated-branches \
              -Wlogical-op -Wuseless-cast -Wnon-virtual-dtor -Woverloaded-virtual
# -MMD -MP emits a .d file per object listing the headers it includes, so a
# changed header rebuilds every .o that uses it. Without this, editing a header
# left stale objects linked against an old struct layout — which does not fail
# to build, it segfaults at runtime.
CXXFLAGS := -std=c++20 $(WARN_FLAGS) -MMD -MP \
            -I./vendor/include \
            -I./vendor/include/imgui \
            -I./vendor/include/nlohmann
SRC_DIR  := src
SRCS     := $(wildcard $(SRC_DIR)/*.cpp)

# ImGui sources (explicit list to avoid picking up imgui_demo)
IMGUI_SRC_DIR := vendor/src/imgui
IMGUI_SRCS := \
  $(IMGUI_SRC_DIR)/imgui.cpp \
  $(IMGUI_SRC_DIR)/imgui_draw.cpp \
  $(IMGUI_SRC_DIR)/imgui_tables.cpp \
  $(IMGUI_SRC_DIR)/imgui_widgets.cpp \
  $(IMGUI_SRC_DIR)/imgui_impl_glfw.cpp \
  $(IMGUI_SRC_DIR)/imgui_impl_opengl3.cpp

ALL_SRCS := $(SRCS) $(IMGUI_SRCS)
# Wayland protocol glue made by wayland-scanner from vendor/protocols (trackpad gestures).
C_SRCS   := $(SRC_DIR)/wl/pointer-gestures-unstable-v1-protocol.c $(SRC_DIR)/miniaudio_impl.c
OBJS     := $(ALL_SRCS:.cpp=.o) $(C_SRCS:.c=.o)
DEPS     := $(OBJS:.o=.d)
BIN_DIR  := bin
OUT      := $(BIN_DIR)/$(APP)

VENDOR_LIB_DIR := vendor/lib
# Static libs first, then system libs GLFW typically needs on X11
LDLIBS := $(VENDOR_LIB_DIR)/libglfw3.a $(VENDOR_LIB_DIR)/libglad.a \
          -ldl -lpthread -lm -lX11 -lXrandr -lwayland-client

.PHONY: all build debug run clean

all: build

# Normal (optimized) build
build: CXXFLAGS += -O2
build: $(OUT)

# Debug build (symbols + no optimizations)
debug: CXXFLAGS += -g -O0
debug: $(OUT)

$(OUT): $(OBJS)
	@mkdir -p $(BIN_DIR)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

%.o: %.c
	$(CC) -O2 -MMD -MP -c $< -o $@

# Pull in the generated header dependencies (silent on first build).
-include $(DEPS)

# Touchpads ignore movement while keys are held ("disable while typing"), which
# blocks mouse look during WASD. Under sway, switch that off for the run and put
# it back when the app exits, however it exits. Without swaymsg this just runs.
run: build
	@DWT=$$(swaymsg -t get_inputs 2>/dev/null | grep -m1 '"dwt"' | grep -o 'enabled\|disabled'); \
	restore() { [ "$$DWT" = enabled ] && swaymsg 'input type:touchpad dwt enabled' >/dev/null 2>&1; true; }; \
	trap restore EXIT; trap 'exit 130' INT TERM; \
	swaymsg 'input type:touchpad dwt disabled' >/dev/null 2>&1 || true; \
	./$(OUT)

clean:
	rm -rf $(BIN_DIR) $(OBJS) $(DEPS) $(IMGUI_SRC_DIR)/*.o $(IMGUI_SRC_DIR)/*.d

# ─── Unit tests ──────────────────────────────────────────────────────────────
# Compiled with minimal GL/GLFW stubs so no GPU context is needed.
# Covers: vec3 math, particle distributions, project serializer load/save.
TEST_DIR  := tests
STUB_DIR  := $(TEST_DIR)/stubs
CATCH_DIR := $(TEST_DIR)/vendor
TBLD      := $(TEST_DIR)/build
# Stubs must come before vendor/include so they shadow real glad/GLFW headers.
TFLAGS    := -std=c++20 $(WARN_FLAGS) -Werror -I$(STUB_DIR) -I./src -I./vendor/include/nlohmann -I$(CATCH_DIR) -O0
TEST_SRCS := $(TEST_DIR)/test_main.cpp \
             $(TEST_DIR)/test_math.cpp \
             $(TEST_DIR)/test_serializer.cpp \
             $(TEST_DIR)/test_distributions.cpp
TEST_BIN  := $(TBLD)/run_tests

.PHONY: test
test: $(TEST_BIN)
	@tmp=$$(mktemp); \
	 $(TEST_BIN) 2>/dev/null > "$$tmp"; status=$$?; \
	 grep -v '^\[ProjectSerializer\]' "$$tmp"; \
	 rm -f "$$tmp"; \
	 exit $$status

$(TEST_BIN): $(TEST_SRCS) $(TBLD)/mathStructs.o $(TBLD)/projectSerializer.o
	$(CXX) $(TFLAGS) $^ -o $@

$(TBLD)/mathStructs.o: src/mathStructs.cpp | $(TBLD)
	$(CXX) $(TFLAGS) -c $< -o $@

$(TBLD)/projectSerializer.o: src/projectSerializer.cpp | $(TBLD)
	$(CXX) $(TFLAGS) -c $< -o $@

$(TBLD):
	@mkdir -p $@

.PHONY: mango

mango: build
	mangohud ./$(OUT)

.PHONY: all build debug run mango mango-log clean

mango: build
	mangohud ./$(OUT)

mango-log: build
	@mkdir -p mango_logs
	MANGOHUD_CONFIG=output_folder=./mango_logs,log_duration=60 mangohud ./$(OUT)
