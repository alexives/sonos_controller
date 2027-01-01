# The guard of the test builds for real speakers, against fake speakers.
speaker_guard_MODES := asan tsan coverage
speaker_guard_REAL := speaker_guard/guard.cpp
speaker_guard_FLAGS := -I.. -I$(CORE)
speaker_guard_LIBS := fake_sonos.o $(patsubst $(CORE)/%.cpp,core_%.o,$(SRCS))
# Compiled again when a class of the core changes.
speaker_guard_NEEDS := $(wildcard $(CORE)/*.h)
