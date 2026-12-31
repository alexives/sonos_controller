# Every test that needs no hardware:
#   make -C tests check       all of it, the three builds at the same time
#   make -C tests asan        with address and undefined-behavior checks
#   make -C tests tsan        with data race checks
#   make -C tests coverage    a table, and build/coverage/index.html
#   make -C tests scale       measures two households of 32 players; not in check
#   make -C tests fake        fake speakers in the real network, for esphome/dial-fake.yaml
#   make -C tests floor       raises the coverage floor to what is measured
#   make -C tests ui          the real Dial and Panel UI in Docker (tests/ui), not in
#                             check; ui-dial and ui-panel run one of them
#   make -C tests coverage-all  runs coverage and ui, then gives all three
#                             numbers: Core, Screen and Combined (needs Docker)
#   make -C tests report      the same numbers from the last coverage and ui
#   make -C tests floor-all   raises the floor of all three
#   make -C tests lint        the GitHub workflows (arbitre, from mise), not in check
# TEST=<part of a name> runs only those HTTP and controller tests (asan, tsan),
# those of programs/, quarantined ones too.
#
# Where a new test goes. A new .cpp in one of these folders is built, run and
# counted: there is no list to add it to.
#   programs/decoders               the picture decoders (start from decode.h), with
#                                   asan and no Docker: TEST(name) { ... }
#   programs/<new>                  another component that needs no ESPHome: a
#                                   program.mk like the one of decoders
CORE := ../esphome/components/sonos
FAKE := ../esphome/components/sonos_fake
CXX := clang++
JOBS ?= $(shell getconf _NPROCESSORS_ONLN)
WARN := -Wall -Wextra -Wno-unused-parameter
FLAGS_asan := -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined
FLAGS_tsan := -O1 -fsanitize=thread
FLAGS_coverage := -O0 -fprofile-instr-generate -fcoverage-mapping

# The protocol core only; sonos_component.cpp is the ESPHome layer.
SRCS := $(filter-out $(CORE)/sonos_component.cpp,$(wildcard $(CORE)/*.cpp))
PLAYERS ?= 32
DELAY ?= 0
HOUSEHOLDS ?= 2
# SCALE=<players in each household> <ms before each reply> <ms that a speaker waits>
SCALE ?= 32 20 15000
PROGRAMS := test_core test_discovery test_http test_controller test_fake_network
# The recordings are private; the fixtures are made from them.
RECORDED := $(if $(wildcard fixtures/*.xml),fixtures) $(if $(wildcard replies/*.xml),replies)

check:
	@$(MAKE) --no-print-directory -j$(JOBS) asan tsan coverage
	@echo "all tests passed"

define MODE
build/$(1)/core_%.o: $(CORE)/%.cpp $(wildcard $(CORE)/*.h) Makefile | build/$(1)
	$$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) -I$(CORE) -c $$< -o $$@
build/$(1)/fake_network.o: $(FAKE)/fake_network.cpp $(FAKE)/fake_network.h $(wildcard $(CORE)/*.h) Makefile | build/$(1)
	$$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) -I$(CORE) -I.. -c $$< -o $$@
build/$(1)/test_fake_network.o: $(FAKE)/fake_network.h
build/$(1)/test_fake_network: build/$(1)/fake_network.o
build/$(1)/%.o: %.cpp $(wildcard $(CORE)/*.h) $(wildcard *.h) Makefile | build/$(1)
	$$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) -I$(CORE) -I$(FAKE) -I.. -c $$< -o $$@
build/$(1)/test_%: build/$(1)/test_%.o build/$(1)/fake_sonos.o $(patsubst $(CORE)/%.cpp,build/$(1)/core_%.o,$(SRCS))
	$$(CXX) $$(FLAGS_$(1)) -pthread -o $$@ $$^
build/$(1):
	mkdir -p $$@
endef
$(foreach m,asan tsan coverage,$(eval $(call MODE,$(m))))
.SECONDARY:

include programs/programs.mk

asan tsan: %: $(foreach p,$(PROGRAMS),build/%/$(p))
	./build/$@/test_core $(RECORDED)
	./build/$@/test_discovery
	./build/$@/test_http $(TEST)
	./build/$@/test_controller $(TEST)
	./build/$@/test_fake_network
	@for p in $(call OWN_IN,$@); do echo ./build/$@/$$p; ./build/$@/$$p $(TEST) || exit 1; done

# Only what is in git counts here, so that CI measures the same.
coverage: $(foreach p,$(PROGRAMS),build/coverage/$(p))
	rm -f build/coverage/*.profraw
	LLVM_PROFILE_FILE=build/coverage/core.profraw ./build/coverage/test_core $(wildcard fixtures)
	LLVM_PROFILE_FILE=build/coverage/discovery.profraw ./build/coverage/test_discovery
	LLVM_PROFILE_FILE=build/coverage/http.profraw ./build/coverage/test_http
	LLVM_PROFILE_FILE=build/coverage/controller.profraw ./build/coverage/test_controller
	LLVM_PROFILE_FILE=build/coverage/fake_network.profraw ./build/coverage/test_fake_network
	@for p in $(call OWN_IN,coverage); do echo ./build/coverage/$$p; \
	  LLVM_PROFILE_FILE=build/coverage/$$p.profraw ./build/coverage/$$p || exit 1; done
	python3 coverage.py $(CXX) $(COVERAGE_ARGS) $(PROGRAMS) $(call OWN_IN,coverage)

# The core is not in it: it only pretends to be the speakers.
build/asan/fake_speakers: build/asan/fake_speakers.o build/asan/fake_sonos.o
	$(CXX) $(FLAGS_asan) -pthread -o $@ $^

fake: FAKE_HOST = $(or $(HOST),$(shell ipconfig getifaddr en0 2>/dev/null))
fake: build/asan/fake_speakers
	@test -n "$(FAKE_HOST)" || { echo "no address on en0: give HOST=<address of this computer>"; exit 1; }
	./build/asan/fake_speakers "$(FAKE_HOST)" $(PLAYERS) $(DELAY) $(HOUSEHOLDS)

scale: build/asan/test_scale
	./build/asan/test_scale $(SCALE)

floor:
	@$(MAKE) --no-print-directory coverage COVERAGE_ARGS=--raise

# The build downloads libraries and fonts; the test runs with no network.
# UI_ARCH=amd64 draws as CI does, on any computer.
ESPHOME := ghcr.io/esphome/esphome:$(shell sed -n 's/^"pipx:esphome" = "\(.*\)"/\1/p' ../mise.toml)
UI_ARCH ?= $(if $(filter arm64 aarch64,$(shell uname -m)),arm64,amd64)
UI_DIR := build/ui-$(UI_ARCH)
# With the user's own ID, so that make clean can delete the build on Linux.
UI_DOCKER = docker run --rm --platform linux/$(UI_ARCH) --user "$(shell id -u):$(shell id -g)" -e HOME=/tmp -v "$(abspath ..)":/repo:ro -v "$(abspath $(UI_DIR))":/cache

DEVICES := dial panel

# One after the other, also with -j: both builds write to the same cache.
ui:
	@for d in $(DEVICES); do $(MAKE) --no-print-directory ui-$$d || exit 1; done

$(addprefix ui-,$(DEVICES)): ui-%:
	@mkdir -p $(UI_DIR)
	@echo "$*:"
	@$(UI_DOCKER) -e ESPHOME_DATA_DIR=/cache/data -e PYTHONDONTWRITEBYTECODE=1 $(ESPHOME) \
	  compile /repo/tests/ui/$*-ui-test.yaml > $(UI_DIR)/build-$*.txt 2>&1 || { tail -60 $(UI_DIR)/build-$*.txt; exit 1; }
	@$(UI_DOCKER) --network none -e TEST -e ESPHOME_SNAPSHOT_DIR=/cache/out/$* \
	  --entrypoint python3 $(ESPHOME) /repo/tests/ui/run.py $* \
	  /cache/data/build/$*-ui-test/.pioenvs/$*-ui-test/program /cache/out/$*

# In this order also with -j: the report reads what the other two write.
coverage-all:
	@$(MAKE) --no-print-directory coverage
	@$(MAKE) --no-print-directory ui
	@$(MAKE) --no-print-directory report

report:
	@python3 report.py $(foreach d,$(DEVICES),$(UI_DIR)/out/$(d)/coverage.json) $(REPORT_ARGS)

floor-all:
	@$(MAKE) --no-print-directory coverage-all REPORT_ARGS=--raise

lint:
	cd .. && mise exec arbitre -- arbitre --profile correctness

clean:
	rm -rf build

.PHONY: check fake scale asan tsan coverage floor ui $(addprefix ui-,$(DEVICES)) coverage-all report floor-all lint clean
