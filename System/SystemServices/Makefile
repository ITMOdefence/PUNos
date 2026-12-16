# Build service snapshots against this PUNos tree, never their vendored libs.
PUNOS_ROOT := $(abspath ../..)
REGISTRY ?= $(PUNOS_ROOT)/System/SystemServices/platform_registry.json
METADATA ?= ../applications.json
APPSERV_ARGS := PUNOS_DIR=$(PUNOS_ROOT) REGISTRY=$(REGISTRY) METADATA=$(METADATA)

.PHONY: all appserv msgserv camserv IOserv displayserv compositorserv windowserv netbro-client gui-launcher panel shell runtime-test check clean
all: appserv msgserv camserv IOserv displayserv compositorserv windowserv netbro-client gui-launcher panel shell

appserv:
	$(MAKE) -C appserv $(APPSERV_ARGS) all
msgserv:
	$(MAKE) -C msgserv PUNOS_DIR=$(PUNOS_ROOT) REGISTRY=$(REGISTRY) METADATA=$(METADATA) all
camserv:
	$(MAKE) -C camserv PUNOS_DIR=$(PUNOS_ROOT) all
IOserv:
	$(MAKE) -C IOserv PUNOS_DIR=$(PUNOS_ROOT) all
displayserv:
	$(MAKE) -C displayserv all
compositorserv:
	$(MAKE) -C compositorserv all
windowserv:
	$(MAKE) -C windowserv all
netbro-client:
	$(MAKE) -C netbro-client all
gui-launcher:
	$(MAKE) -C $(PUNOS_ROOT)/System/ApplicationLayer/uilib demo
	$(MAKE) -C gui-launcher PUNOS_DIR=$(PUNOS_ROOT) all
panel:
	$(MAKE) -C $(PUNOS_ROOT)/System/ApplicationLayer/panel all
shell:
	$(MAKE) -C shell PUNOS_DIR=$(PUNOS_ROOT) all

runtime-test:
	$(MAKE) -C appserv $(APPSERV_ARGS) build/service_test
	$(MAKE) -C msgserv PUNOS_DIR=$(PUNOS_ROOT) REGISTRY=$(REGISTRY) METADATA=../applications.json runtime-test
	$(MAKE) -C logserv PUNOS_DIR=$(PUNOS_ROOT) runtime-test
	$(MAKE) -C initserv PUNOS_DIR=$(PUNOS_ROOT) runtime-test
	$(MAKE) -C displayserv runtime-test
	$(MAKE) -C compositorserv runtime-test
	$(MAKE) -C windowserv runtime-test

check:
	$(MAKE) -C appserv $(APPSERV_ARGS) check
	$(MAKE) -C msgserv PUNOS_DIR=$(PUNOS_ROOT) REGISTRY=$(REGISTRY) METADATA=../applications.json check

clean:
	$(MAKE) -C appserv clean
	$(MAKE) -C msgserv clean
	$(MAKE) -C logserv clean
	$(MAKE) -C initserv clean
	$(MAKE) -C camserv clean
	$(MAKE) -C IOserv clean
	$(MAKE) -C displayserv clean
	$(MAKE) -C compositorserv clean
	$(MAKE) -C windowserv clean
	$(MAKE) -C netbro-client clean
	$(MAKE) -C shell clean
	$(MAKE) -C $(PUNOS_ROOT)/System/ApplicationLayer/panel clean

logserv:
	$(MAKE) -C logserv PUNOS_DIR=$(PUNOS_ROOT) all
initserv:
	$(MAKE) -C initserv PUNOS_DIR=$(PUNOS_ROOT) REGISTRY=$(REGISTRY) all
all: logserv initserv
.PHONY: logserv initserv

.PHONY: check-base-services
check-base-services: logserv initserv
	$(MAKE) -C logserv PUNOS_DIR=$(PUNOS_ROOT) check
	$(MAKE) -C initserv PUNOS_DIR=$(PUNOS_ROOT) check
	python3 tests/services_integration.py
.PHONY: check-device-services
check-device-services: camserv IOserv
	$(MAKE) -C camserv PUNOS_DIR=$(PUNOS_ROOT) check
	$(MAKE) -C IOserv PUNOS_DIR=$(PUNOS_ROOT) check
	python3 tests/device_integration.py
.PHONY: check-gui-services
check-gui-services: displayserv compositorserv windowserv
	$(MAKE) -C displayserv check
	$(MAKE) -C compositorserv check
	$(MAKE) -C windowserv check
check: check-base-services check-device-services check-gui-services
