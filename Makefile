export BRIDGE_DEBUG ?= 0

SCRIPT_DIR := $(dir $(realpath $(lastword $(MAKEFILE_LIST))))

export OUTROOT := $(SCRIPT_DIR)/dist

.PHONY: dist build clean

dist: clean build
	cp $(SCRIPT_DIR)/scripts/* $(OUTROOT)

build:
	@mkdir -p $(OUTROOT)
	$(MAKE) -j$(shell nproc) -C src build

clean:
	$(MAKE) -C src clean
	rm -rf $(OUTROOT)
