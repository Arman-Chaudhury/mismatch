CXX      ?= c++
CXXFLAGS ?= -O2 -g
# Separate from CXXFLAGS so that overriding those cannot drop the standard.
NEEDED   := -std=c++20 -Wall -Wextra -Wshadow -pthread
LIBS     := -lz
HDRS     := $(wildcard src/*.hpp tests/*.hpp)
LIB      := $(filter-out src/main.cpp,$(wildcard src/*.cpp))
B        := build

all: $(B)/butterfly

$(B)/butterfly: src/main.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(NEEDED) $(CXXFLAGS) -Isrc -Itests src/main.cpp $(LIB) -o $@ $(LDFLAGS) $(LIBS)

$(B)/tests: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(NEEDED) $(CXXFLAGS) -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDFLAGS) $(LIBS)

$(B)/tests-san: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(NEEDED) $(CXXFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDFLAGS) $(LIBS)

$(B)/tests-tsan: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(NEEDED) $(CXXFLAGS) -O1 -fsanitize=thread -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDFLAGS) $(LIBS)

$(B):
	mkdir -p $(B)

test: $(B)/tests
	$(B)/tests

san: $(B)/tests-san
	$(B)/tests-san

tsan: $(B)/tests-tsan
	$(B)/tests-tsan every_method_agrees

clean:
	rm -rf $(B)

.PHONY: all test san tsan clean
