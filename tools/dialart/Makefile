# Runs the Dial's art decoder on a Mac with an address check:
#   make test FILES="a.jpg b.png"
# The decoder libraries are the ones ESPHome downloaded for a Dial build.
IDF := ../../esphome/.esphome/pio_components/idf
JPEG := $(shell ls -td $(IDF)/*/*/esphome-libs/JPEGDEC/src $(IDF)/*/esphome-libs/JPEGDEC/src 2>/dev/null | head -1)
PNG := $(shell ls -td $(IDF)/*/kikuchan98/pngle/src 2>/dev/null | head -1)
ART := ../../esphome/components/dial_art
CXXFLAGS := -g -O1 -Wall -fsanitize=address,undefined -isystem $(JPEG) -isystem $(PNG) -I$(ART)

dialart: main.cpp $(ART)/art_decode.cpp $(ART)/art_decode.h
	@test -n "$(JPEG)" -a -n "$(PNG)" || { echo "compile a Dial build first"; exit 1; }
	mkdir -p build
	$(CC) -g -O1 -w -I$(PNG) -c $(PNG)/pngle.c -o build/pngle.o
	$(CC) -g -O1 -w -I$(PNG) -c $(PNG)/miniz.c -o build/miniz.o
	$(CXX) -g -O1 -w -std=c++20 -I$(JPEG) -c $(JPEG)/JPEGDEC.cpp -o build/jpegdec.o
	$(CXX) $(CXXFLAGS) -std=c++20 -o $@ main.cpp $(ART)/art_decode.cpp build/*.o

test: dialart
	./dialart sheet.ppm $(FILES)

clean:
	rm -rf build dialart dialart.dSYM sheet.ppm
.PHONY: test clean
