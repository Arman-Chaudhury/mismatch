CXX      ?= c++
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++20 -Wall -Wextra -Wshadow -pthread
LDLIBS   += -lz
HDRS     := $(wildcard src/*.hpp tests/*.hpp)
LIB      := $(filter-out src/main.cpp,$(wildcard src/*.cpp))
B        := build

all: $(B)/butterfly

$(B)/butterfly: src/main.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(CXXFLAGS) -Isrc -Itests src/main.cpp $(LIB) -o $@ $(LDLIBS)

$(B)/tests: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(CXXFLAGS) -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDLIBS)

$(B)/tests-san: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(CXXFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDLIBS)

$(B)/tests-tsan: tests/tests.cpp $(LIB) $(HDRS) | $(B)
	$(CXX) $(CXXFLAGS) -O1 -fsanitize=thread -Isrc -Itests tests/tests.cpp $(LIB) -o $@ $(LDLIBS)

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
