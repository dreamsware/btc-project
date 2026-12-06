# Compiler settings — auto-detect CUDA path
CUDA_PATH ?= $(shell ls -d /usr/local/cuda-* 2>/dev/null | sort -V | tail -1)
ifeq ($(CUDA_PATH),)
    CUDA_PATH := /usr/local/cuda
endif
NVCC := $(CUDA_PATH)/bin/nvcc

# Architecture flags: native SASS + PTX fallback for future GPUs
ARCH_FLAGS := -gencode arch=compute_86,code=sm_86 \
              -gencode arch=compute_89,code=sm_89 \
              -gencode arch=compute_120,code=sm_120 \
              -gencode arch=compute_120,code=compute_120

NVCC_FLAGS := -std=c++17 -O3 -rdc=true --ptxas-options=-v -I./include -I./kernels \
              $(ARCH_FLAGS)
GXX := g++
GXX_FLAGS := -std=c++17 -O3 -I./include -I$(CUDA_PATH)/targets/x86_64-linux/include

# Linker flags
# libsecp256k1: linked STATICALLY so the binary runs on any machine
# without needing libsecp256k1.so installed.
# libnvidia-ml: always present on systems with NVIDIA drivers.
LDFLAGS := -L$(CUDA_PATH)/lib64 -lcudart \
           /usr/local/lib/libsecp256k1.a -lnvidia-ml

# CUDA sources (ELENCO ESPLICITO, SENZA gaudry-glv.cu)
CU_SOURCES := \
		main.cu \
		kernels/kangaroo_kernels.cu \
		kernels/secp256k1_params.cu \
		kernels/occupancy_utils.cu \
         	kernels/info_progress.cu \
         	kernels/kangaroo_hash.cu \
         	kernels/kangaroo_init.cu \
         	kernels/kangaroo_jumps.cu \
         	kernels/kangaroo_tame_seeds.cu \
         	kernels/tests.cu \
         	kernels/kangaroo_init_wt_decorrelation.cu

# C++ sources (client includes net_common and net_client)
CPP_SOURCES := \
               src/config_parser.cpp \
               src/cpu_ecc_jacobian.cpp \
               src/secp256k1_params_host.cpp \
               src/cpu_uint256_math.cpp \
               src/main_helpers.cpp \
               src/hex_utils.cpp \
               src/cpu_api.cpp \
               src/info_range.cpp \
               src/info_config.cpp \
               src/info_performance.cpp \
               src/elliptic_curve.cpp \
               src/tests.cpp \
			   src/kangaroo_stride.cpp \
               src/uint256_utils.cpp \
               src/cpu_hash_table.cpp \
               src/multi_gpu.cpp \
               src/checkpoint.cpp \
               src/dp_auto.cpp \
               src/net_common.cpp \
               src/net_client.cpp

# Objects
CU_OBJECTS  := $(CU_SOURCES:.cu=.o)
CPP_OBJECTS := $(CPP_SOURCES:.cpp=.o)
OBJECTS := $(CU_OBJECTS) $(CPP_OBJECTS)


# Executable (core binary — launched via ./lightspeed wrapper script)
	EXECUTABLE := lightspeed_core

# Default target
all: $(EXECUTABLE) lightspeed

# Link
# NOTE: PTX fallback not possible with -rdc=true (CUDA limitation:
# nvlink resolves cross-module refs and discards PTX).
# Native SASS for sm_86/89/120 covers RTX 3080-5090.
# For future GPUs, recompile with updated ARCH_FLAGS.
$(EXECUTABLE): $(OBJECTS)
	$(NVCC) $(NVCC_FLAGS) $(OBJECTS) $(LDFLAGS) -o $@
	@echo ""
	@echo ">>> Compilazione completata: creato 'lightspeed_core' <<<"
	@echo ""

# Install launcher script (only if not present or outdated)
lightspeed: lightspeed.sh
	@cp lightspeed.sh lightspeed
	@chmod +x lightspeed
	@echo ">>> Launcher 'lightspeed' aggiornato <<<"

# Compile CUDA (mega-kernel TU: launch_bounds(256,4) implies 64 regs; hash TU must match for -rdc link)
kernels/kangaroo_kernels.o: kernels/kangaroo_kernels.cu
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

kernels/kangaroo_hash.o: kernels/kangaroo_hash.cu
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

# Compile CUDA
%.o: %.cu
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

# Compile C++
%.o: %.cpp
	$(GXX) $(GXX_FLAGS) -c $< -o $@

src/main_helpers.o: src/main_helpers.cpp
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

src/multi_gpu.o: src/multi_gpu.cpp
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

src/checkpoint.o: src/checkpoint.cpp
	$(NVCC) $(NVCC_FLAGS) -c $< -o $@

# ============================================================================
# SERVER TARGET (CPU-only, no CUDA/nvcc required)
# ============================================================================
SERVER_SOURCES := server_main.cpp \
                  src/net_common.cpp \
                  src/net_server.cpp \
                  src/server_hash_table.cpp \
                  src/server_resolver.cpp \
                  src/config_parser.cpp \
                  src/cpu_uint256_math.cpp \
                  src/cpu_hash_table.cpp \
                  src/hex_utils.cpp \
                  src/main_helpers.cpp \
                  src/uint256_utils.cpp \
                  src/dp_auto.cpp

SERVER_OBJECTS := $(SERVER_SOURCES:.cpp=.o)

# Server flags: no CUDA includes needed, but need to compile main_helpers
# without CUDA-specific __constant__ etc.
SERVER_GXX_FLAGS := -std=c++17 -O3 -I./include -DSERVER_BUILD -pthread

# Build server objects with g++ (not nvcc)
server_obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(GXX) $(SERVER_GXX_FLAGS) -c $< -o $@

server_obj/server_main.o: server_main.cpp
	@mkdir -p server_obj
	$(GXX) $(SERVER_GXX_FLAGS) -c $< -o $@

SERVER_OBJ_TARGETS := $(addprefix server_obj/,$(SERVER_OBJECTS))

lightspeed_server: $(SERVER_OBJ_TARGETS)
	$(GXX) $(SERVER_GXX_FLAGS) $^ /usr/local/lib/libsecp256k1.a -lpthread -o $@
	@echo ""
	@echo ">>> Compilazione completata: creato 'lightspeed_server' <<<"
	@echo ""

server: lightspeed_server

# Clean
clean:
	rm -f $(OBJECTS) $(EXECUTABLE)
	rm -rf server_obj lightspeed_server
	@echo ">>> Clean completato (nota: 'lightspeed' launcher non rimosso) <<<"
