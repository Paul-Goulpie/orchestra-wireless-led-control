# orchgateway-web — Go server with the Svelte UI embedded
#
#   make            UI + native binary          → build/orchgateway-web
#   make ARCH=arm64 UI + cross binary           → build/arm64/orchgateway-web
#   make deb ARCH=arm64                         → build/arm64/orchgateway-web_<ver>_arm64.deb
#   make dev        UI dev server (Vite), API proxied to ORCHWEB_TARGET
#
# Requirements: Go >= 1.18, Node.js >= 20 (npm).

ARCH ?=
VERSION := $(shell sed -n 's/^const version = "\(.*\)"/\1/p' main.go)

ifeq ($(ARCH),)
    OUT_DIR := build
    GOENV   :=
    DEB_ARCH := $(shell dpkg --print-architecture 2>/dev/null)
else ifeq ($(ARCH),arm64)
    OUT_DIR := build/arm64
    GOENV   := GOOS=linux GOARCH=arm64
    DEB_ARCH := arm64
else ifeq ($(ARCH),armhf)
    OUT_DIR := build/armhf
    GOENV   := GOOS=linux GOARCH=arm GOARM=7
    DEB_ARCH := armhf
else ifeq ($(ARCH),amd64)
    OUT_DIR := build/amd64
    GOENV   := GOOS=linux GOARCH=amd64
    DEB_ARCH := amd64
else
    $(error ARCH must be arm64, armhf or amd64)
endif

GO_SRCS := $(wildcard *.go) go.mod go.sum
UI_SRCS := $(shell find ui/src ui/public -type f 2>/dev/null) ui/index.html ui/vite.config.js ui/package.json

.PHONY: all ui dev deb screenshots clean

all: $(OUT_DIR)/orchgateway-web

ui: ui/dist/index.html

ui/node_modules: ui/package.json ui/package-lock.json
	cd ui && npm ci
	@touch $@

ui/dist/index.html: ui/node_modules $(UI_SRCS)
	cd ui && npm run build

$(OUT_DIR)/orchgateway-web: ui/dist/index.html $(GO_SRCS)
	@mkdir -p $(OUT_DIR)
	$(GOENV) CGO_ENABLED=0 go build -trimpath -ldflags "-s -w" -o $@ .
	@echo "Built: $@ ($(VERSION))"

deb: $(OUT_DIR)/orchgateway-web
	@test -n "$(DEB_ARCH)" || { echo "ERROR: set ARCH"; exit 1; }
	tools/build-deb.sh $(OUT_DIR)/orchgateway-web $(DEB_ARCH) $(OUT_DIR)

dev: ui/node_modules
	cd ui && npm run dev

# Regenerate docs/images/web/*.png from the demo (needs google-chrome)
screenshots:
	$(MAKE) ARCH=
	tools/screenshots.sh

clean:
	rm -rf build ui/dist
