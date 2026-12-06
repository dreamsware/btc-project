# Compiler settings — auto-detect CUDA (override with: make CUDA_PATH=/usr/local/cuda-12.6)
# Order: explicit CUDA_PATH, /usr/local/cuda, newest /usr/local/cuda-*, then whatever
# `nvcc` is first in PATH. Only a directory that really contains bin/nvcc is accepted.
ifeq ($(CUDA_PATH),)
CUDA_PATH := $(firstword $(foreach d,/usr/local/cuda $(shell ls -d /usr/local/cuda-* 2>/dev/null | sort -rV),$(if $(wildcard $(d)/bin/nvcc),$(d))))
endif
ifeq ($(CUDA_PATH),)
CUDA_PATH := $(patsubst %/bin/nvcc,%,$(realpath $(shell command -v nvcc 2>/dev/null)))
endif
ifeq ($(wildcard $(CUDA_PATH)/bin/nvcc),)
$(error nvcc not found. Install the CUDA toolkit or run: make CUDA_PATH=/path/to/cuda)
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
SECP_A := $(shell for p in $$(g++ -print-file-name=libsecp256k1.a) /usr/local/lib/libsecp256k1.a /usr/lib/x86_64-linux-gnu/libsecp256k1.a; do [ -f "$$p" ] && echo $$p && break; done)
ifeq ($(SECP_A),)
SECP_LIB := -lsecp256k1
else
SECP_LIB := $(SECP_A)
endif
LDFLAGS := -L$(CUDA_PATH)/lib64 -lcudart $(SECP_LIB) -lnvidia-ml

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
         	
# C++ sources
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

# Automatic header dependencies (.d files): editing a header rebuilds everything that includes it.
DEPFLAGS_NVCC := -MMD -MP
DEPFLAGS_GXX  := -MMD -MP

# Compile CUDA (mega-kernel TU: launch_bounds(256,4) implies 64 regs; hash TU must match for -rdc link)
kernels/kangaroo_kernels.o: kernels/kangaroo_kernels.cu
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

kernels/kangaroo_hash.o: kernels/kangaroo_hash.cu
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

# Compile CUDA
%.o: %.cu
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

# Compile C++
%.o: %.cpp
	$(GXX) $(GXX_FLAGS) $(DEPFLAGS_GXX) -c $< -o $@
	
src/main_helpers.o: src/main_helpers.cpp
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

src/multi_gpu.o: src/multi_gpu.cpp
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

src/checkpoint.o: src/checkpoint.cpp
	$(NVCC) $(NVCC_FLAGS) $(DEPFLAGS_NVCC) -c $< -o $@

# ============================================================================
# SERVER (plain g++, no CUDA needed at run time)
# ============================================================================
SERVER_SOURCES := server/server_main.cpp \
                  src/net_common.cpp \
                  src/net_server.cpp \
                  src/server_hash_table.cpp \
                  src/server_resolver.cpp \
                  src/cpu_uint256_math.cpp \
                  src/hex_utils.cpp \
                  src/uint256_utils.cpp
SERVER_OBJECTS := $(patsubst %.cpp,server_obj/%.o,$(SERVER_SOURCES))
SERVER_GXX_FLAGS := -std=c++17 -O3 -I./include -DSERVER_BUILD -pthread

server_obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(GXX) $(SERVER_GXX_FLAGS) $(DEPFLAGS_GXX) -c $< -o $@

lightspeed_server: $(SERVER_OBJECTS)
	$(GXX) $(SERVER_GXX_FLAGS) $^ $(SECP_LIB) -lpthread -o $@
	@echo ">>> Compilazione completata: creato 'lightspeed_server' <<<"

server: lightspeed_server lightspeed-server

# Launcher for the server (a copy so the folder stays self-contained)
lightspeed-server: lightspeed-server.sh
	@cp lightspeed-server.sh lightspeed-server
	@chmod +x lightspeed-server

# Everything: client + launcher + server
everything: all lightspeed_server lightspeed-server

# Clean
-include $(OBJECTS:.o=.d) $(SERVER_OBJECTS:.o=.d)

clean:
	rm -f $(OBJECTS) $(OBJECTS:.o=.d) $(EXECUTABLE)
	rm -rf server_obj lightspeed_server
	@echo ">>> Clean completato (nota: 'lightspeed' launcher non rimosso) <<<"

