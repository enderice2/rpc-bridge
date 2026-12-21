CC      := x86_64-w64-mingw32-gcc
WINDRES := x86_64-w64-mingw32-windres

BUILD_DIR ?= build
OBJROOT   := $(BUILD_DIR)/obj
DEPROOT   := $(BUILD_DIR)/dep
OUTROOT   ?= $(BUILD_DIR)

C_SOURCES   = $(shell find ./ -type f -name '*.c' -print  2>/dev/null)
RC_SOURCES  = $(shell find ./ -type f -name '*.rc' -print 2>/dev/null)

C_OBJS  := $(addprefix $(OBJROOT)/,$(C_SOURCES:.c=.o))
RC_OBJS := $(addprefix $(OBJROOT)/,$(RC_SOURCES:.rc=.res))

OBJS := $(C_OBJS) $(RC_OBJS)
DEPS := $(patsubst $(OBJROOT)/%.o,$(DEPROOT)/%.d,$(C_OBJS))

# Inside CI where git is not available, we can use GIT_DEFAULT_HEAD_MESSAGE to set a default value for GIT_COMMIT and GIT_BRANCH.
GIT_DEFAULT_HEAD_MESSAGE ?= unknown
GIT_COMMIT = $(shell git rev-parse --short HEAD      2>/dev/null || echo $(GIT_DEFAULT_HEAD_MESSAGE))
GIT_BRANCH = $(shell git rev-parse --abbrev-ref HEAD 2>/dev/null || echo $(GIT_DEFAULT_HEAD_MESSAGE))

CFLAGS := \
	-std=c17 \
	-DGIT_COMMIT='"$(GIT_COMMIT)"' \
	-DGIT_BRANCH='"$(GIT_BRANCH)"'

LDFLAGS := \
	-lgdi32 \
	-lws2_32 \
	-lversion \
	-ladvapi32 \
	-Wl,--export-all-symbols

WARNFLAGS := \
	-Wno-int-conversion \
	-Wno-incompatible-pointer-types

ifeq ($(BRIDGE_DEBUG),1)
CFLAGS += -DBRIDGE_DEBUG=1
DBGFLAGS = -g -O0 -ggdb3 -Wall
endif

# The compiler flags are part of the build state, but make cannot see a
# changed variable. Keep a stamp that is rewritten only when BRIDGE_DEBUG
# changes, and make every object depend on it.
CONFIG_STAMP := $(BUILD_DIR)/.build-config
CONFIG_VALUE := BRIDGE_DEBUG=$(if $(filter 1,$(BRIDGE_DEBUG)),1,0)

.PHONY: FORCE
FORCE:

$(CONFIG_STAMP): FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(CONFIG_VALUE)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

all: build

build: $(OUTROOT)/bridge.exe

$(OUTROOT)/bridge.exe: $(OBJS) $(CONFIG_STAMP)
	$(CC) $(OBJS) $(LDFLAGS) $(WARNFLAGS) $(DBGFLAGS) -o $@

$(OBJROOT)/%.o: %.c $(CONFIG_STAMP)
	@mkdir -p $(dir $@) $(dir $(DEPROOT)/$*)
	$(CC) $(CFLAGS) -MMD -MP -MF $(DEPROOT)/$*.d $(WARNFLAGS) $(DBGFLAGS) -c $< -o $@

$(OBJROOT)/%.res: %.rc
	@mkdir -p $(dir $@) $(dir $(DEPROOT)/$*)
	$(WINDRES) $< -O coff -o $@

-include $(DEPS)

clean:
	rm -rf $(BUILD_DIR)
