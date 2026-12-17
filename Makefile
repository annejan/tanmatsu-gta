# SPDX-FileCopyrightText: 2024 Nicolai Electronics
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: CC0-1.0
#
# tanmatsu-gta: tanmatsu-dethrace's Makefile (e25862f), for the Tanmatsu
# only, with the badge targets from port-kit.mk. There are no flash,
# flashmonitor, erase or monitor targets of its own: a Tanmatsu app goes on
# the badge over badgelink, never over a serial port.

# Device parameters
DEVICE ?= tanmatsu

# Application metadata
APP_SLUG ?= com.annejan.openrw
APP_TITLE ?= OpenRW
APP_REVISION ?= 1
APP_DIR ?= /int/apps/$(APP_SLUG)

# Build parameters
# RELEASE=1: no log or console (sdkconfigs/release, which keeps the crash
# record), in a build folder of its own, with RW_TANMATSU_RELEASE defined.
RELEASE ?= 0
ifeq ($(RELEASE), 1)
VARIANT := -release
VARIANT_SDKCONFIG := ;sdkconfigs/release
endif
# The 512 KB L2 cache (tanmatsu-dethrace NOTES build 41: 12 to 14% faster
# than 256 KB for a software rasteriser), except with CACHE=256: ESP-IDF's
# default, as tanmatsu-halflife runs it (NOTES, badge builds 2 and 3).
CACHE ?= 512
ifeq ($(CACHE), 256)
VARIANT := $(VARIANT)-cache256
else
VARIANT_SDKCONFIG := $(VARIANT_SDKCONFIG);sdkconfigs/cache512
endif
IDF_VERSION ?= v6.0.2
BUILD ?= build/$(DEVICE)$(VARIANT)
SDKCONFIG_DEFAULTS ?= sdkconfigs/general;sdkconfigs/$(DEVICE)$(VARIANT_SDKCONFIG)
SDKCONFIG ?= sdkconfig_$(DEVICE)$(VARIANT)

# SDK: a .IDF_PATH file, then ./esp-idf, then an EIM install
IDF_PATH ?= $(shell if [ -f .IDF_PATH ]; then cat .IDF_PATH; elif [ -d "`pwd`/esp-idf" ]; then echo "`pwd`/esp-idf"; else echo '$(HOME)/.espressif/$(IDF_VERSION)/esp-idf'; fi)
IDF_TOOLS_PATH ?= $(shell if [ -f .IDF_TOOLS_PATH ]; then cat .IDF_TOOLS_PATH; elif [ -d "`pwd`/esp-idf-tools" ]; then echo "`pwd`/esp-idf-tools"; else echo '$(HOME)/.espressif/tools'; fi)
IDF_SOURCE ?= $(shell if [ -f .IDF_PATH ] || [ -d "`pwd`/esp-idf" ]; then echo '$(IDF_PATH)/export.sh'; else echo '$(HOME)/.espressif/tools/activate_idf_$(IDF_VERSION).sh'; fi)
IDF_EXPORT_QUIET ?= 1
IDF_GITHUB_ASSETS ?= dl.espressif.com/github_assets

MAKEFLAGS += --silent
SHELL := /usr/bin/env bash

ifeq ($(DEVICE), tanmatsu)
IDF_TARGET ?= esp32p4
else
$(error "This port runs on the Tanmatsu only: DEVICE=tanmatsu")
endif

# ENTRY_WAIT=<ms>: the entry waits that long before ESP-IDF starts, so OpenOCD
# can attach to a build that resets early (ESP-IDF then halts on a panic).
ENTRY_WAIT ?= 0
# PERF=1: the log tells every 5 s what the two cores do while they draw
# (components/openrw/port/rw_perf.cpp).
PERF ?= 0
IDF_PARAMS := -B $(BUILD) -DRW_ENTRY_WAIT_MS=$(ENTRY_WAIT) -DRW_PERF=$(PERF) -DRW_TANMATSU_RELEASE=$(RELEASE) -DDEVICE=$(DEVICE) -DSDKCONFIG_DEFAULTS="$(SDKCONFIG_DEFAULTS)" -DSDKCONFIG=$(SDKCONFIG) -DIDF_TARGET=$(IDF_TARGET)

export IDF_PATH
export IDF_TOOLS_PATH
export IDF_GITHUB_ASSETS
export IDF_EXPORT_QUIET

.PHONY: all
all: build

.PHONY: check-sdk
check-sdk:
	@if test -d $(IDF_PATH); then \
		printf '%s\n' "ESP-IDF $(IDF_VERSION) found!"; \
	else \
		printf 'ESP-IDF SDK not found. %s\n' "Install ESP-IDF $(IDF_VERSION) and put its path in .IDF_PATH." >&2; \
		exit 1; \
	fi

.PHONY: build
build: check-sdk
	source "$(IDF_SOURCE)" >/dev/null && idf.py $(IDF_PARAMS) build

.PHONY: reconfigure
reconfigure: check-sdk
	source "$(IDF_SOURCE)" >/dev/null && idf.py $(IDF_PARAMS) reconfigure

.PHONY: menuconfig
menuconfig:
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) menuconfig

.PHONY: size
size:
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) size

# An existing sdkconfig_<device> wins over the fragments: delete it with the
# build folder.
.PHONY: clean
clean:
	rm -rf $(BUILD)
	rm -f sdkconfig_*

.PHONY: fullclean
fullclean: clean
	rm -rf build managed_components

APP_EXECUTABLE ?= openrw.bin

include port-kit/port-kit.mk
