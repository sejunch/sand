CXX      ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra
LDFLAGS  := $(shell pkg-config --libs sdl2)
CPPFLAGS := $(shell pkg-config --cflags sdl2)

sand: sand.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< -o $@ $(LDFLAGS)

run: sand
	./sand

clean:
	rm -f sand

.PHONY: run clean
