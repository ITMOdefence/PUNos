SERVICE := locationserv
DEVICE_LIB_DIR := gpslib
DEVICE_LIB_NAME := gps
EXTRA_OBJECTS := build/logger.o

include ../service.mk

DIRECTION_DIR := $(ROOT)/System/SpecialLibs/directionlib

CPPFLAGS += -I$(DIRECTION_DIR)/include
ARCHIVES += $(DIRECTION_DIR)/build/libpunos_special_direction.a

.PHONY: direction_dependency

dependencies: direction_dependency

direction_dependency:
	$(MAKE) -C $(DIRECTION_DIR) all


build/logger.o: ../common/logger.c ../common/logger.h ../common/wire.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/protocol_test.o: tests/protocol_test.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(ROOT)/System/SystemLibs/testing -c $< -o $@

build/protocol_test: build/protocol_test.o build/protocol.o | dependencies
	$(LINK) $^ $(LINK_LIBS) -o $@

.PHONY: check
check: all build/protocol_test
	build/protocol_test

build/location_probe.o: tests/location_probe.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/location_probe: build/location_probe.o | dependencies
	$(LINK) $^ $(LINK_LIBS) -o $@
