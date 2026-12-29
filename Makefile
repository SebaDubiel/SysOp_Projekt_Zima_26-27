CC      := gcc
CFLAGS  := -std=c11 -D_XOPEN_SOURCE=700 -Wall -Wextra -pedantic -g -Iinclude
LDFLAGS :=

CXX      := g++
CXXFLAGS := -std=c++17 -D_XOPEN_SOURCE=700 -Wall -Wextra -O2 -Iinclude

SRC_DIR := src
OBJ_DIR := build
BIN_DIR := bin

ENTRY_NAMES := main zawiadowca kasa maszynista pasazer
ENTRY_SRCS  := $(addprefix $(SRC_DIR)/,$(addsuffix .c,$(ENTRY_NAMES)))
ALL_SRCS    := $(wildcard $(SRC_DIR)/*.c)
COMMON_SRCS := $(filter-out $(ENTRY_SRCS),$(ALL_SRCS))
COMMON_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(COMMON_SRCS))

TARGETS := $(BIN_DIR)/metro \
           $(BIN_DIR)/zawiadowca \
           $(BIN_DIR)/kasa \
           $(BIN_DIR)/maszynista \
           $(BIN_DIR)/pasazer

.PHONY: all clean rebuild monitor

all: $(TARGETS)

$(BIN_DIR)/metro: $(OBJ_DIR)/main.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/zawiadowca: $(OBJ_DIR)/zawiadowca.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/kasa: $(OBJ_DIR)/kasa.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/maszynista: $(OBJ_DIR)/maszynista.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BIN_DIR)/pasazer: $(OBJ_DIR)/pasazer.o $(COMMON_OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR) $(BIN_DIR):
	mkdir -p $@

monitor: $(BIN_DIR)/monitor

$(BIN_DIR)/monitor: tools/monitor.cpp $(OBJ_DIR)/ipc.o $(OBJ_DIR)/common.o | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $^ -o $@

clean:
	rm -rf $(OBJ_DIR) $(BIN_DIR) *.log

rebuild: clean all
