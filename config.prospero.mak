PS5_PAYLOAD_SDK ?= /Users/bizkut/ps5-payload-sdk
DESTDIR ?=
BINDIR ?=/user/homebrew/bin
LIBDIR ?=/user/homebrew/lib
INCLUDEDIR ?=/user/homebrew/include
OPENAGC_INCLUDE ?= ../OpenAGC/include
VULKAN_INCLUDE ?= ../Vulkan-Headers/include
PROSPERO_LIBCXX_INCLUDE ?= $(PS5_PAYLOAD_SDK)/target/include/c++/v1

SHARED_FLAGS = \
	-Iinclude/ \
	-Ilibopenagc_psbc \
	-I$(OPENAGC_INCLUDE) \
	-I$(VULKAN_INCLUDE) \
	-Isrc/ -Isrc/amd -Isrc/amd/common -Isrc/amd/common/nir \
	-Isrc/amd/compiler -Isrc/amd/compiler/instruction_selection \
	-Isrc/amd/vulkan -Isrc/amd/vulkan/meta -Isrc/amd/vulkan/tools \
	-Isrc/vulkan/runtime -Isrc/vulkan/runtime/bvh -Isrc/vulkan/util \
	-Isrc/compiler -Isrc/compiler/nir -Isrc/compiler/spirv \
	-Isrc/gallium/include -Isrc/mesa -Isrc/mesa/main -Isrc/util \
	-Iinclude/mesa \
	-D__PROSPERO__ -D__ORBIS__ -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 \
	-DHAVE_STRUCT_TIMESPEC=1 -DHAVE_PTHREAD=1 -DHAVE_SYSCONF=1 \
	-DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_SSE41 \
	-DBLAKE3_NO_SSE2 \
	-DPACKAGE_VERSION=\"26.2.0\"

CC = $(PS5_PAYLOAD_SDK)/bin/prospero-clang
CXX = $(PS5_PAYLOAD_SDK)/bin/prospero-clang++
LD = $(CXX)
AR = $(PS5_PAYLOAD_SDK)/bin/prospero-ar
PYTHON = python3
CFLAGS = -std=gnu11 -O2 -fPIC $(SHARED_FLAGS)
CXXFLAGS = -std=c++17 -O2 -fPIC -isystem $(PROSPERO_LIBCXX_INCLUDE) $(SHARED_FLAGS)
LDFLAGS = -lm -lpthread
