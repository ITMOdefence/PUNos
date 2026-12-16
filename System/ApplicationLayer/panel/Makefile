CC ?= cc
AR ?= ar

ROOT := ../../..
APPFRAMEWORK := ../appframework
UILIB := ../uilib
CORE := $(ROOT)/System/SystemLibs/libcore
MEM := $(ROOT)/System/SystemLibs/libmem
STR := $(ROOT)/System/SystemLibs/libstr
TIME := $(ROOT)/System/SystemLibs/libtime
FILE := $(ROOT)/System/SystemLibs/libfile
DB := $(ROOT)/System/SystemLibs/libdb
EVENT := $(ROOT)/System/SystemLibs/libeventloop
IPC := $(ROOT)/System/SpecialLibs/ipclib
PROTOCOL := $(ROOT)/GUI/Protocols
CAMSERV := $(ROOT)/System/SystemServices/camserv
NATIVE := $(ROOT)/System/NativeRuntime
CRT := $(NATIVE)/CRT
SYSCALL := $(NATIVE)/SyscallWrappers
BUILD := build
PROGRAM := $(BUILD)/system-panel

CPPFLAGS := -Iinclude -I$(APPFRAMEWORK)/include -I$(UILIB)/include \
            -I$(PROTOCOL)/include -I$(CAMSERV)/include -I$(IPC)/include \
            -I$(CORE)/include -I$(MEM)/include -I$(STR)/include \
            -I$(TIME)/include -I$(FILE)/include -I$(DB)/include \
            -I$(EVENT)/include -I$(SYSCALL)/include -I$(NATIVE)/include
CFLAGS := -std=c11 -ffreestanding -nostdinc -fno-builtin \
          -fno-stack-protector -fno-pic -m64 -Wall -Wextra -Werror \
          -fno-tree-loop-distribute-patterns

.PHONY: all clean dependencies
all: $(PROGRAM)

$(BUILD):
	mkdir -p $@

$(BUILD)/main.o: src/main.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

dependencies:
	$(MAKE) -C $(APPFRAMEWORK) all
	$(MAKE) -C $(UILIB) all
	$(MAKE) -C $(PROTOCOL) all
	$(MAKE) -C $(IPC) all
	$(MAKE) -C $(EVENT) all
	$(MAKE) -C $(TIME) all
	$(MAKE) -C $(FILE) all
	$(MAKE) -C $(DB) all
	$(MAKE) -C $(STR) all
	$(MAKE) -C $(MEM) all
	$(MAKE) -C $(CORE) all
	$(MAKE) -C $(CRT) all
	$(MAKE) -C $(SYSCALL) all

$(PROGRAM): $(BUILD)/main.o dependencies
	$(CC) -nostdlib -no-pie -Wl,-e,_start $(CRT)/build/crt0.o \
	    $(BUILD)/main.o -Wl,--start-group \
	    $(UILIB)/build/libuilib.a $(APPFRAMEWORK)/build/libappframework.a \
	    $(PROTOCOL)/build/libpunos_gui_protocol.a \
	    $(IPC)/build/libpunos_special_ipc.a \
	    $(DB)/build/libpunos_db.a $(FILE)/build/libpunos_file.a \
	    $(EVENT)/build/libpunos_eventloop.a $(TIME)/build/libpunos_time.a \
	    $(STR)/build/libpunos_str.a $(MEM)/build/libpunos_mem.a \
	    $(CORE)/build/libpunos_core.a \
	    $(CRT)/build/libpunos_crt.a $(SYSCALL)/build/libpunos_syscall.a \
	    -Wl,--end-group -o $@

clean:
	rm -rf $(BUILD)
