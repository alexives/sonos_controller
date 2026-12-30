CORE := ../../esphome/components/sonos
CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -I$(CORE)
# The protocol core only; sonos_component.cpp is the ESPHome layer.
SRCS := $(filter-out $(CORE)/sonos_component.cpp,$(wildcard $(CORE)/*.cpp))

sonosctl: main.cpp $(SRCS) $(wildcard $(CORE)/*.h)
	$(CXX) $(CXXFLAGS) -o $@ main.cpp $(SRCS)

# The tests are in tests/ and need no speakers.
test:
	$(MAKE) -C ../../tests check

clean:
	rm -f sonosctl

.PHONY: test clean
