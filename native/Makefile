CXX ?= g++
PACKAGES = libavcodec libavutil sdl3 epoxy wayland-client libdrm libva
XML = /usr/share/wayland-protocols/stable/presentation-time/presentation-time.xml
CXXFLAGS += -O2 -Wall -Wextra -Wpedantic -std=c++20 -pthread $(shell pkg-config --cflags $(PACKAGES))
LDLIBS += -ldatachannel $(shell pkg-config --libs $(PACKAGES))
receiver: receiver.cpp stream.hpp surface.hpp pointer.hpp present.hpp presentation.h presentation.o
	$(CXX) $(CXXFLAGS) receiver.cpp presentation.o -o receiver.tmp $(LDLIBS)
	mv receiver.tmp receiver
presentation.h: $(XML)
	wayland-scanner client-header $< $@
presentation.o: $(XML)
	wayland-scanner private-code $< presentation.c
	$(CC) -c presentation.c -o $@
clean:
	rm -f presentation.c presentation.h presentation.o receiver receiver.tmp
