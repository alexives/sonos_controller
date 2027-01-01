# The picture decoders of the Dial, with the JPEGDEC that ESPHome uses.
# One thread: nothing for tsan to find.
decoders_MODES := asan coverage
decoders_REAL := dial_art/art_decode.cpp dial_art/png_small.cpp
# alloc.h: a test counts and refuses the allocations of the decoders.
decoders_FLAGS := -std=c++20 -isystem build/jpegdec $(JPEGDEC_ON) -include programs/decoders/alloc.h
decoders_LIBS := jpegdec.o
decoders_NEEDS := build/jpegdec/JPEGDEC.cpp
