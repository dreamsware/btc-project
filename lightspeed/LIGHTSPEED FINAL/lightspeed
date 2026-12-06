#!/bin/bash
# ═══════════════════════════════════════════════════════════════════════════════
# LIGHTSPEED KANGAROO SOLVER — Auto-Setup & Launcher
# ═══════════════════════════════════════════════════════════════════════════════
# Version is defined ONCE in include/version.h and read from there — never
# hard-code it here, or the two will drift apart.
# ═══════════════════════════════════════════════════════════════════════════════
# Usage:  ./lightspeed config.txt
#
# This script IS the main entry point. It:
#   1) Checks all required libraries and tools
#   2) Installs missing dependencies automatically
#   3) Builds lightspeed_core if needed
#   4) Detects existing checkpoint files
#   5) Verifies GPU(s)
#   6) Launches the solver
# ═══════════════════════════════════════════════════════════════════════════════
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
CORE_BIN="$SCRIPT_DIR/lightspeed_core"

# Auto-detect CUDA path (highest version installed)
CUDA_PATH=""
for d in $(ls -d /usr/local/cuda-* 2>/dev/null | sort -V -r); do
    if [ -x "$d/bin/nvcc" ]; then
        CUDA_PATH="$d"
        break
    fi
done
if [ -z "$CUDA_PATH" ] && [ -x "/usr/local/cuda/bin/nvcc" ]; then
    CUDA_PATH="/usr/local/cuda"
fi
if [ -z "$CUDA_PATH" ]; then
    CUDA_PATH="/usr/local/cuda"  # fallback for error messages
fi

# ─── Colors ───
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
RED='\033[0;31m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

# ─── Argument check ───
if [ $# -lt 1 ]; then
    echo -e "${RED}Usage: ./lightspeed <config_file.txt>${NC}"
    exit 1
fi

# The launcher cd's into its own folder, so a relative config path must be
# resolved first: as given (from the caller's cwd), else relative to this folder.
CONFIG_FILE="$1"
if [ -f "$CONFIG_FILE" ]; then
    CONFIG_FILE="$(readlink -f "$CONFIG_FILE")"
elif [ -f "$SCRIPT_DIR/$CONFIG_FILE" ]; then
    CONFIG_FILE="$(readlink -f "$SCRIPT_DIR/$CONFIG_FILE")"
else
    echo -e "${RED}Error: Config file '$1' not found (looked in $(pwd) and $SCRIPT_DIR)${NC}"
    exit 1
fi

MISSING=0
INSTALLED=0

# Read the version from the single source of truth
LS_VERSION=$(grep -oP '#define\s+LIGHTSPEED_VERSION\s+"\K[^"]+' \
             "$SCRIPT_DIR/include/version.h" 2>/dev/null || echo "unknown")

echo ""
echo -e "${BOLD}${CYAN}╔══════════════════════════════════════════════════════════════╗${NC}"
echo -e "${BOLD}${CYAN}║   LIGHTSPEED KANGAROO SOLVER — Dependency Check & Setup     ║${NC}"
echo -e "${BOLD}${CYAN}╚══════════════════════════════════════════════════════════════╝${NC}"
echo -e "  version ${BOLD}${GREEN}v${LS_VERSION}${NC}"
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# Helper: check command exists, install package if missing
# ═══════════════════════════════════════════════════════════════════════════════
check_and_install_pkg() {
    local name="$1"
    local cmd="$2"
    local pkg="$3"

    if command -v "$cmd" &>/dev/null; then
        echo -e "  [${GREEN} OK ${NC}] $name"
    else
        echo -e "  [${YELLOW}MISS${NC}] $name — installing $pkg..."
        if sudo apt-get install -y "$pkg" > /dev/null 2>&1; then
            echo -e "  [${GREEN}INST${NC}] $name installed successfully"
            ((INSTALLED++))
        else
            echo -e "  [${RED}FAIL${NC}] Cannot install $pkg — install manually"
            ((MISSING++))
        fi
    fi
}

# ═══════════════════════════════════════════════════════════════════════════════
# [1/5] Build tools: g++, make, git, autotools
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}[1/5] Build tools${NC}"
check_and_install_pkg "g++ compiler" "g++" "g++"
check_and_install_pkg "make" "make" "make"
check_and_install_pkg "git" "git" "git"

# autoconf/automake/libtool needed for building libsecp256k1 from source
for tool in autoconf automake libtool; do
    if command -v "$tool" &>/dev/null; then
        echo -e "  [${GREEN} OK ${NC}] $tool"
    else
        echo -e "  [${YELLOW}MISS${NC}] $tool — installing..."
        sudo apt-get install -y "$tool" > /dev/null 2>&1 && ((INSTALLED++)) || true
    fi
done
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# [2/5] CUDA Toolkit (nvcc + libcudart)
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}[2/5] CUDA Toolkit${NC}"

CUDA_OK=0
if [ -d "$CUDA_PATH" ] && [ -x "$CUDA_PATH/bin/nvcc" ]; then
    NVCC_VER=$("$CUDA_PATH/bin/nvcc" --version 2>/dev/null | grep "release" | sed 's/.*release //' | sed 's/,.*//')
    echo -e "  [${GREEN} OK ${NC}] CUDA toolkit $NVCC_VER ($CUDA_PATH)"
    CUDA_OK=1
else
    # Check alternative CUDA paths
    for ALT in /usr/local/cuda /usr/local/cuda-*; do
        if [ -x "$ALT/bin/nvcc" ] 2>/dev/null; then
            NVCC_VER=$("$ALT/bin/nvcc" --version 2>/dev/null | grep "release" | sed 's/.*release //' | sed 's/,.*//')
            echo -e "  [${YELLOW}WARN${NC}] CUDA found at $ALT (release $NVCC_VER)"
            echo -e "         Expected: $CUDA_PATH"
            echo -e "         Create symlink: sudo ln -s $ALT $CUDA_PATH"
            echo -e "         Or update CUDA_PATH in Makefile"
            CUDA_OK=1
            break
        fi
    done
    if [ "$CUDA_OK" -eq 0 ] && command -v nvcc &>/dev/null; then
        NVCC_VER=$(nvcc --version 2>/dev/null | grep "release" | sed 's/.*release //' | sed 's/,.*//')
        echo -e "  [${YELLOW}WARN${NC}] nvcc in PATH (release $NVCC_VER) but not at $CUDA_PATH"
        CUDA_OK=1
    fi
    if [ "$CUDA_OK" -eq 0 ]; then
        echo -e "  [${RED}FAIL${NC}] CUDA toolkit NOT found"
        echo -e "         Download from: https://developer.nvidia.com/cuda-downloads"
        echo -e "         Expected path: $CUDA_PATH"
        ((MISSING++))
    fi
fi

# libcudart
if ldconfig -p 2>/dev/null | grep -q libcudart; then
    echo -e "  [${GREEN} OK ${NC}] libcudart (CUDA runtime library)"
elif [ -f "$CUDA_PATH/lib64/libcudart.so" ] 2>/dev/null; then
    echo -e "  [${GREEN} OK ${NC}] libcudart (in $CUDA_PATH/lib64)"
elif ls /usr/local/cuda*/lib64/libcudart.so 2>/dev/null | head -1 > /dev/null; then
    echo -e "  [${GREEN} OK ${NC}] libcudart (found in CUDA lib64)"
else
    echo -e "  [${RED}FAIL${NC}] libcudart not found — part of CUDA toolkit"
    ((MISSING++))
fi
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# [3/5] NVIDIA Driver & NVML
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}[3/5] NVIDIA Driver & NVML${NC}"

if command -v nvidia-smi &>/dev/null; then
    DRIVER_VER=$(nvidia-smi --query-gpu=driver_version --format=csv,noheader 2>/dev/null | head -1)
    GPU_COUNT=$(nvidia-smi --query-gpu=name --format=csv,noheader 2>/dev/null | wc -l)
    GPU_NAME=$(nvidia-smi --query-gpu=name --format=csv,noheader 2>/dev/null | head -1)
    echo -e "  [${GREEN} OK ${NC}] NVIDIA driver $DRIVER_VER"
    echo -e "  [${GREEN} OK ${NC}] $GPU_COUNT GPU(s) detected: $GPU_NAME"
else
    echo -e "  [${RED}FAIL${NC}] nvidia-smi not found — NVIDIA driver not installed"
    echo -e "         Install from: https://www.nvidia.com/drivers"
    ((MISSING++))
fi

# libnvidia-ml (NVML)
if ldconfig -p 2>/dev/null | grep -q libnvidia-ml; then
    echo -e "  [${GREEN} OK ${NC}] libnvidia-ml (NVML)"
elif [ -f "/usr/lib/x86_64-linux-gnu/libnvidia-ml.so.1" ] || [ -f "/usr/lib64/libnvidia-ml.so.1" ]; then
    echo -e "  [${GREEN} OK ${NC}] libnvidia-ml (found in system lib)"
else
    echo -e "  [${YELLOW}WARN${NC}] libnvidia-ml not detected via ldconfig"
    echo -e "         Usually included with NVIDIA driver. Build may still succeed."
fi
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# [4/5] libsecp256k1
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}[4/5] libsecp256k1 (elliptic curve library)${NC}"

SECP_LIB=0
SECP_HDR=0

# Check library
if ldconfig -p 2>/dev/null | grep -q libsecp256k1; then
    SECP_LIB=1
    echo -e "  [${GREEN} OK ${NC}] libsecp256k1.so (system)"
elif [ -f "/usr/local/lib/libsecp256k1.so" ] || [ -f "/usr/local/lib/libsecp256k1.a" ]; then
    SECP_LIB=1
    echo -e "  [${GREEN} OK ${NC}] libsecp256k1 (/usr/local/lib)"
elif [ -f "/usr/lib/x86_64-linux-gnu/libsecp256k1.a" ] || [ -f "/usr/lib/x86_64-linux-gnu/libsecp256k1.so" ]; then
    SECP_LIB=1
    echo -e "  [${GREEN} OK ${NC}] libsecp256k1 (/usr/lib/x86_64-linux-gnu)"
fi

# Check header
if [ -f "/usr/local/include/secp256k1.h" ] || [ -f "/usr/include/secp256k1.h" ]; then
    SECP_HDR=1
    echo -e "  [${GREEN} OK ${NC}] secp256k1.h (header)"
fi

# Install if missing
if [ "$SECP_LIB" -eq 0 ] || [ "$SECP_HDR" -eq 0 ]; then
    echo -e "  [${YELLOW}MISS${NC}] libsecp256k1 — attempting installation..."

    # Try apt package first (libsecp256k1-dev)
    if sudo apt-get install -y libsecp256k1-dev > /dev/null 2>&1; then
        echo -e "  [${GREEN}INST${NC}] libsecp256k1 installed via apt"
        ((INSTALLED++))
    else
        # Build from source
        echo -e "  [${YELLOW}....${NC}] apt package not available — building from source..."
        TMPDIR=$(mktemp -d)
        BUILD_OK=0
        (
            cd "$TMPDIR"
            git clone https://github.com/bitcoin-core/secp256k1.git 2>/dev/null
            cd secp256k1
            ./autogen.sh > /dev/null 2>&1
            ./configure --enable-module-recovery > /dev/null 2>&1
            make -j"$(nproc)" > /dev/null 2>&1
            sudo make install > /dev/null 2>&1
            sudo ldconfig > /dev/null 2>&1
        ) && BUILD_OK=1

        if [ "$BUILD_OK" -eq 1 ] && { [ -f "/usr/local/lib/libsecp256k1.so" ] || [ -f "/usr/local/lib/libsecp256k1.a" ]; }; then
            echo -e "  [${GREEN}INST${NC}] libsecp256k1 built and installed from source"
            ((INSTALLED++))
        else
            echo -e "  [${RED}FAIL${NC}] Could not build libsecp256k1"
            echo -e "         Manual install: git clone https://github.com/bitcoin-core/secp256k1"
            echo -e "         cd secp256k1 && ./autogen.sh && ./configure && make && sudo make install"
            ((MISSING++))
        fi
        rm -rf "$TMPDIR"
    fi
fi
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# [5/5] Dependency Summary
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}[5/5] Summary${NC}"
echo "──────────────────────────────────────────────────────────────"

if [ "$MISSING" -gt 0 ]; then
    echo -e "  ${RED}$MISSING critical dependency(ies) missing — cannot proceed${NC}"
    echo -e "  ${RED}Fix the issues above and re-run: ./lightspeed $CONFIG_FILE${NC}"
    exit 1
fi

if [ "$INSTALLED" -gt 0 ]; then
    echo -e "  ${GREEN}Installed $INSTALLED missing dependency(ies) automatically${NC}"
fi
echo -e "  ${GREEN}All dependencies satisfied${NC}"
echo ""

# Pause so the user can read the dependency check results
[ -t 1 ] && sleep 3

# ═══════════════════════════════════════════════════════════════════════════════
# Build lightspeed_core if not present or sources are newer
# ═══════════════════════════════════════════════════════════════════════════════
NEED_BUILD=0
HAVE_NVCC=0
if [ -x "$CUDA_PATH/bin/nvcc" ] || command -v nvcc >/dev/null 2>&1; then HAVE_NVCC=1; fi

if [ ! -f "$CORE_BIN" ]; then
    echo -e "${YELLOW}Binary 'lightspeed_core' not found — building...${NC}"
    NEED_BUILD=1
else
    # Only the real sources count (not archivio/, not copies): a folder that was
    # just copied or moved has fresh timestamps and must not force a rebuild.
    NEWEST_SRC=0
    while IFS= read -r -d '' srcfile; do
        SRC_TIME=$(stat -c "%Y" "$srcfile" 2>/dev/null || echo 0)
        [ "$SRC_TIME" -gt "$NEWEST_SRC" ] && NEWEST_SRC=$SRC_TIME
    done < <(find "$SCRIPT_DIR/src" "$SCRIPT_DIR/include" "$SCRIPT_DIR/kernels" "$SCRIPT_DIR/main.cu" "$SCRIPT_DIR/Makefile" \
                  \( -name "*.cu" -o -name "*.cpp" -o -name "*.h" -o -name "*.cuh" -o -name "Makefile" \) -print0 2>/dev/null)

    BIN_TIME=$(stat -c "%Y" "$CORE_BIN" 2>/dev/null || echo 0)
    if [ "$NEWEST_SRC" -gt "$BIN_TIME" ]; then
        if [ "$HAVE_NVCC" -eq 1 ]; then
            echo -e "${YELLOW}Sources modified since last build — rebuilding (incremental)...${NC}"
            NEED_BUILD=1
        else
            echo -e "${YELLOW}Sources look newer but no CUDA toolkit here — using the existing binary${NC}"
        fi
    else
        echo -e "${GREEN}Binary 'lightspeed_core' is up to date${NC}"
    fi
fi

if [ "$NEED_BUILD" -eq 1 ]; then
    if [ "$HAVE_NVCC" -ne 1 ]; then
        echo -e "${RED}Cannot build: no CUDA toolkit (nvcc) found. Install it, or copy a built lightspeed_core here.${NC}"
        exit 1
    fi
    echo -e "${CYAN}Building lightspeed_core...${NC}"
    echo ""
    cd "$SCRIPT_DIR"
    # Incremental make (never 'make clean': a failed build must not destroy a working binary)
    if ! make lightspeed_core lightspeed; then
        echo ""
        echo -e "${RED}Build FAILED${NC}"
        exit 1
    fi
    echo ""
    echo -e "${GREEN}Build successful!${NC}"
fi
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# Checkpoint detection
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}Checkpoint detection${NC}"
echo "──────────────────────────────────────────────────────────────"

CKPT_COUNT=0
for ckpt in "$SCRIPT_DIR"/lightspeed_ckpt_*.bin; do
    [ -f "$ckpt" ] || continue
    SIZE=$(stat -c "%s" "$ckpt" 2>/dev/null || echo 0)
    DATE=$(stat -c "%y" "$ckpt" 2>/dev/null | cut -d. -f1)
    # Format size
    if [ "$SIZE" -ge $((1024*1024*1024)) ]; then
        FSIZE="$(echo "scale=1; $SIZE/1073741824" | bc) GB"
    elif [ "$SIZE" -ge $((1024*1024)) ]; then
        FSIZE="$(echo "scale=1; $SIZE/1048576" | bc) MB"
    elif [ "$SIZE" -ge 1024 ]; then
        FSIZE="$(echo "scale=1; $SIZE/1024" | bc) KB"
    else
        FSIZE="${SIZE} B"
    fi
    echo -e "  [${GREEN}FOUND${NC}] $(basename "$ckpt") — $FSIZE — $DATE"
    CKPT_COUNT=$((CKPT_COUNT + 1))
done

if [ "$CKPT_COUNT" -eq 0 ]; then
    echo -e "  [${YELLOW} -- ${NC}] No checkpoint found — will start fresh"
else
    echo -e "  The solver will automatically load the compatible checkpoint."
fi
echo ""

# ═══════════════════════════════════════════════════════════════════════════════
# GPU verification
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${CYAN}GPU verification${NC}"
echo "──────────────────────────────────────────────────────────────"

if command -v nvidia-smi &>/dev/null; then
    nvidia-smi --query-gpu=index,name,memory.total,driver_version,compute_cap \
        --format=csv,noheader 2>/dev/null | while IFS=, read -r idx name mem drv cc; do
        echo -e "  [GPU $idx]$name —$mem — driver$drv — compute$cc"
    done
else
    echo -e "  ${YELLOW}nvidia-smi not available — skipping GPU details${NC}"
fi
echo ""

# Pause so the user can read checkpoint & GPU info
[ -t 1 ] && sleep 3

# ═══════════════════════════════════════════════════════════════════════════════
# Launch the solver
# ═══════════════════════════════════════════════════════════════════════════════
echo -e "${GREEN}══════════════════════════════════════════════════════════════${NC}"
echo -e "${GREEN}  Launching Lightspeed Kangaroo Solver...${NC}"
echo -e "${GREEN}══════════════════════════════════════════════════════════════${NC}"
echo ""

cd "$SCRIPT_DIR"

# Ensure CUDA runtime library is findable
if [ -d "$CUDA_PATH/lib64" ]; then
    export LD_LIBRARY_PATH="$CUDA_PATH/lib64:${LD_LIBRARY_PATH:-}"
fi

exec "$CORE_BIN" "$CONFIG_FILE"
