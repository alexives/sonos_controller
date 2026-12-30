# Every test that needs no hardware:
#   make -C tests check       all of it, the three builds at the same time
#   make -C tests asan        with address and undefined-behavior checks
#   make -C tests tsan        with data race checks
#   make -C tests coverage    a table, and build/coverage/index.html
#   make -C tests scale       measures two households of 32 players; not in check
#   make -C tests floor       raises the coverage floor to what is measured
# TEST=<part of a name> runs only those HTTP and controller tests (asan, tsan),
# quarantined ones too.
CORE := ../esphome/components/sonos
CXX := clang++
JOBS ?= $(shell getconf _NPROCESSORS_ONLN)
WARN := -Wall -Wextra -Wno-unused-parameter
FLAGS_asan := -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined
FLAGS_tsan := -O1 -fsanitize=thread
FLAGS_coverage := -O0 -fprofile-instr-generate -fcoverage-mapping

# The protocol core only; sonos_component.cpp is the ESPHome layer.
SRCS := $(filter-out $(CORE)/sonos_component.cpp,$(wildcard $(CORE)/*.cpp))
# SCALE=<players in each household> <ms before each reply> <ms that a speaker waits>
SCALE ?= 32 20 30000
PROGRAMS := test_core test_http test_controller
# The recordings are private; the fixtures are made from them.
RECORDED := $(if $(wildcard fixtures/*.xml),fixtures) $(if $(wildcard replies/*.xml),replies)

check:
	@$(MAKE) --no-print-directory -j$(JOBS) asan tsan coverage
	@echo "all tests passed"

define MODE
build/$(1)/core_%.o: $(CORE)/%.cpp $(wildcard $(CORE)/*.h) Makefile | build/$(1)
	$$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) -I$(CORE) -c $$< -o $$@
build/$(1)/%.o: %.cpp $(wildcard $(CORE)/*.h) $(wildcard *.h) Makefile | build/$(1)
	$$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) -I$(CORE) -c $$< -o $$@
build/$(1)/test_%: build/$(1)/test_%.o build/$(1)/fake_sonos.o $(patsubst $(CORE)/%.cpp,build/$(1)/core_%.o,$(SRCS))
	$$(CXX) $$(FLAGS_$(1)) -pthread -o $$@ $$^
build/$(1):
	mkdir -p $$@
endef
$(foreach m,asan tsan coverage,$(eval $(call MODE,$(m))))
.SECONDARY:

asan tsan: %: $(foreach p,$(PROGRAMS),build/%/$(p))
	./build/$@/test_core $(RECORDED)
	./build/$@/test_http $(TEST)
	./build/$@/test_controller $(TEST)

# Only what is in git counts here, so that CI measures the same.
coverage: $(foreach p,$(PROGRAMS),build/coverage/$(p))
	rm -f build/coverage/*.profraw
	LLVM_PROFILE_FILE=build/coverage/core.profraw ./build/coverage/test_core $(wildcard fixtures)
	LLVM_PROFILE_FILE=build/coverage/http.profraw ./build/coverage/test_http
	LLVM_PROFILE_FILE=build/coverage/controller.profraw ./build/coverage/test_controller
	python3 coverage.py $(CXX) $(COVERAGE_ARGS)

scale: build/asan/test_scale
	./build/asan/test_scale $(SCALE)

floor:
	@$(MAKE) --no-print-directory coverage COVERAGE_ARGS=--raise

clean:
	rm -rf build

.PHONY: check scale asan tsan coverage floor clean
