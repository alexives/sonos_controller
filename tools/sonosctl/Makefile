CORE := ../../esphome/components/sonos
CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -I$(CORE)
# The protocol core only; sonos_component.cpp is the ESPHome layer.
SRCS := $(filter-out $(CORE)/sonos_component.cpp,$(wildcard $(CORE)/*.cpp))

sonosctl: main.cpp $(SRCS) $(wildcard $(CORE)/*.h)
	$(CXX) $(CXXFLAGS) -o $@ main.cpp $(SRCS)

test_core: ../../tests/test_core.cpp $(SRCS) $(wildcard $(CORE)/*.h)
	$(CXX) $(CXXFLAGS) -o $@ ../../tests/test_core.cpp $(SRCS)

test: test_core
	./test_core ../../tests/replies

clean:
	rm -f sonosctl test_core

.PHONY: test clean
