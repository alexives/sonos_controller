# Runs the Dial's art decoder on a Mac with an address check:
#   make test FILES="a.jpg b.png"
# JPEGDEC is the one ESPHome downloaded for a Dial build.
IDF := ../../esphome/.esphome/pio_components/idf
JPEG := $(shell ls -td $(IDF)/*/*/esphome-libs/JPEGDEC/src $(IDF)/*/esphome-libs/JPEGDEC/src 2>/dev/null | head -1)
ART := ../../esphome/components/dial_art
CXXFLAGS := -g -O1 -Wall -fsanitize=address,undefined -isystem $(JPEG) -I$(ART)

dialart: main.cpp $(wildcard $(ART)/art_decode.* $(ART)/png_small.*)
	@test -n "$(JPEG)" || { echo "compile a Dial build first"; exit 1; }
	mkdir -p build
	$(CXX) -g -O1 -w -std=c++20 -I$(JPEG) -c $(JPEG)/JPEGDEC.cpp -o build/jpegdec.o
	$(CXX) $(CXXFLAGS) -std=c++20 -o $@ main.cpp $(ART)/art_decode.cpp $(ART)/png_small.cpp build/jpegdec.o

test: dialart
	./dialart sheet.ppm $(FILES)

clean:
	rm -rf build dialart dialart.dSYM sheet.ppm
.PHONY: test clean
