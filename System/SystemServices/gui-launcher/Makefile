CC ?= cc
PUNOS_DIR ?= ../../..
APP := $(PUNOS_DIR)/System/ApplicationLayer
NATIVE := $(PUNOS_DIR)/System/NativeRuntime
SYSLIB := $(PUNOS_DIR)/System/SystemLibs
SPECIAL := $(PUNOS_DIR)/System/SpecialLibs
CRT0 := $(NATIVE)/CRT/build/crt0.o
CRT := $(NATIVE)/CRT/build/libpunos_crt.a
SYSCALL := $(NATIVE)/SyscallWrappers/build/libpunos_syscall.a
PROGRAM := build/gui-launcher

CPPFLAGS := -I$(APP)/appframework/include -I$(SYSLIB)/libcore/include \
            -I$(SYSLIB)/libmem/include -I$(SYSLIB)/libstr/include \
            -I$(SYSLIB)/libtime/include -I$(SYSLIB)/libeventloop/include \
            -I$(SYSLIB)/libprocess/include -I$(SPECIAL)/ipclib/include \
            -I$(NATIVE)/SyscallWrappers/include -I$(NATIVE)/include
CFLAGS := -std=c11 -ffreestanding -nostdinc -fno-builtin \
          -fno-stack-protector -fno-pic -m64 -Wall -Wextra -Werror \
          -fno-tree-loop-distribute-patterns

LIBS := $(APP)/appframework/build/libappframework.a \
        $(SPECIAL)/ipclib/build/libpunos_special_ipc.a \
        $(SYSLIB)/libeventloop/build/libpunos_eventloop.a \
        $(SYSLIB)/libtime/build/libpunos_time.a \
        $(SYSLIB)/libstr/build/libpunos_str.a \
        $(SYSLIB)/libmem/build/libpunos_mem.a \
        $(SYSLIB)/libcore/build/libpunos_core.a \
        $(CRT) $(SYSCALL)

.PHONY: all clean
all: $(PROGRAM)

build:
	mkdir -p $@

build/main.o: src/main.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(PROGRAM): build/main.o
	$(MAKE) -C $(APP)/appframework all
	$(MAKE) -C $(SPECIAL)/ipclib all
	$(MAKE) -C $(SYSLIB)/libeventloop all
	$(MAKE) -C $(SYSLIB)/libtime all
	$(MAKE) -C $(SYSLIB)/libstr all
	$(MAKE) -C $(SYSLIB)/libmem all
	$(MAKE) -C $(SYSLIB)/libcore all
	$(MAKE) -C $(NATIVE)/CRT all
	$(MAKE) -C $(NATIVE)/SyscallWrappers all
	$(CC) -nostdlib -no-pie -Wl,-e,_start $(CRT0) $< \
		-Wl,--start-group $(LIBS) -Wl,--end-group -o $@

clean:
	rm -rf build
