# Convenience wrapper around CMake. The build itself lives in CMakeLists.txt.
BUILD ?= build
TYPE  ?= Release

.PHONY: all test clean

all:
	cmake -S . -B $(BUILD) -DCMAKE_BUILD_TYPE=$(TYPE)
	cmake --build $(BUILD) -j

test: all
	ctest --test-dir $(BUILD) --output-on-failure

clean:
	rm -rf build
