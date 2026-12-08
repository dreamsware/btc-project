NVCC     := /usr/local/cuda/bin/nvcc
ARCH     := -arch=sm_86
CFLAGS   := -O2 $(ARCH) -Iinclude --std=c++17 -lcurl -lpthread -lcrypto

EXECUTABLE := precision

SRCS_CPP := src/base58.cpp src/bech32.cpp src/wif.cpp src/input_parser.cpp src/bip39.cpp src/address_gen.cpp src/blockchain.cpp src/xls_writer.cpp src/tx_parser.cpp src/nonce_analysis.cpp src/sighash.cpp src/privkey_recovery.cpp src/brainwallet.cpp src/vuln_config.cpp src/single_addr_scan.cpp src/lattice_attack.cpp src/tx_fingerprint.cpp src/tui.cpp
SRCS_CU  := main.cu src/brainwallet_cuda.cu

# test_vuln excludes main.cu (has its own main) and tui.cpp (ncurses)
TEST_SRCS_CPP := $(filter-out src/tui.cpp, $(SRCS_CPP))

all: $(EXECUTABLE)

$(EXECUTABLE): $(SRCS_CU) $(SRCS_CPP)
	$(NVCC) $(CFLAGS) -o $@ $(SRCS_CU) $(SRCS_CPP)

test_vuln: tests/test_vuln.cpp src/brainwallet_cuda.cu $(TEST_SRCS_CPP)
	$(NVCC) $(CFLAGS) -o test_vuln $^

clean:
	rm -f $(EXECUTABLE) test_vuln

.PHONY: all clean test_vuln
