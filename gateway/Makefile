APP      := orchgateway
CC       := gcc
CXX      := g++

# Build mode:
#   release (default)  -O2, no debug info, unused sections dropped, stripped
#   debug              -O0 -g3, for gdb
#   profile            -O2 -g with frame pointers, not stripped, for perf
BUILD ?= release

# CPU tuning, e.g. MCPU=cortex-a53 (RPi 3B / Orange Pi Zero 3) or MCPU=native
# when building on the target. Defaults to cortex-a53 for aarch64 cross builds.
MCPU ?=

WARN_FLAGS := -Wall -Wextra

ifeq ($(BUILD),release)
    OPT_FLAGS  := -O2 -DNDEBUG -g0 -ffunction-sections -fdata-sections
    LD_OPT     := -Wl,--gc-sections -s
else ifeq ($(BUILD),debug)
    OPT_FLAGS  := -O0 -g3
    LD_OPT     :=
else ifeq ($(BUILD),profile)
    OPT_FLAGS  := -O2 -g -fno-omit-frame-pointer
    LD_OPT     :=
else
    $(error BUILD must be release, debug or profile)
endif

SRC_DIR   := src
RES_DIR   := resources
BUILD_DIR := build

# Resource: default config embedded as a C byte array
RESOURCE_JSON := $(RES_DIR)/default_config.json
RESOURCE_H    := $(SRC_DIR)/default_config_data.h

# Non-release objects go to a sub-directory so modes never mix
ifneq ($(BUILD),release)
    BUILD_DIR := $(BUILD_DIR)/$(BUILD)
endif

# Source files
SRCS_C   := $(wildcard $(SRC_DIR)/*.c)
SRCS_CPP := $(wildcard $(SRC_DIR)/*.cpp)

OBJS := $(patsubst $(SRC_DIR)/%.c,  $(BUILD_DIR)/%.o, $(SRCS_C))  \
        $(patsubst $(SRC_DIR)/%.cpp, $(BUILD_DIR)/%.o, $(SRCS_CPP))

DEPS := $(OBJS:.o=.d)

# Cross-compilation:
#   ./tools/build-cross-deps.sh            (once: static deps into cross/<triple>)
#   make CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu
ifdef CROSS_PREFIX
    CC  := $(CROSS_PREFIX)gcc
    CXX := $(CROSS_PREFIX)g++
    # Separate object directory so native and cross builds never mix
    CROSS_TRIPLE := $(patsubst %-,%,$(CROSS_PREFIX))
    BUILD_DIR := build/$(CROSS_TRIPLE)$(if $(filter-out release,$(BUILD)),/$(BUILD))
    ifeq ($(CROSS_TRIPLE),aarch64-linux-gnu)
        ifeq ($(MCPU),)
            MCPU := cortex-a53
        endif
    endif
    OBJS := $(patsubst $(SRC_DIR)/%.c,  $(BUILD_DIR)/%.o, $(SRCS_C))  \
            $(patsubst $(SRC_DIR)/%.cpp, $(BUILD_DIR)/%.o, $(SRCS_CPP))
    DEPS := $(OBJS:.o=.d)
endif

CPU_FLAGS := $(if $(MCPU),-mcpu=$(MCPU))
CFLAGS    := $(WARN_FLAGS) $(OPT_FLAGS) $(CPU_FLAGS) -std=c11 -D_POSIX_C_SOURCE=200809L
CXXFLAGS  := $(WARN_FLAGS) $(OPT_FLAGS) $(CPU_FLAGS) -std=c++14

# ---- Library paths -----------------------------------------------------------

ifdef CROSS_DEPS
# Static dependencies built by tools/build-cross-deps.sh. libstdc++/libgcc are
# linked statically too: the binary only needs the target's glibc.
CROSS_DEPS_DIR := $(abspath $(CROSS_DEPS))
RF24_INC     := $(CROSS_DEPS_DIR)/include/RF24
RF24_LIBS    := $(CROSS_DEPS_DIR)/lib/librf24.a
SACN_INC     := $(CROSS_DEPS_DIR)/include
SACN_LIB     := $(CROSS_DEPS_DIR)/lib
CJSON_CFLAGS := -I$(CROSS_DEPS_DIR)/include
CJSON_LIBS   := $(CROSS_DEPS_DIR)/lib/libcjson.a
# libsystemd (sd-bus) stays dynamic. Its own dependencies (libcap, lz4,
# zstd, gcrypt...) are on every target but not here: don't resolve them.
SYSTEMD_CFLAGS := -I$(CROSS_DEPS_DIR)/include
SYSTEMD_LIBS   := -L$(CROSS_DEPS_DIR)/lib -lsystemd -Wl,--allow-shlib-undefined
LDFLAGS_EXTRA := -static-libstdc++ -static-libgcc
else
# RF24
RF24_INC  := $(firstword $(wildcard /usr/include/RF24 /usr/local/include/RF24))
RF24_LIBS := -lrf24

# sACN + EtcPal (ETC Labs)
SACN_INC := /usr/local/include
SACN_LIB := /usr/local/lib

# cJSON (system package)
CJSON_CFLAGS := $(shell pkg-config --cflags libcjson 2>/dev/null)
CJSON_LIBS   := $(shell pkg-config --libs   libcjson 2>/dev/null || echo -lcjson)

# libsystemd (sd-bus): D-Bus control interface
SYSTEMD_CFLAGS := $(shell pkg-config --cflags libsystemd 2>/dev/null)
SYSTEMD_LIBS   := $(shell pkg-config --libs   libsystemd 2>/dev/null || echo -lsystemd)
LDFLAGS_EXTRA :=
endif

# --------------------------------------------------------------------------

.PHONY: all clean install deb check-deps help

all: check-deps $(BUILD_DIR)/$(APP)

# ---- Dependency checks -------------------------------------------------------

check-deps:
	@command -v $(CC) >/dev/null 2>&1 || \
	  { echo "ERROR: $(CC) not found. Install: sudo apt-get install build-essential"; exit 1; }
	@command -v xxd >/dev/null 2>&1 || \
	  { echo "ERROR: xxd not found. Install: sudo apt-get install xxd"; exit 1; }
ifndef CROSS_DEPS
	@pkg-config --exists libcjson 2>/dev/null || \
	  { echo "ERROR: cJSON not found. Install: sudo apt-get install libcjson-dev"; exit 1; }
	@pkg-config --exists libsystemd 2>/dev/null || \
	  { echo "ERROR: libsystemd not found. Install: sudo apt-get install libsystemd-dev"; exit 1; }
else
	@test -f $(CJSON_LIBS) || \
	  { echo "ERROR: $(CJSON_LIBS) not found. Run tools/build-cross-deps.sh"; exit 1; }
	@test -f $(CROSS_DEPS_DIR)/include/systemd/sd-bus.h || \
	  { echo "ERROR: sd-bus.h not found in $(CROSS_DEPS). Run tools/build-cross-deps.sh"; exit 1; }
endif
	@test -n "$(RF24_INC)" || \
	  { echo "ERROR: RF24 headers not found. See gateway/docs/INSTALL.md"; exit 1; }
	@test -f $(SACN_INC)/sacn/receiver.h || \
	  { echo "ERROR: sACN headers not found at $(SACN_INC)/sacn/."; \
	    echo "  Build from source: https://github.com/ETCLabs/sACN"; \
	    echo "  See gateway/docs/INSTALL.md"; exit 1; }
	@test -f $(SACN_LIB)/libsACN.a || \
	  { echo "ERROR: libsACN.a not found at $(SACN_LIB)."; \
	    echo "  Build from source: https://github.com/ETCLabs/sACN"; exit 1; }

# ---- Embedded resource -------------------------------------------------------

$(RESOURCE_H): $(RESOURCE_JSON)
	@mkdir -p $(SRC_DIR)
	xxd -i $< | sed 's/resources_default_config_json/default_config_data/g' > $@
	@echo "Generated $@"

# ---- Compilation -------------------------------------------------------------

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(RESOURCE_H)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CJSON_CFLAGS) $(SYSTEMD_CFLAGS) \
	      -I$(SRC_DIR) -I$(SACN_INC) \
	      -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.cpp $(RESOURCE_H)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) \
	       -I$(SRC_DIR) -I$(RF24_INC) -I$(SACN_INC) \
	       -MMD -MP -c $< -o $@

-include $(DEPS)

# ---- Linking -----------------------------------------------------------------
# Link order: sACN depends on EtcPal; both are static.
# System libs: pthread (sACN threads), m (math), rt (clock_gettime on older libc)

$(BUILD_DIR)/$(APP): $(OBJS)
	$(CXX) $^ \
	       -L$(SACN_LIB) -lsACN -lEtcPal \
	       $(RF24_LIBS) \
	       $(CJSON_LIBS) \
	       $(SYSTEMD_LIBS) \
	       -lpthread -lm -lrt $(LDFLAGS_EXTRA) $(LD_OPT) \
	       -o $@
	@echo "Built: $@"

# ---- Install -----------------------------------------------------------------

install: $(BUILD_DIR)/$(APP)
	install -m 755 $(BUILD_DIR)/$(APP) /usr/local/bin/$(APP)
	@test -f /etc/$(APP).json || \
	  install -m 644 $(RES_DIR)/default_config.json /etc/$(APP).json
	install -m 644 systemd/$(APP).service /etc/systemd/system/
	systemctl daemon-reload
	@echo "Installed $(APP). Enable with: systemctl enable --now $(APP)"

# ---- Debian package ----------------------------------------------------------
# make deb [CROSS_PREFIX=... CROSS_DEPS=...]  →  $(BUILD_DIR)/orchgateway_<ver>_<arch>.deb

ifdef CROSS_PREFIX
    DEB_ARCH ?= $(or $(if $(filter aarch64-%,$(CROSS_TRIPLE)),arm64), \
                     $(if $(filter arm-%hf,$(CROSS_TRIPLE)),armhf), \
                     $(if $(filter x86_64-%,$(CROSS_TRIPLE)),amd64))
else
    DEB_ARCH ?= $(shell dpkg --print-architecture 2>/dev/null)
endif

deb: all
	@test -n "$(DEB_ARCH)" || { echo "ERROR: set DEB_ARCH (arm64, armhf...)"; exit 1; }
	@test "$(BUILD)" = release || echo "WARNING: packaging a $(BUILD) build"
	OBJDUMP=$(CROSS_PREFIX)objdump tools/build-deb.sh $(BUILD_DIR)/$(APP) $(DEB_ARCH) $(BUILD_DIR)

# ---- Misc --------------------------------------------------------------------

clean:
	rm -rf $(BUILD_DIR) $(RESOURCE_H)

help:
	@echo "Targets:"
	@echo "  all        Build $(APP) (default)"
	@echo "  install    Install binary, config and systemd service"
	@echo "  deb        Build a Debian package (build/.../orchgateway_<ver>_<arch>.deb)"
	@echo "  clean      Remove build artefacts"
	@echo ""
	@echo "Cross-compile: ./tools/build-cross-deps.sh  (once)"
	@echo "               make CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu"
	@echo "Custom CC:     make CC=gcc-12 CXX=g++-12"
	@echo "Build mode:    make BUILD=release|debug|profile   (default: release)"
	@echo "CPU tuning:    make MCPU=native   (cortex-a53 by default for aarch64 cross)"
