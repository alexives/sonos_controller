# How ../Makefile builds the programs in this folder. Each <name>/program.mk has:
#   <name>_REAL   the files of esphome/components that it tests, compiled as they are
#   <name>_MODES  asan, tsan and coverage, or some of them
#   <name>_FLAGS  more compiler flags (or none)
#   <name>_LIBS   objects in build/<mode> that it needs from here (or none)
#   <name>_NEEDS  files that must exist before it compiles (or none)
# Every .cpp in <name>/ is part of the program, and main.cpp is its start.
COMPONENTS := ../esphome/components
# What JPEGDEC must know about a Linux computer, also where its header is read.
JPEGDEC_ON := $(if $(filter Linux,$(shell uname)),-D__LINUX__)
OWN := $(patsubst programs/%/program.mk,%,$(wildcard programs/*/program.mk))
include $(wildcard programs/*/program.mk)
# The programs of one mode: $(call OWN_IN,asan)
OWN_IN = $(foreach p,$(OWN),$(if $(filter $(1),$($(p)_MODES)),$(p)))

# $(call OWN_PROGRAM,<mode>,<name>)
define OWN_PROGRAM
$(2)_DIRS := $(addprefix $(COMPONENTS)/,$(sort $(dir $($(2)_REAL))))
$(2)_OBJS := main.o $(patsubst programs/$(2)/%.cpp,%.o,$(wildcard programs/$(2)/*.cpp)) $($(2)_REAL:.cpp=.o)
$(2)_HEADERS := $$(wildcard *.h programs/*.h programs/$(2)/*.h $$(addsuffix *.h,$$($(2)_DIRS))) \
  Makefile programs/programs.mk programs/$(2)/program.mk
$(1)_$(2)_CXX = @mkdir -p $$(dir $$@) && $$(CXX) -std=c++17 -g $$(WARN) $$(FLAGS_$(1)) $$(addprefix -I,$$($(2)_DIRS)) \
  -Iprograms -I. $$($(2)_FLAGS) -c $$< -o $$@

build/$(1)/$(2).d/%.o: programs/$(2)/%.cpp $$($(2)_HEADERS) $$($(2)_NEEDS)
	$$($(1)_$(2)_CXX)
build/$(1)/$(2).d/%.o: programs/%.cpp $$($(2)_HEADERS)
	$$($(1)_$(2)_CXX)
build/$(1)/$(2).d/%.o: $(COMPONENTS)/%.cpp $$($(2)_HEADERS) $$($(2)_NEEDS)
	$$($(1)_$(2)_CXX)
build/$(1)/$(2): $$(addprefix build/$(1)/$(2).d/,$$($(2)_OBJS)) $(addprefix build/$(1)/,$($(2)_LIBS))
	$$(CXX) $$(FLAGS_$(1)) -pthread -o $$@ $$^
$(1): build/$(1)/$(2)
endef
$(foreach p,$(OWN),$(foreach m,$($(p)_MODES),$(eval $(call OWN_PROGRAM,$(m),$(p)))))

# JPEGDEC is not ours: no warnings, no checks for undefined behavior (a good
# file fails them already), and it is not in the coverage.
# Its malloc goes through decoders/jpeg_alloc.h, so that a test can refuse it.
JPEGDEC_FLAGS := -std=c++17 -g -w $(JPEGDEC_ON) -include programs/decoders/jpeg_alloc.h
build/asan/jpegdec.o: build/jpegdec/JPEGDEC.cpp programs/programs.mk programs/decoders/jpeg_alloc.h | build/asan
	$(CXX) $(JPEGDEC_FLAGS) -O1 -fsanitize=address -c $< -o $@
build/coverage/jpegdec.o: build/jpegdec/JPEGDEC.cpp programs/programs.mk programs/decoders/jpeg_alloc.h | build/coverage
	$(CXX) $(JPEGDEC_FLAGS) -O1 -c $< -o $@
build/jpegdec/JPEGDEC.cpp: jpegdec.py
	python3 jpegdec.py build/jpegdec
	touch $@
