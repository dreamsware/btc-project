###############################################################################
# Makefile for Brucity v2.0 - CUDA Optimized Bitcoin Vanity Address Finder
#
# Performance: ~3,000 MKeys/sec on RTX 3080 (symmetry kernel + full SHA256 unroll)
#
# Compiles a fat binary for all supported GPU architectures (sm_86+).
# The correct code is selected automatically at runtime.
#
# Override for single-arch build (faster compile): make MULTI_ARCH=0
###############################################################################

# Auto-detect nvcc: prefer explicit CUDA paths, fall back to PATH
NVCC_CANDIDATES := /usr/local/cuda/bin/nvcc /usr/local/cuda-13.1/bin/nvcc /usr/local/cuda-12.0/bin/nvcc /usr/local/cuda-11.8/bin/nvcc
NVCC := $(shell for c in $(NVCC_CANDIDATES); do [ -x "$$c" ] && echo "$$c" && exit 0; done; command -v nvcc 2>/dev/null || echo nvcc)
ifeq ($(NVCC),nvcc)
    $(warning WARNING: nvcc not found. Set NVCC=/path/to/nvcc or add CUDA bin to PATH.)
endif
NVCC_INC = -I./header
KERNEL_DIR = kernels
ULTRA_BIN = brucity

# Multi-arch build (default: 1 = fat binary, 0 = single arch)
MULTI_ARCH ?= 1

# Single-arch fallback: auto-detect or sm_86
ARCH ?= $(shell nvidia-smi --query-gpu=compute_cap --format=csv,noheader,nounits 2>/dev/null | head -1 | sed 's/\.//' | xargs -I{} echo sm_{} 2>/dev/null || echo sm_86)

ifeq ($(MULTI_ARCH),1)
    # Fat binary: native code per arch + PTX fallback for future GPUs
    ARCH_FLAGS = -gencode arch=compute_86,code=sm_86 \
                 -gencode arch=compute_89,code=sm_89 \
                 -gencode arch=compute_100,code=sm_100 \
                 -gencode arch=compute_120,code=sm_120 \
                 -gencode arch=compute_120,code=compute_120
else
    ARCH_FLAGS = -arch=$(ARCH)
endif

NVCC_FLAGS = -O3 $(ARCH_FLAGS) --use_fast_math --extra-device-vectorization --maxrregcount=0 -lpthread

OPT_FLAGS = -DUSE_MONTGOMERY_LADDER=1 \
            -DUSE_GLV_ENDOMORPHISM=1 \
            -DUSE_POINT_SYMMETRY=1 \
            -DUSE_WINDOWED_MULTIPLY=1 \
            -DUSE_WARP_PRIMITIVES=1 \
            -DUSE_64BIT_ARITHMETIC=1

.PHONY: all clean help

all: brucity

brucity:
ifeq ($(MULTI_ARCH),1)
	@echo "Building Brucity v2.7 (multi-arch: sm_86 + sm_89 + sm_100 + sm_120)..."
else
	@echo "Building Brucity v2.0 ($(ARCH))..."
endif
	$(NVCC) $(NVCC_FLAGS) $(NVCC_INC) $(OPT_FLAGS) \
		$(KERNEL_DIR)/vanity_btc_ultra.cu -o $(ULTRA_BIN)
	@echo "Done: ./brucity"

clean:
	rm -f $(ULTRA_BIN) brucity.old
	rm -f brucity_addresses.csv

help:
	@echo "Brucity v2.0 - Bitcoin Vanity Address Generator"
	@echo ""
	@echo "Targets:"
	@echo "  make              - Build fat binary (all GPU archs)"
	@echo "  make MULTI_ARCH=0 - Build for local GPU only (faster compile)"
	@echo "  make clean        - Remove build artifacts"
	@echo "  make help         - Show this help"
	@echo ""
	@echo "Supported GPUs:"
	@echo "  RTX 3080/3090   (Ampere,       sm_86)"
	@echo "  RTX 4080/4090   (Ada Lovelace, sm_89)"
	@echo "  RTX 5080/5090   (Blackwell,    sm_120)"
	@echo ""
	@echo "Usage:"
	@echo "  1. Compile:  make"
	@echo "  2. Edit:     config.txt (set your prefix)"
	@echo "  3. Run:      ./brucity config.txt"
	@echo ""
	@echo "Performance: ~3,000 MKeys/sec on RTX 3080"
	@echo ""

.DEFAULT_GOAL := all
