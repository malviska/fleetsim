# Convenience wrapper around CMake. The build itself lives in CMakeLists.txt.
BUILD ?= build
TYPE  ?= Release

.PHONY: all test asan tsan clean docker demo

all:
	cmake -S . -B $(BUILD) -DCMAKE_BUILD_TYPE=$(TYPE)
	cmake --build $(BUILD) -j

test: all
	ctest --test-dir $(BUILD) --output-on-failure

asan:
	cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFLEETSIM_SANITIZE=address,undefined
	cmake --build build-asan -j && ctest --test-dir build-asan --output-on-failure

tsan:
	cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFLEETSIM_SANITIZE=thread
	cmake --build build-tsan -j && ctest --test-dir build-tsan --output-on-failure

docker:
	docker build -t fleetsim:latest .

demo:
	docker compose up --build

clean:
	rm -rf build build-asan build-tsan
