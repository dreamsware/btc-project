NVCC     := nvcc
ARCH     := -arch=sm_86
CFLAGS   := -O3 $(ARCH) -Iinclude --std=c++17 --extra-device-vectorization -lpthread

EXECUTABLE := brute

CUDA_SOURCES := main.cu
CPP_SOURCES  := src/base58.cpp

all: $(EXECUTABLE)

$(EXECUTABLE): $(CUDA_SOURCES) $(CPP_SOURCES) include/*.h include/*.cuh
	$(NVCC) $(CFLAGS) -o $@ $(CUDA_SOURCES) $(CPP_SOURCES)

clean:
	@if [ -f found.txt ]; then \
		mv found.txt "found_$$(date +%Y%m%d_%H%M%S).txt"; \
		echo "found.txt archived as found_$$(date +%Y%m%d_%H%M%S).txt"; \
	fi
	rm -f $(EXECUTABLE)

.PHONY: all clean
