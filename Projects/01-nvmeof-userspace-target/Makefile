# NVMe/TCP build — two binaries from shared headers.
# Educational project: clarity over micro-optimization.

CC      ?= gcc
CFLAGS  ?= -std=c11 -Wall -Wextra -O2 -Iinclude -pthread
BIN_DIR := build

TARGET_BIN    := $(BIN_DIR)/nvmeof_target
INITIATOR_BIN := $(BIN_DIR)/nvmeof_initiator

.PHONY: all clean run-target run-initiator

all: $(TARGET_BIN) $(INITIATOR_BIN)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(TARGET_BIN): src/target.c include/*.h | $(BIN_DIR)
	$(CC) $(CFLAGS) src/target.c -o $@

$(INITIATOR_BIN): src/initiator.c include/*.h | $(BIN_DIR)
	$(CC) $(CFLAGS) src/initiator.c -o $@

# Convenience targets. Start the target in one shell, the initiator in another.
run-target: $(TARGET_BIN)
	$(TARGET_BIN) 4420

run-initiator: $(INITIATOR_BIN)
	$(INITIATOR_BIN) 127.0.0.1 4420

clean:
	rm -rf $(BIN_DIR)
