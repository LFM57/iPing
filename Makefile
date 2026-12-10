CC       ?= gcc
PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin

CFLAGS   ?= -O2
WARNFLAGS := -Wall -Wextra -Werror
STDFLAGS  := -std=gnu11
DEPFLAGS  := -MMD -MP
ALL_CFLAGS := $(STDFLAGS) $(WARNFLAGS) $(DEPFLAGS) $(CFLAGS)
LDLIBS    := -lm

BUILD_DIR := build
TARGET    := iping
SRCS      := src/main.c src/proc.c src/ptrace_ping.c src/stats.c src/ui.c
OBJS      := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SRCS))
DEPS      := $(OBJS:.o=.d)

TEST_TARGET := tests/dummy_target

.PHONY: all clean install test

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TEST_TARGET): tests/dummy_target.c
	$(CC) $(STDFLAGS) $(WARNFLAGS) -O2 -pthread -o $@ $<

test: $(TARGET) $(TEST_TARGET)
	./tests/run_tests.sh

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_TARGET)

-include $(DEPS)
