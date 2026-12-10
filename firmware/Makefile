# ============================================================
# Orchestra Wireless LED Control — Node Firmware Build
# Uses arduino-cli
# ============================================================

SKETCH     := .
FQBN       := arduino:avr:nano:cpu=atmega328
PORT       ?= /dev/ttyUSB0
BAUD       ?= 115200
# Radio data rate in kbps: 250 | 1000 | 2000 (must match the gateway data_rate)
RADIO_RATE_KBPS ?= 1000
# Periodic statistics report on the serial port: 1 = on, 0 = off
STATS ?= 1
CLI        := arduino-cli
OUTPUT_DIR := build

# ============================================================
#  arduino-cli detection
# ============================================================
# Search order: repo-local bin/ → /usr/local/bin → PATH (first match wins)
ARDUINO_CLI_BIN := $(firstword \
  $(wildcard ../bin/$(CLI)) \
  $(wildcard /usr/local/bin/$(CLI)) \
  $(shell which $(CLI) 2>/dev/null))

define ARDUINO_CLI_INSTALL_MSG

  ERROR: arduino-cli not found in PATH.

  Install (Linux):
    curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | sh
    sudo mv bin/arduino-cli /usr/local/bin/

  First-time setup:
    arduino-cli config init
    arduino-cli core update-index
    arduino-cli core install arduino:avr   # ATmega328P support

  Then install project libraries:
    make libs

endef
export ARDUINO_CLI_INSTALL_MSG

.PHONY: check-cli all compile upload flash monitor clean libs help

check-cli:
	@test -n "$(ARDUINO_CLI_BIN)" || { echo "$$ARDUINO_CLI_INSTALL_MSG"; exit 1; }

# ============================================================
#  Targets
# ============================================================
all: compile

## Install required libraries
libs: check-cli
	$(CLI) lib install "FastLED"
	$(CLI) lib install "RF24"

## Compile the sketch
compile: check-cli
	$(CLI) compile \
		--fqbn $(FQBN) \
		--output-dir $(OUTPUT_DIR) \
		--build-property "build.extra_flags=-DSERIAL_TX_BUFFER_SIZE=256 -DRADIO_RATE_KBPS=$(RADIO_RATE_KBPS) -DSTATS_ENABLED=$(STATS)" \
		--clean \
		$(SKETCH)

## Upload to the board
upload: check-cli
	$(CLI) upload \
		--fqbn $(FQBN) \
		--port $(PORT) \
		--input-dir $(OUTPUT_DIR) \
		$(SKETCH)

## Compile + upload in one step
flash: compile upload

## Open serial monitor
monitor: check-cli
	$(CLI) monitor \
		--port $(PORT) \
		--config baudrate=$(BAUD)

## Remove build artefacts
clean:
	rm -rf $(OUTPUT_DIR)

## Show help
help:
	@echo ""
	@echo "Targets:"
	@echo "  libs     - install Arduino libraries (FastLED, RF24)"
	@echo "  compile  - compile sketch"
	@echo "  upload   - upload to board"
	@echo "  flash    - compile + upload"
	@echo "  monitor  - open serial monitor"
	@echo "  clean    - remove build artefacts"
	@echo ""
	@echo "Variables:"
	@echo "  PORT=$(PORT)   serial port"
	@echo "  BAUD=$(BAUD)      serial baud rate"
	@echo "  RADIO_RATE_KBPS=$(RADIO_RATE_KBPS)  radio data rate: 250 | 1000 | 2000 (match the gateway)"
	@echo "  STATS=$(STATS)          periodic statistics report: 1 = on, 0 = off"
	@echo ""
	@echo "Example:"
	@echo "  make flash PORT=/dev/ttyUSB0"
	@echo ""
