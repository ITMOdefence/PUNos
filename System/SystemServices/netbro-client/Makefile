CC ?= cc
NATIVE := ../../NativeRuntime
CRT := $(NATIVE)/CRT
SYSCALL := $(NATIVE)/SyscallWrappers
CRT0 := $(CRT)/build/crt0.o
LIBS := $(CRT)/build/libpunos_crt.a $(SYSCALL)/build/libpunos_syscall.a
CPPFLAGS += -I$(SYSCALL)/include
CFLAGS := -std=c11 -ffreestanding -nostdinc -fno-builtin -fno-stack-protector \
          -fno-pic -m64 -Wall -Wextra -Werror
PROGRAM := build/netbro-client
OBJECTS := $(addprefix build/,main.o local.o ws.o io.o message.o)

.PHONY: all dependencies runtime-test check clean
all: $(PROGRAM)

dependencies:
	$(MAKE) -C $(CRT) all
	$(MAKE) -C $(SYSCALL) all

$(CRT0) $(LIBS): dependencies

build/%.o: src/%.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(PROGRAM): $(OBJECTS) $(CRT0) $(LIBS)
	$(CC) -nostdlib -static -no-pie -Wl,-e,_start $(CRT0) $(OBJECTS) $(LIBS) -o $@

build/message_test: tests/message_test.c build/message.o $(CRT0) $(LIBS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -nostdlib -static -no-pie -Wl,-e,_start \
		$(CRT0) $< build/message.o $(LIBS) -o $@

runtime-test: build/message_test
check: $(PROGRAM) runtime-test
	build/message_test
	@rc=0; $(PROGRAM) 2>/dev/null || rc=$$?; test $$rc -eq 2

clean:
	rm -rf build

-include $(OBJECTS:.o=.d)
