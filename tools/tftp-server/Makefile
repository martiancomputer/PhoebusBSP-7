# Makefile -- POSIX convenience wrapper around CMake for tftp-server.
# The real build is CMake; this just makes `make` and `make test` work in-place.

CMAKE ?= cmake
BUILD_DIR ?= build
BUILD_TYPE ?= Release
SAN ?= 0

CMAKE_FLAGS :=
ifeq ($(SAN),1)
  # AddressSanitizer + UBSan build (gcc/clang)
  CMAKE_FLAGS += -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
  BUILD_TYPE := Debug
endif

.PHONY: all configure build test clean run

all: build

configure:
	$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) $(CMAKE_FLAGS)

build: configure
	$(CMAKE) --build $(BUILD_DIR) -j

test:
	$(MAKE) build CMAKE_FLAGS='$(CMAKE_FLAGS) -DBUILD_TESTING=ON'
	cd $(BUILD_DIR) && ctest --output-on-failure

run: build
	./tftp-server --help

clean:
	rm -rf $(BUILD_DIR)
