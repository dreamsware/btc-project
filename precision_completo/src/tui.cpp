#include "tui.h"
#include "input_parser.h"
#include "gpu_process.h"
#include "blockchain.h"
#include "address_gen.h"
#include "xls_writer.h"
#include "tx_parser.h"
#include "nonce_analysis.h"
#include "sighash.h"
#include "privkey_recovery.h"
#include "brainwallet.h"
#include "vuln_config.h"
#include "single_addr_scan.h"
#include "tx_fingerprint.h"

#include <curl/curl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <string>
#include <atomic>
#include <thread>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <csignal>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <termios.h>
#include <dirent.h>
#include <vector>
#include <set>
#include <map>
#include <algorithm>
#include <fstream>
#include <cmath>

// ============================================================================
// True color (24-bit RGB) — fixed colors independent of terminal theme
// ============================================================================
#define RST      "\033[0m\033[48;2;0;0;0m"
#define BOLD     "\033[1m"
#define CYAN     "\033[38;2;0;200;200m"
#define GREEN    "\033[38;2;0;200;0m"
#define YELLOW   "\033[38;2;255;215;0m"
#define WHITE    "\033[38;2;192;192;192m"
#define BCYAN    "\033[1m\033[38;2;0;255;255m"
#define BGREEN   "\033[1m\033[38;2;0;255;0m"
#define BYELLOW  "\033[1m\033[38;2;255;215;0m"
#define BWHITE   "\033[1m\033[38;2;255;255;255m"
#define BRED     "\033[1m\033[38;2;255;50;50m"

// Loading animation: bold blue text on yellow background
#define LOADING_STYLE "\033[1m\033[38;2;0;80;255m\033[48;2;255;215;0m"

// ============================================================================
// Global state
// ============================================================================
static std::atomic<int>  g_marginLeft{0};
static std::atomic<int>  g_fixedRows{0};
static std::atomic<int>  g_menuBoxRow{0};   // row where menu box starts
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_resizeFlag{false};
static std::atomic<bool> g_killSwitch{false};
static std::atomic<bool> g_loadingActive{false};
static std::atomic<bool> g_toolsVisible{false};
static std::atomic<int>  g_toolsBoxRow{0};

// Kill switch ESC tracking
static std::atomic<int> g_escCount{0};
static std::chrono::steady_clock::time_point g_lastEscTime;
static std::mutex g_escMutex;

// Input sink
static std::atomic<bool> g_inputSinkRunning{false};
static std::thread g_inputSinkThread;

// Saved argc/argv for restart
static int    g_argc = 0;
static char** g_argv = nullptr;

// ============================================================================
// Terminal helpers
// ============================================================================
static void clearScreen() {
    printf("\033c"                   // RIS: full terminal reset (clears scrollback on most terms)
           "\033[?25l"               // re-hide cursor (reset may show it)
           "\033[r"                  // reset scroll region
           "\033[H"                  // cursor to home
           "\033[48;2;0;0;0m"       // set black background BEFORE clearing
           "\033[2J"                 // erase visible screen (cells get black bg)
           "\033[3J"                 // erase scrollback buffer
           "\033[H");                // cursor to home
    fflush(stdout);
}

static int getTerminalWidth() {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0)
        return w.ws_col;
    return 80;
}

static int getTerminalHeight() {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row > 0)
        return w.ws_row;
    return 24;
}

static void recalcMargin() {
    int termW = getTerminalWidth();
    int contentW = 174;
    g_marginLeft = (termW > contentW) ? (termW - contentW) / 2 : 0;
}

// Center text within given width
static std::string centerPad(const std::string& text, int width) {
    int textLen = (int)text.size();
    if (textLen >= width) return text;
    int left = (width - textLen) / 2;
    int right = width - textLen - left;
    return std::string(left, ' ') + text + std::string(right, ' ');
}

// Solid block line
static void bannerSolidLine(int width, const char* color) {
    int ml = g_marginLeft.load();
    if (ml > 0) printf("%*s", ml, "");
    printf("%s", color);
    for (int i = 0; i < width; ++i) printf("\u2588");
    printf(RST "\n");
}

// ============================================================================
// Raw mode terminal management
// ============================================================================
static struct termios g_origTermios;
static bool g_rawModeActive = false;

static void enableRawMode() {
    if (g_rawModeActive) return;
    tcgetattr(STDIN_FILENO, &g_origTermios);
    struct termios raw = g_origTermios;
    raw.c_lflag &= ~(ECHO | ICANON);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    g_rawModeActive = true;
}

static void disableRawMode() {
    if (!g_rawModeActive) return;
    tcsetattr(STDIN_FILENO, TCSANOW, &g_origTermios);
    g_rawModeActive = false;
}

// ============================================================================
// Kill switch (ESC x3 entro 2 secondi)
// ============================================================================
static void activateKillSwitch() {
    if (g_killSwitch.exchange(true)) return;
    g_loadingActive = false;
}

static void registerEsc() {
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g_escMutex);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_lastEscTime).count();
    if (elapsed > 2000) g_escCount = 0;
    g_escCount++;
    g_lastEscTime = now;
    if (g_escCount >= 3) {
        activateKillSwitch();
    }
}

// ============================================================================
// Input sink thread (consuma tasti durante fasi non-interattive)
// ============================================================================
static void inputSinkLoop() {
    struct termios oldt, newt;
    tcgetattr(STDIN_FILENO, &oldt);
    newt = oldt;
    newt.c_lflag &= ~(ECHO | ICANON);
    newt.c_cc[VMIN] = 0;
    newt.c_cc[VTIME] = 2;  // 200ms timeout
    tcsetattr(STDIN_FILENO, TCSANOW, &newt);

    while (g_inputSinkRunning && !g_killSwitch) {
        int ch = getchar();
        if (ch == EOF) continue;
        if (ch == 0x1B) {
            struct termios nbt = newt;
            nbt.c_cc[VTIME] = 1;  // 100ms
            tcsetattr(STDIN_FILENO, TCSANOW, &nbt);
            int next = getchar();
            if (next == EOF) {
                clearerr(stdin);
                registerEsc();
            } else {
                while (getchar() != EOF) {}
                clearerr(stdin);
            }
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
        }
    }

    tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
}

static void startInputSink() {
    g_inputSinkRunning = true;
    g_inputSinkThread = std::thread(inputSinkLoop);
}

static void stopInputSink() {
    g_inputSinkRunning = false;
    if (g_inputSinkThread.joinable()) g_inputSinkThread.join();
    clearerr(stdin);
}

// ============================================================================
// Silent key reader (F1-F5, F9, F10, q, ESC kill switch)
// Returns: 1-5 for F1-F5, 9 for F9, 0 for F10, 10 for 'q', -99 for kill, -1 ignored
// ============================================================================
static int readSilentChoice() {
    // Usa read() diretto per evitare problemi con stdio buffer
    struct termios cur, saved;
    tcgetattr(STDIN_FILENO, &saved);
    cur = saved;
    cur.c_lflag &= ~(ECHO | ICANON);
    cur.c_cc[VMIN] = 1;
    cur.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &cur);

    unsigned char ch;
    ssize_t n = read(STDIN_FILENO, &ch, 1);

    if (n != 1) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        return -1;
    }

    // 'q' = uscita rapida (alternativa a F10)
    if (ch == 'q' || ch == 'Q') {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        return 10;
    }

    if (ch == 0x1B) {
        // Switch to timeout mode per leggere resto sequenza
        cur.c_cc[VMIN] = 0;
        cur.c_cc[VTIME] = 2;  // 200ms timeout
        tcsetattr(STDIN_FILENO, TCSANOW, &cur);

        unsigned char next;
        n = read(STDIN_FILENO, &next, 1);

        if (n != 1) {
            // ESC solitario
            registerEsc();
            tcsetattr(STDIN_FILENO, TCSANOW, &saved);
            return g_killSwitch ? -99 : -1;
        }

        int result = -1;

        if (next == 'O') {
            // ESC O P/Q/R/S = F1-F4
            unsigned char fn;
            if (read(STDIN_FILENO, &fn, 1) == 1) {
                switch (fn) {
                    case 'P': result = 1; break;
                    case 'Q': result = 2; break;
                    case 'R': result = 3; break;
                    case 'S': result = 4; break;
                }
            }
        } else if (next == '[') {
            // CSI sequence: leggi cifre + terminatore
            unsigned char seq[16];
            int si = 0;
            while (si < 15) {
                if (read(STDIN_FILENO, &seq[si], 1) != 1) break;
                unsigned char c = seq[si];
                si++;
                if (c == '~' || (c >= 'A' && c <= 'Z')) break;
            }
            if (si >= 2 && seq[si - 1] == '~') {
                int code = 0;
                for (int k = 0; k < si - 1; k++) {
                    if (seq[k] >= '0' && seq[k] <= '9')
                        code = code * 10 + (seq[k] - '0');
                    else if (seq[k] == ';')
                        break;  // skip modifier (es. \033[21;2~)
                }
                switch (code) {
                    case 11: result = 1; break;  // F1
                    case 12: result = 2; break;  // F2
                    case 13: result = 3; break;  // F3
                    case 14: result = 4; break;  // F4
                    case 15: result = 5; break;  // F5
                    case 19: result = 8; break;  // F8
                    case 20: result = 9; break;  // F9
                    case 21: result = 0; break;  // F10
                }
            }
        }

        // Drain residuo con timeout breve
        unsigned char drain_buf[64];
        while (read(STDIN_FILENO, drain_buf, sizeof(drain_buf)) > 0) {}

        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        return result;
    }

    // Multi-byte UTF-8 — consuma e ignora
    { unsigned char drain[4]; ssize_t r;
      if ((ch & 0xE0) == 0xC0) { r = read(STDIN_FILENO, drain, 1); (void)r; }
      else if ((ch & 0xF0) == 0xE0) { r = read(STDIN_FILENO, drain, 2); (void)r; }
      else if ((ch & 0xF8) == 0xF0) { r = read(STDIN_FILENO, drain, 3); (void)r; }
    }

    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    return -1;
}

// ============================================================================
// Scroll region
// ============================================================================
static void setScrollRegion(int firstRow) {
    int termH = getTerminalHeight();
    printf("\033[%d;%dr", firstRow, termH);
    printf("\033[%d;1H", firstRow);
    fflush(stdout);
}

static void resetScrollRegion() {
    printf("\033[r");
    fflush(stdout);
}

// ============================================================================
// Loading animation
// ============================================================================
static void loadingAnimationLoop(int row) {
    int ml = g_marginLeft.load();
    printf("\033[%d;%dH" LOADING_STYLE " LOADING" RST, row, 1 + ml);
    fflush(stdout);

    int col = 10 + ml;
    while (g_loadingActive) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        if (!g_loadingActive) break;
        printf("\033[%d;%dH" LOADING_STYLE "." RST, row, col);
        fflush(stdout);
        col++;
        if (col > 110 + ml) {
            printf("\033[%d;%dH\033[K", row, 10 + ml);
            fflush(stdout);
            col = 10 + ml;
        }
    }

    // Clear loading line
    printf("\033[%d;%dH\033[2K", row, 1 + ml);
    fflush(stdout);
}

// ============================================================================
// Horizontal border helpers
// ============================================================================
static std::string makeHBorder(const char* left, const char* right, int inner) {
    std::string s = left;
    for (int i = 0; i < inner; i++) s += "\u2550"; // ═
    s += right;
    return s;
}

// ============================================================================
// ASCII Art Banner "PRECISION"
// ============================================================================

// Menu box dimensions (per singolo box, 2 colonne interne)
static const int MENU_INNER = 50;   // inner width (23 + 1 sep + 26)
static const int MENU_GAP = 4;      // spazio tra i due box
static const int MENU_COL_W = 23;   // larghezza colonna sinistra; destra = MENU_INNER - MENU_COL_W - 1 = 26

// MENU PRINCIPALE: 2 colonne x 5 righe
static const char* MENU_LEFT[] = {
    "F1 ADDRESSES COMPLETER",
    "F2 SECRET TO PUBLIC",
    "F3 ADDRESSES FFOUNDER",
    "F4 FPRINT FFOUNDER",
    "F5 EMPTY"
};
static const char* MENU_RIGHT[] = {
    "F6 EMPTY",
    "F7 EMPTY",
    "F8 RIAVVIA PROGRAMMA",
    "F9 KILL TASK",
    "F10 ESCI  (O PREMI Q)"
};

// STRUMENTI: 2 colonne x 5 righe (lettere A-J per evitare conflitto con F-keys)
static const char* TOOLS_LEFT[] = {
    "A  DB SEARCH",
    "B  ADDRESS SEARCH",
    "C  EMPTY",
    "D  OUTGOING TRANS.",
    "E  EMPTY"
};
static const char* TOOLS_RIGHT[] = {
    "F  EMPTY",
    "G  EMPTY",
    "H  EMPTY",
    "I  SAVE AND QUIT",
    "ESC ABORT"
};
static const int BOX_ROWS = 5;  // righe per box

// F4 FPRINT FFOUNDER tool labels
static const char* FP_TOOLS_LEFT[] = {
    "A  CONFRONTO ARCHIVIO",
    "B  ANALISI GRUPPO",
    "C  CERCA NEL DB",
    "D  CROSS-COMPARE",
    "E  EMPTY"
};
static const char* FP_TOOLS_RIGHT[] = {
    "F  EMPTY",
    "G  EMPTY",
    "H  EMPTY",
    "I  EMPTY",
    "ESC TORNA AL MENU"
};

// Emergency menu labels
static const char* EMERGENCY_LABELS[] = {
    "",
    "",
    " KILL SWITCH (ESCx3)",
    "",
    "F8 Riavvia programma",
    "F10 Esci"
};

static int printBanner() {
    int termW = getTerminalWidth();
    int ml = g_marginLeft.load();
    std::string margin(ml, ' ');
    int row = 1;

    if (termW >= 176) {
        // === FULL BANNER (174 cols) ===
        // Art "PRECISIONS  TOOLS" = 124 cols, centered in 170 inner (174 - 4 border)
        std::string padL(23, ' ');
        std::string padR(23, ' ');
        std::string decoL(30, ' ');
        std::string decoR(27, ' ');

        bannerSolidLine(174, BYELLOW); row++;

        // Decorative crypto line (top)
        printf("%s" BYELLOW "\u2588\u2588" BCYAN "%s"
               "            \u20bf \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 "
               "$ \u2581\u2582\u2584\u2586\u2588\u2586\u2584\u2582\u2581 "
               "\u20ac \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 "
               "\u2191\u2191 \u2581\u2582\u2584\u2586\u2588\u2586\u2584\u2582\u2581 "
               "\u20bf \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 "
               "$ \u2581\u2582\u2584\u2586\u2588\u2586\u2584\u2582\u2581 "
               "\u20ac \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 "
               "\u2191\u2191 \u20bf            "
               "%s" BYELLOW "\u2588\u2588" RST "\n",
               margin.c_str(), decoL.c_str(), decoR.c_str());
        row++;

        bannerSolidLine(174, BYELLOW); row++;

        // Empty line inside banner
        std::string emptyLine(170, ' ');
        printf("%s" BYELLOW "\u2588\u2588" "%s" "\u2588\u2588" RST "\n", margin.c_str(), emptyLine.c_str());
        row++;

        // ASCII art "PRECISIONS  TOOLS" — 124 cols, padL=23, padR=23
        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2557   \u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557        \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2557     \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d        \u255a\u2550\u2550\u2588\u2588\u2554\u2550\u2550\u255d\u2588\u2588\u2554\u2550\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2551     \u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2551     \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2551\u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2554\u2588\u2588\u2557 \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557           \u2588\u2588\u2551   \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551     \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u2588\u2588\u2554\u2550\u2550\u2550\u255d \u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u255d  \u2588\u2588\u2551     \u2588\u2588\u2551\u255a\u2550\u2550\u2550\u2550\u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551\u255a\u2588\u2588\u2557\u2588\u2588\u2551\u255a\u2550\u2550\u2550\u2550\u2588\u2588\u2551           \u2588\u2588\u2551   \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551     \u255a\u2550\u2550\u2550\u2550\u2588\u2588\u2551"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u2588\u2588\u2551     \u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2551\u2588\u2588\u2551\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551 \u255a\u2588\u2588\u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2551           \u2588\u2588\u2551   \u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2551"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        printf("%s" BYELLOW "\u2588\u2588" BGREEN "%s"
               "\u255a\u2550\u255d     \u255a\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u255d  \u255a\u2550\u2550\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d           \u255a\u2550\u255d    \u255a\u2550\u2550\u2550\u2550\u2550\u255d  \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d"
               "%s" BYELLOW "\u2588\u2588" RST "\n", margin.c_str(), padL.c_str(), padR.c_str());
        row++;

        // Empty line
        printf("%s" BYELLOW "\u2588\u2588" "%s" "\u2588\u2588" RST "\n", margin.c_str(), emptyLine.c_str());
        row++;

        bannerSolidLine(174, BYELLOW); row++;

    } else if (termW >= 80) {
        // === MEDIUM BANNER ===
        int w = termW;
        int inner = w - 4;

        bannerSolidLine(w, BYELLOW); row++;
        std::string syms = "\u20bf \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 $ \u2581\u2582\u2584\u2586\u2588\u2586\u2584\u2582\u2581 \u20ac \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 \u2191\u2191 \u20bf";
        printf(BYELLOW "\u2588\u2588" BCYAN "%s" BYELLOW "\u2588\u2588" RST "\n", centerPad(syms, inner).c_str());
        row++;
        bannerSolidLine(w, BYELLOW); row++;
        printf(BYELLOW "\u2588\u2588" BGREEN "%s" BYELLOW "\u2588\u2588" RST "\n",
               centerPad("P R E C I S I O N S   T O O L S", inner).c_str());
        row++;
        bannerSolidLine(w, BYELLOW); row++;
        std::string syms2 = "\u20bf \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 $ \u2581\u2582\u2584\u2586\u2588\u2586\u2584\u2582\u2581 \u20ac \u2582\u2583\u2585\u2587\u2588\u2587\u2585\u2583\u2582 \u2193\u2193 \u20bf";
        printf(BYELLOW "\u2588\u2588" BCYAN "%s" BYELLOW "\u2588\u2588" RST "\n", centerPad(syms2, inner).c_str());
        row++;
        bannerSolidLine(w, BYELLOW); row++;

    } else {
        // === COMPACT BANNER ===
        int w = std::max(termW, 40);
        int inner = w - 4;

        bannerSolidLine(w, BYELLOW); row++;
        printf(BYELLOW "\u2588\u2588" BGREEN "%s" BYELLOW "\u2588\u2588" RST "\n",
               centerPad("PRECISIONS TOOLS", inner).c_str());
        row++;
        bannerSolidLine(w, BYELLOW); row++;
    }

    return row - 1;
}

// ============================================================================
// Menu box
// ============================================================================
static void printMenuBox(const char* title, const char* labels[], int numLabels, const char* borderColor) {
    int r = g_menuBoxRow.load();
    int ml = g_marginLeft.load();

    std::string top = makeHBorder("\u2554", "\u2557", MENU_INNER);
    std::string mid = makeHBorder("\u2560", "\u2563", MENU_INNER);
    std::string bot = makeHBorder("\u255a", "\u255d", MENU_INNER);

    // Left-align the box with the banner
    int boxCol = 1;

    // Top border
    printf("\033[%d;%dH%s%s" RST, r, boxCol + ml, borderColor, top.c_str());

    // Title
    std::string titlePad = centerPad(title, MENU_INNER);
    printf("\033[%d;%dH%s\u2551" BWHITE "%s%s\u2551" RST, r+1, boxCol + ml,
           borderColor, titlePad.c_str(), borderColor);

    // Separator
    printf("\033[%d;%dH%s%s" RST, r+2, boxCol + ml, borderColor, mid.c_str());

    // Content rows
    for (int i = 1; i <= numLabels; i++) {
        char padded[128];
        snprintf(padded, sizeof(padded), "%-*.*s", MENU_INNER, MENU_INNER, labels[i]);
        printf("\033[%d;%dH%s\u2551" BWHITE "%s%s\u2551" RST, r+2+i, boxCol + ml,
               borderColor, padded, borderColor);
    }

    // Bottom border
    printf("\033[%d;%dH%s%s" RST, r+2+numLabels+1, boxCol + ml, borderColor, bot.c_str());

    fflush(stdout);
}

// Helper: disegna un singolo box con 2 colonne interne
static void drawDualColBox(int r, int col, const char* title,
                           const char* left[], const char* right[], int rows) {
    std::string top = makeHBorder("\u2554", "\u2557", MENU_INNER);
    std::string mid = makeHBorder("\u2560", "\u2563", MENU_INNER);
    std::string bot = makeHBorder("\u255a", "\u255d", MENU_INNER);

    // Top border
    printf("\033[%d;%dH" BGREEN "%s" RST, r, col, top.c_str());

    // Title
    std::string titlePad = centerPad(title, MENU_INNER);
    printf("\033[%d;%dH" BGREEN "\u2551" BWHITE "%s" BGREEN "\u2551" RST,
           r + 1, col, titlePad.c_str());

    // Separator
    printf("\033[%d;%dH" BGREEN "%s" RST, r + 2, col, mid.c_str());

    // Content rows: 2 colonne con separatore verticale
    // Left col = MENU_COL_W (23); right col = MENU_INNER - MENU_COL_W - 1 (26)
    static const int RIGHT_COL_W = MENU_INNER - MENU_COL_W - 1;
    for (int i = 0; i < rows; i++) {
        char lpad[64], rpad[64];
        snprintf(lpad, sizeof(lpad), "%-*.*s", MENU_COL_W, MENU_COL_W, left[i]);
        snprintf(rpad, sizeof(rpad), "%-*.*s", RIGHT_COL_W, RIGHT_COL_W, right[i]);
        printf("\033[%d;%dH" BGREEN "\u2551" BWHITE "%s" BGREEN "\u2502" BWHITE "%s" BGREEN "\u2551" RST,
               r + 3 + i, col, lpad, rpad);
    }

    // Bottom border
    printf("\033[%d;%dH" BGREEN "%s" RST, r + 3 + rows, col, bot.c_str());
}

static void printMainMenuBox() {
    int r = g_menuBoxRow.load();
    int ml = g_marginLeft.load();

    int boxW = MENU_INNER + 2;  // inner + 2 bordi
    int startCol = 1 + ml - 6;

    drawDualColBox(r, startCol, "MENU PRINCIPALE", MENU_LEFT, MENU_RIGHT, BOX_ROWS);

    fflush(stdout);
}

// Redraw MENU PRINCIPALE in red with strikethrough (F-keys disabled while STRUMENTI active)
static void drawMainMenuDisabled() {
    int r = g_menuBoxRow.load();
    int ml = g_marginLeft.load();
    int startCol = 1 + ml - 6;

    std::string top = makeHBorder("\u2554", "\u2557", MENU_INNER);
    std::string mid = makeHBorder("\u2560", "\u2563", MENU_INNER);
    std::string bot = makeHBorder("\u255a", "\u255d", MENU_INNER);

    // ANSI strikethrough = \033[9m
    #define STRIKE_RED "\033[1;9m\033[38;2;255;50;50m"

    printf("\033[%d;%dH" BRED "%s" RST, r, startCol, top.c_str());
    std::string titlePad = centerPad("MENU PRINCIPALE", MENU_INNER);
    printf("\033[%d;%dH" BRED "\u2551" STRIKE_RED "%s" RST BRED "\u2551" RST,
           r + 1, startCol, titlePad.c_str());
    printf("\033[%d;%dH" BRED "%s" RST, r + 2, startCol, mid.c_str());

    static const int RIGHT_COL_W = MENU_INNER - MENU_COL_W - 1;
    for (int i = 0; i < BOX_ROWS; i++) {
        char lpad[64], rpad[64];
        snprintf(lpad, sizeof(lpad), "%-*.*s", MENU_COL_W, MENU_COL_W, MENU_LEFT[i]);
        snprintf(rpad, sizeof(rpad), "%-*.*s", RIGHT_COL_W, RIGHT_COL_W, MENU_RIGHT[i]);
        printf("\033[%d;%dH" BRED "\u2551" STRIKE_RED "%s" RST BRED "\u2502" STRIKE_RED "%s" RST BRED "\u2551" RST,
               r + 3 + i, startCol, lpad, rpad);
    }
    printf("\033[%d;%dH" BRED "%s" RST, r + 3 + BOX_ROWS, startCol, bot.c_str());
    fflush(stdout);

    #undef STRIKE_RED
}

// Restore MENU PRINCIPALE to normal green
static void restoreMainMenu() {
    printMainMenuBox();
}

static void showToolsBox() {
    if (g_toolsVisible.load()) return;
    g_toolsVisible = true;

    int ml = g_marginLeft.load();
    int boxW = MENU_INNER + 2;
    int startCol = 1 + ml - 6;

    // STRUMENTI box starts right after MENU PRINCIPALE (9 rows tall)
    int toolsRow = g_menuBoxRow.load() + 9;
    g_toolsBoxRow = toolsRow;

    drawDualColBox(toolsRow, startCol, "STRUMENTI", TOOLS_LEFT, TOOLS_RIGHT, BOX_ROWS);

    // Menu principale → rosso barrato (F-keys non selezionabili)
    drawMainMenuDisabled();

    fflush(stdout);

    // Recalculate fixed rows: banner + gap + 2 boxes (9 + 9 = 18)
    int bannerEnd = g_menuBoxRow.load() - 2;  // menuBoxRow = bannerRows + 2
    g_fixedRows = bannerEnd + 1 + 9 + 9;      // gap + menu box + tools box

    setScrollRegion(g_fixedRows.load() + 1);
}

// ============================================================================
// VULNERABILITY PANEL — single column, full width (60 inner = 62 total)
// Height = 20 rows (top+title+sep+14 data+sep+detail+bottom)
// 3-column layout: col A=checks 1-14, col B=15-28, col C=29-42 (14 per column, no empty cells)
// ============================================================================
// VUCHECK panel: VI=71 inner cols (3-column: 23+│+23+│+23)
// Each cell: icon(1)+sp(1)+#NN_name14(18)+sp(1)+digit(1)+dot(1) = 23 terminal cols
// Total panel width: 73 (71 inner + 2 borders)
// Dot legend: RED=pending/disabled  WHITE=ran/not-found  GREEN=found!
static const struct { const char* name; bool impl; } VCHECKS[52] = {
    // #01-#28 (original checks)
    {"Phantom/NULL Sig (r=0 or s=0)",                  true },
    {"Deserialize Sig (DER invalid, s>=n)",             true },
    {"SIGHASH_SINGLE Bug (z=1 in old Bitcoin)",         true },
    {"Low S Malleability (s > n/2)",                    true },
    {"Weak R Detection (>16 leading zero bits)",        true },
    {"Nonce Reuse (same R in 2+ transactions)",         true },
    {"Android SecureRandom Bug (2013)",                 true },
    {"Z Duplicate Cross-Address",                       true },
    {"Range Nonce k=z (nonce=sighash)",                 true },
    {"k=d (nonce equals private key)",                  true },
    {"Range Nonce k=Zh128||dh128 (algebraic)",          true },
    {"k=d XOR z (XOR pattern GPU)",                     true },
    {"k=z+d mod n (additive pattern GPU)",              true },
    {"k=z*d mod n (multiplicative pattern GPU)",        true },
    {"BIP32 Parent Key Leak (xpub+child)",              true },
    {"Mini Private Key (Casascius format)",              true },
    {"Brainwallet SHA256 (privkey=sha256(pw))",         true },
    {"Brainwallet double SHA256",                       true },
    {"k Sequential (brute force k=1..2^20 GPU)",        true },
    {"WarpWallet (scrypt+PBKDF2 passphrase)",           true },
    {"k from Timestamp (PRNG Unix epoch GPU)",          true },
    {"Cross-Chain Ethereum (same privkey ETH)",         true },
    {"WEAK_R + Lattice Attack LLL",                     true },
    {"k from LCG (6 common LCG generators)",            true },
    {"Jacobian Coord Manipulation (k=1)",               true },
    {"k from Mersenne Twister MT19937",                 true },
    {"Partial Nonce + Lattice Attack BKZ",              true },
    {"WEAK_R + BSGS (nonce recovery k<2^36)",           true },
    // #29-#42 (new checks)
    {"k=-z mod n (nonce=negated sighash)",              true },
    {"k=-d mod n (nonce=negated privkey)",              true },
    {"r=s Detection (symmetric signature)",             true },
    {"k=r (nonce equals own R value)",                  true },
    {"s=r^-1 mod n (inverse signature)",                true },
    {"Brainwallet SHA1 (20-byte padded)",               true },
    {"Brainwallet MD5 (16-byte padded)",                true },
    {"Brainwallet HMAC-SHA256 (Bitcoin seed)",          true },
    {"Brainwallet Electrum v1 (sha256+sha256)",         true },
    {"k from XorShift32/64 PRNG",                       true },
    {"Private Key Small (d<2^20 brute force)",          true },
    {"Debian Weak Key (CVE-2008-0166)",                 true },
    {"Same k, Different SIGHASH Type",                  true },
    {"Schnorr/Taproot Nonce Reuse (P2TR)",              true },
    // #43-#52 (CryptoDeepTools parity)
    {"Padding Oracle (DER/CBC anomaly)",                true },
    {"Gauss-Jacobi (delta-nonce pair)",                 true },
    {"BTCRecover BIP39 (common seeds)",                 true },
    {"Pohlig-Hellman BSGS k<2^42",                      true },
    {"White-Box HNP (nonce bias stat)",                 true },
    {"Fault Injection (Rowhammer HD=1)",                true },
    {"Scalar Timing (ScalarVenom CVE)",                 true },
    {"Quantum Estimate (Shor/Grover)",                  true },
    {"Vector76 (RBF double-spend)",                     true },
    {"Dust Tracking (deanonymization)",                 true },
};

static void showVulnPanel(int boxRow, int boxCol, const VulnConfig& cfg) {
    const bool enabled[52] = {
        cfg.phantom_sig,        cfg.deserialize_sig,      cfg.sighash_single_bug,
        cfg.low_s,              cfg.weak_r,               cfg.nonce_reuse,
        cfg.android_securerandom, cfg.duplicate_z_cross,  cfg.range_nonce_kz,
        cfg.k_equals_d,         cfg.range_nonce_kzp,      cfg.k_xor_z,
        cfg.k_plus_d,           cfg.k_mul_d,              cfg.bip32_parent_leak,
        cfg.mini_private_key,   cfg.brainwallet_sha256,   cfg.brainwallet_sha256x2,
        // #19-#28
        cfg.k_sequential,       cfg.warpwallet,           cfg.k_timestamp,
        cfg.crosschain_eth,     cfg.weak_r_lattice,       cfg.k_from_lcg,
        cfg.jacobian_coord,     cfg.k_from_mt,            cfg.partial_nonce_lattice,
        cfg.weak_r_bsgs,
        // #29-#42
        cfg.k_equals_neg_z,     cfg.k_equals_neg_d,       cfg.r_equals_s,
        cfg.k_from_r,           cfg.s_equals_r_inv,       cfg.brainwallet_sha1,
        cfg.brainwallet_md5,    cfg.brainwallet_hmac,     cfg.brainwallet_electrum,
        cfg.k_from_xorshift,    cfg.privkey_small,        cfg.debian_weak_key,
        cfg.same_k_diff_hashtype, cfg.schnorr_nonce_reuse,
        // #43-#52
        cfg.padding_oracle,     cfg.gauss_jacobi,         cfg.btc_recover,
        cfg.pohlig_hellman,     cfg.whitebox,             cfg.fault_injection,
        cfg.scalar_timing,      cfg.quantum_estimate,     cfg.vector76,
        cfg.dust_tracking
    };

    static const int VI = 91;  // 4-col: 22+│+22+│+22+│+22 inner cols (~30% wider)
    std::string top = makeHBorder("\u2554", "\u2557", VI);
    std::string mid = makeHBorder("\u2560", "\u2563", VI);
    std::string bot = makeHBorder("\u255a", "\u255d", VI);

    printf("\033[%d;%dH" BGREEN "%s" RST, boxRow, boxCol, top.c_str());

    std::string titlePad = centerPad("VUCHECK  [52 checks]", VI);
    printf("\033[%d;%dH" BGREEN "\u2551" BWHITE "%s" BGREEN "\u2551" RST,
           boxRow + 1, boxCol, titlePad.c_str());

    printf("\033[%d;%dH" BGREEN "%s" RST, boxRow + 2, boxCol, mid.c_str());

    // 4-column layout: 13 rows; A=0..12, B=13..25, C=26..38, D=39..51 (52 checks, no empty slots)
    // Each cell: icon(1)+sp(1)+#NN(3)+sp(1)+name15(15)+dot(1) = 22 terminal cols
    // Row: ║(1)+A(22)+│(1)+B(22)+│(1)+C(22)+│(1)+D(22)+║(1) = 93 terminal cols
    for (int r = 0; r < 13; r++) {
        int ia = r, ib = r + 13, ic = r + 26, id = r + 39;

        auto cell_icon = [&](int i, const char** icon, const char** color, const char** dot) {
            if (!VCHECKS[i].impl) { *icon="●"; *color=BYELLOW; *dot=BYELLOW; }
            else if (!enabled[i]) { *icon="✗"; *color=BRED;    *dot=BRED;    }
            else                  { *icon="✓"; *color=BGREEN;  *dot=BRED;    }
        };

        const char *icon_a=" ", *color_a=RST, *dot_a=RST;
        const char *icon_b=" ", *color_b=RST, *dot_b=RST;
        const char *icon_c=" ", *color_c=RST, *dot_c=RST;
        const char *icon_d=" ", *color_d=RST, *dot_d=RST;
        cell_icon(ia, &icon_a, &color_a, &dot_a);
        cell_icon(ib, &icon_b, &color_b, &dot_b);
        cell_icon(ic, &icon_c, &color_c, &dot_c);
        cell_icon(id, &icon_d, &color_d, &dot_d);

        char nb_a[20], nb_b[20], nb_c[20], nb_d[20];
        snprintf(nb_a, sizeof(nb_a), "#%02d %-15.15s", ia+1, VCHECKS[ia].name);
        snprintf(nb_b, sizeof(nb_b), "#%02d %-15.15s", ib+1, VCHECKS[ib].name);
        snprintf(nb_c, sizeof(nb_c), "#%02d %-15.15s", ic+1, VCHECKS[ic].name);
        snprintf(nb_d, sizeof(nb_d), "#%02d %-15.15s", id+1, VCHECKS[id].name);

        printf("\033[%d;%dH"
               BGREEN "\u2551"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2551" RST,
               boxRow + 3 + r, boxCol,
               color_a, icon_a, nb_a, dot_a,
               color_b, icon_b, nb_b, dot_b,
               color_c, icon_c, nb_c, dot_c,
               color_d, icon_d, nb_d, dot_d);
    }

    // Separator + detail row + bottom border
    // Panel height: 1(top)+1(title)+1(sep)+13(data)+1(sep)+1(detail)+1(bottom) = 19 rows
    printf("\033[%d;%dH" BGREEN "%s" RST, boxRow + 16, boxCol, mid.c_str());
    std::string emptyDetail(VI, ' ');
    printf("\033[%d;%dH" BGREEN "\u2551" BRED "%s" BGREEN "\u2551" RST,
           boxRow + 17, boxCol, emptyDetail.c_str());
    printf("\033[%d;%dH" BGREEN "%s" RST, boxRow + 18, boxCol, bot.c_str());
    fflush(stdout);
}

static void clearVulnPanel(int boxRow, int boxCol) {
    for (int i = 0; i < 19; i++)
        printf("\033[%d;%dH%*s", boxRow + i, boxCol, 93, "");
    fflush(stdout);
}

// Update one panel cell after check completes.
// 4-col: A=0..12@boxCol+1, B=13..25@boxCol+24, C=26..38@boxCol+47, D=39..51@boxCol+70
// Dot colors: GREEN=found  WHITE=ran/not-found  RED=disabled  YELLOW=not-impl
static void updateVulnPanelRow(int boxRow, int boxCol, int idx,
                                bool impl, bool enabled, bool found) {
    if (idx < 0 || idx >= 52) return;
    const char* icon;
    const char* color;
    if (!impl)         { icon = "\xe2\x97\x8f"; color = BYELLOW; }
    else if (!enabled) { icon = "\xe2\x9c\x97"; color = BRED;    }
    else               { icon = "\xe2\x9c\x93"; color = BGREEN;  }
    char nb[20];
    snprintf(nb, sizeof(nb), "#%02d %-15.15s", idx+1, VCHECKS[idx].name);
    const char* dot_clr;
    if (found && impl && enabled) dot_clr = BGREEN;
    else if (!impl)               dot_clr = BYELLOW;
    else if (!enabled)            dot_clr = BRED;
    else                          dot_clr = BWHITE;

    if (idx < 13) {
        // Col A: ║ + cell(22) + │
        printf("\033[%d;%dH" BGREEN "\u2551"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502" RST,
               boxRow + 3 + idx, boxCol, color, icon, nb, dot_clr);
    } else if (idx < 26) {
        // Col B at boxCol+24: cell(22) + │
        printf("\033[%d;%dH"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502" RST,
               boxRow + 3 + (idx - 13), boxCol + 24, color, icon, nb, dot_clr);
    } else if (idx < 39) {
        // Col C at boxCol+47: cell(22) + │
        printf("\033[%d;%dH"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2502" RST,
               boxRow + 3 + (idx - 26), boxCol + 47, color, icon, nb, dot_clr);
    } else {
        // Col D at boxCol+70: cell(22) + ║
        printf("\033[%d;%dH"
               "%s%s %s%s\xe2\x97\x8f"
               BGREEN "\u2551" RST,
               boxRow + 3 + (idx - 39), boxCol + 70, color, icon, nb, dot_clr);
    }
    fflush(stdout);
}

// Update the detail row (bottom of panel) with the check currently running.
static void updateVulnDetailRow(int boxRow, int boxCol, int idx) {
    if (idx < 0 || idx >= 52) return;
    char detail[92]; detail[91] = 0;
    snprintf(detail, sizeof(detail), "[%02d/52] %-82.82s", idx + 1, VCHECKS[idx].name);
    printf("\033[%d;%dH" BGREEN "\u2551" BYELLOW "%s" BGREEN "\u2551" RST,
           boxRow + 17, boxCol, detail);
    fflush(stdout);
}

// Draw a panel cell with the dot BLINKING (check in progress).
// 4-col: A=0..12, B=13..25, C=26..38, D=39..51
static void blinkVulnPanelRow(int boxRow, int boxCol, int idx) {
    if (idx < 0 || idx >= 52) return;
    const char* icon  = VCHECKS[idx].impl ? "\xe2\x9c\x93" : "\xe2\x97\x8f";
    const char* color = VCHECKS[idx].impl ? BGREEN          : BYELLOW;
    char nb[20];
    snprintf(nb, sizeof(nb), "#%02d %-15.15s", idx+1, VCHECKS[idx].name);
    static const char* BLINK_DOT = "\033[1;5;38;2;255;50;50m\xe2\x97\x8f";
    if (idx < 13) {
        printf("\033[%d;%dH" BGREEN "\u2551"
               "%s%s %s%s"
               BGREEN "\u2502" RST,
               boxRow + 3 + idx, boxCol, color, icon, nb, BLINK_DOT);
    } else if (idx < 26) {
        printf("\033[%d;%dH"
               "%s%s %s%s"
               BGREEN "\u2502" RST,
               boxRow + 3 + (idx - 13), boxCol + 24, color, icon, nb, BLINK_DOT);
    } else if (idx < 39) {
        printf("\033[%d;%dH"
               "%s%s %s%s"
               BGREEN "\u2502" RST,
               boxRow + 3 + (idx - 26), boxCol + 47, color, icon, nb, BLINK_DOT);
    } else {
        printf("\033[%d;%dH"
               "%s%s %s%s"
               BGREEN "\u2551" RST,
               boxRow + 3 + (idx - 39), boxCol + 70, color, icon, nb, BLINK_DOT);
    }
    fflush(stdout);
}

static void printEmergencyMenuBox() {
    printMenuBox("EMERGENZA", EMERGENCY_LABELS, 5, BRED);
}

// ============================================================================
// Full redraw (on resize)
// ============================================================================
static void fullRedraw() {
    recalcMargin();
    printf("\033[r\033[H\033[48;2;0;0;0m\033[2J\033[3J\033[H");
    fflush(stdout);

    int bannerRows = printBanner();
    g_menuBoxRow = bannerRows + 2;  // 1 gap row after banner
    printMainMenuBox();

    int menuBoxHeight = 9;  // top(1) + title(1) + sep(1) + 5 rows + bottom(1)

    if (g_toolsVisible.load()) {
        // Redraw tools box too
        int ml = g_marginLeft.load();
        int boxW = MENU_INNER + 2;
        int startCol = 1 + ml - 6;
        int toolsRow = g_menuBoxRow.load() + 9;
        g_toolsBoxRow = toolsRow;
        drawDualColBox(toolsRow, startCol, "STRUMENTI", TOOLS_LEFT, TOOLS_RIGHT, BOX_ROWS);
        fflush(stdout);
        g_fixedRows = bannerRows + 1 + menuBoxHeight + menuBoxHeight;  // 2 boxes
    } else {
        g_fixedRows = bannerRows + 1 + menuBoxHeight;  // solo menu principale
    }

    setScrollRegion(g_fixedRows.load() + 1);
}

// ============================================================================
// Resize handler
// ============================================================================
static void winchHandler(int) {
    g_resizeFlag = true;
}

static void resizeWatcherLoop() {
    while (g_running) {
        if (g_resizeFlag.exchange(false)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            fullRedraw();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// ============================================================================
// Scroll area output (below fixed region)
// ============================================================================
static void scrollPrint(const char* color, const char* fmt, ...) {
    int firstRow = g_fixedRows.load() + 1;
    int ml = g_marginLeft.load();

    // Move to scroll area
    printf("\033[%d;%dH", firstRow, 1 + ml);

    // Print with color
    printf("%s", color);
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf(RST "\n");
    fflush(stdout);
}

// ============================================================================
// Emergency menu loop
// ============================================================================
static void emergencyMenuLoop() {
    printEmergencyMenuBox();
    enableRawMode();

    while (true) {
        int choice = readSilentChoice();
        if (choice == 0) break;   // F10: esci
        if (choice == 8) {        // F8: riavvia
            disableRawMode();
            resetScrollRegion();
            printf("\033[?25h");
            fflush(stdout);
            std::vector<char*> args;
            for (int i = 0; i < g_argc; i++) args.push_back(g_argv[i]);
            args.push_back(nullptr);
            execv(g_argv[0], args.data());
            break;
        }
    }
}

// Forward declarations
static void tui_show_data_columns();
static void tui_secret_to_public();
static void tui_ffounder_strumenti_loop();
static void tui_strumenti_loop();
static void tui_fingerprint_loop();

// ============================================================================
// Silent key reader for STRUMENTI sub-loop (letters A-J, ESC)
// Returns: 'a'-'j' for A-J, 27 for ESC, 0 for ignored
// ============================================================================
static int readToolsChoice() {
    struct termios cur, saved;
    tcgetattr(STDIN_FILENO, &saved);
    cur = saved;
    cur.c_lflag &= ~(ECHO | ICANON);
    cur.c_cc[VMIN] = 1;
    cur.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &cur);

    unsigned char ch;
    ssize_t n = read(STDIN_FILENO, &ch, 1);

    if (n != 1) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        return 0;
    }

    // Lettere A-J (maiuscole e minuscole)
    if ((ch >= 'a' && ch <= 'j') || (ch >= 'A' && ch <= 'J')) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        // Normalizza a minuscola
        return (ch >= 'A' && ch <= 'J') ? (ch - 'A' + 'a') : ch;
    }

    if (ch == 0x1B) {
        // ESC: drain escape sequence bytes
        cur.c_cc[VMIN] = 0;
        cur.c_cc[VTIME] = 2;  // 200ms timeout
        tcsetattr(STDIN_FILENO, TCSANOW, &cur);

        unsigned char next;
        n = read(STDIN_FILENO, &next, 1);
        if (n == 1) {
            // E' una sequenza escape (F-key ecc), drain e ignora
            unsigned char drain[64];
            while (read(STDIN_FILENO, drain, sizeof(drain)) > 0) {}
        }
        // ESC solitario o sequenza consumata
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        return 27; // ESC
    }

    // Multi-byte UTF-8: consuma e ignora
    { unsigned char drain[4]; ssize_t r;
      if ((ch & 0xE0) == 0xC0) { r = read(STDIN_FILENO, drain, 1); (void)r; }
      else if ((ch & 0xF0) == 0xE0) { r = read(STDIN_FILENO, drain, 2); (void)r; }
      else if ((ch & 0xF8) == 0xF0) { r = read(STDIN_FILENO, drain, 3); (void)r; }
    }

    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    return 0;
}

// ============================================================================
// LOADING ASCII art (same font style as GRAZIE/PRECISION)
// ============================================================================

static const char* LOADING_ART[] = {
    "\u2588\u2588\u2557      \u2588\u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2557\u2588\u2588\u2588\u2557   \u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557 ",
    "\u2588\u2588\u2551     \u2588\u2588\u2554\u2550\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d ",
    "\u2588\u2588\u2551     \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2551\u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2554\u2588\u2588\u2557 \u2588\u2588\u2551\u2588\u2588\u2551  \u2588\u2588\u2588\u2557",
    "\u2588\u2588\u2551     \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2551\u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551\u255a\u2588\u2588\u2557\u2588\u2588\u2551\u2588\u2588\u2551   \u2588\u2588\u2551",
    "\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551\u2588\u2588\u2551 \u255a\u2588\u2588\u2588\u2588\u2551\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d",
    "\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u255d\u255a\u2550\u255d  \u255a\u2550\u2550\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u255d "
};

// ============================================================================
// F1 - Inserimento Indirizzi
// ============================================================================

static void tui_insert_addresses() {
    int ml = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 2;

    // Reset scroll region per accesso completo al terminale
    resetScrollRegion();

    // Flush input stale PRIMA di mostrare il prompt
    tcflush(STDIN_FILENO, TCIFLUSH);

    // Configura terminale: non-canonico, NO echo (non scorre mai la pagina)
    struct termios saved_t, input_t;
    tcgetattr(STDIN_FILENO, &saved_t);
    input_t = saved_t;
    input_t.c_lflag &= ~ICANON;  // non-canonical: read() restituisce subito
    input_t.c_lflag &= ~ECHO;     // NO echo: non mostra testo (evita scroll)
    input_t.c_cc[VMIN] = 1;       // blocca per almeno 1 byte
    input_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    // Disabilita bracket paste mode (evita \e[200~ / \e[201~ nel paste)
    printf("\033[?2004l");

    // Pulisci area sotto il menu
    printf("\033[%d;1H\033[J", startRow);

    // Mostra prompt (centrato nella larghezza totale 174 + margine)
    {
        const char* line1 = "Incolla gli indirizzi:";
        const char* line2 = "In attesa di dati...";
        int totalW = 174;
        int pad1 = (totalW - (int)strlen(line1)) / 2;
        int pad2 = (totalW - (int)strlen(line2)) / 2;
        if (pad1 < 1) pad1 = 1;
        if (pad2 < 1) pad2 = 1;
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow, pad1 + ml, line1);
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow + 2, pad2 + ml, line2);
    }
    fflush(stdout);

    std::string all_input;
    char buf[4096];
    int line_count = 0;

    // Fase 1: Leggi primo blocco (blocca fino a paste/digitazione)
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n > 0) {
        all_input.append(buf, n);
        // Conta righe ricevute
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n') line_count++;
    }

    // Fase 2: Drain del buffer paste con timeout 500ms
    input_t.c_cc[VMIN] = 0;
    input_t.c_cc[VTIME] = 5;  // 500ms timeout
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    while (true) {
        n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) break;  // timeout = paste finito
        all_input.append(buf, n);
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n') line_count++;
    }

    // Rimuovi sequenze bracket paste se presenti (\e[200~ e \e[201~)
    {
        std::string clean;
        clean.reserve(all_input.size());
        size_t i = 0;
        while (i < all_input.size()) {
            if (i + 5 < all_input.size() && all_input[i] == '\033' && all_input[i+1] == '[') {
                if (all_input.substr(i, 6) == "\033[200~" || all_input.substr(i, 6) == "\033[201~") {
                    i += 6;
                    continue;
                }
            }
            clean += all_input[i];
            i++;
        }
        all_input = std::move(clean);
    }

    // Aggiorna contatore righe ricevute (centrato, niente scroll)
    {
        char cnt_buf[128];
        snprintf(cnt_buf, sizeof(cnt_buf), "Ricevuti %d indirizzi",
                 line_count > 0 ? line_count : 1);
        int totalW = 174;
        int pad_c = (totalW - (int)strlen(cnt_buf)) / 2;
        if (pad_c < 1) pad_c = 1;
        printf("\033[%d;1H\033[K", startRow + 2);
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow + 2, pad_c + ml, cnt_buf);
    }

    // Mostra prompt INVIO (centrato)
    {
        const char* inv_msg = ">> Premi INVIO per confermare...";
        int totalW = 174;
        int pad_i = (totalW - (int)strlen(inv_msg)) / 2;
        if (pad_i < 1) pad_i = 1;
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow + 4, pad_i + ml, inv_msg);
    }
    fflush(stdout);

    // Aspetta INVIO (bloccante)
    input_t.c_cc[VMIN] = 1;
    input_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    char ch;
    while (read(STDIN_FILENO, &ch, 1) == 1) {
        if (ch == '\n' || ch == '\r') break;
    }

    // Dopo INVIO: attendi 1 secondo, poi pulisci tutto
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // Ripristina terminale
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_t);
    enableRawMode();
    printf("\033[?25l");

    // Pulisci TUTTA l'area sotto il menu (rimuove indirizzi + prompt)
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);

    // Parsa righe dall'input accumulato
    std::vector<std::string> lines;
    std::istringstream iss(all_input);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }

    if (lines.empty()) {
        const char* nodata = "Nessun dato inserito.";
        int pad_nd = (174 - (int)strlen(nodata)) / 2;
        if (pad_nd < 1) pad_nd = 1;
        printf("\033[%d;1H\033[J", startRow);
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow, pad_nd + ml, nodata);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(2));
        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);
        setScrollRegion(g_fixedRows.load() + 1);
        return;
    }

    // Crea directory se non esiste e appendi a import.csv
    mkdir("RS1_FILE_ADDRESSES", 0777);
    FILE* fp = fopen("RS1_FILE_ADDRESSES/import.csv", "a");
    if (fp) {
        for (const auto& l : lines)
            fprintf(fp, "%s\n", l.c_str());
        fclose(fp);
    }

    // Animazione LOADING (verde lampeggiante, 9 secondi)
    // (area gia pulita sopra dopo il wait 1s)

    // Centra l'art (~55 chars) in 174
    std::string pad(59, ' ');
    int artRow = startRow + 1;

    auto t0 = std::chrono::steady_clock::now();
    bool visible = true;

    // Avvia sink input per consumare tasti durante animazione
    startInputSink();

    while (true) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        if (ms >= 5000) break;
        if (g_killSwitch) break;

        for (int i = 0; i < 6; i++) {
            if (visible) {
                printf("\033[%d;%dH" BGREEN "%s%s" RST, artRow + i, 1 + ml,
                       pad.c_str(), LOADING_ART[i]);
            } else {
                printf("\033[%d;1H\033[2K", artRow + i);
            }
        }
        fflush(stdout);
        visible = !visible;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    stopInputSink();

    // Pulisci e ripristina scroll region
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);
    setScrollRegion(g_fixedRows.load() + 1);

    // Messaggio conferma centrato sotto il menu (3 secondi)
    {
        char msg[256];
        snprintf(msg, sizeof(msg), "Caricati %zu indirizzi in RS1_FILE_ADDRESSES/import.csv", lines.size());
        int msgLen = (int)strlen(msg);
        int centerCol = (174 - msgLen) / 2 + 1;
        int msgRow = g_fixedRows.load() + 2;
        printf("\033[%d;%dH" BGREEN "%s" RST, msgRow, centerCol + ml, msg);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }

    // Pulisci e mostra colonne dati
    printf("\033[%d;1H\033[J", g_fixedRows.load() + 1);
    fflush(stdout);
    tui_show_data_columns();
}

// ============================================================================
// Display a due colonne: COMPLETE DESTINATION | ONLY ADDRESSES
// Cicla i dati letti da import.csv. Premi qualsiasi tasto per tornare al menu.
// ============================================================================

static const char* format_short_name(InputFormat fmt) {
    switch (fmt) {
        case FORMAT_HEX:                   return "HEX";
        case FORMAT_WIF:                   return "WIF";
        case FORMAT_MNEMONIC:              return "MNE";
        case FORMAT_PUBKEY_COMPRESSED:     return "PUBc";
        case FORMAT_PUBKEY_UNCOMPRESSED:   return "PUBu";
        case FORMAT_ADDRESS_P2PKH:         return "P2PKH";
        case FORMAT_ADDRESS_P2SH:          return "P2SH";
        case FORMAT_ADDRESS_BECH32:        return "BC1";
        default:                           return "?";
    }
}

static void tui_show_data_columns() {
    // Leggi e classifica i dati da import.csv
    std::vector<std::string> raw_inputs = read_keys_from_file("RS1_FILE_ADDRESSES/import.csv");

    // Carica indirizzi gia' presenti nei file XLS per filtrare duplicati
    std::set<std::string> existing_addrs;
    {
        auto xls1 = read_xls_file("RS1_FILE_ADDRESSES/complete_destination.xls");
        for (const auto& a : xls1) {
            if (!a.addr_compressed.empty())   existing_addrs.insert(a.addr_compressed);
            if (!a.addr_uncompressed.empty()) existing_addrs.insert(a.addr_uncompressed);
            if (!a.privkey_hex.empty())        existing_addrs.insert(a.privkey_hex);
            if (!a.pub_compressed.empty())     existing_addrs.insert(a.pub_compressed);
            if (!a.pub_uncompressed.empty())   existing_addrs.insert(a.pub_uncompressed);
            if (!a.wif.empty())                existing_addrs.insert(a.wif);
        }
        auto xls2 = read_xls_file("RS1_FILE_ADDRESSES/only_addresses.xls");
        for (const auto& a : xls2) {
            if (!a.addr_compressed.empty())   existing_addrs.insert(a.addr_compressed);
            if (!a.addr_uncompressed.empty()) existing_addrs.insert(a.addr_uncompressed);
            if (!a.pub_compressed.empty())     existing_addrs.insert(a.pub_compressed);
            if (!a.pub_uncompressed.empty())   existing_addrs.insert(a.pub_uncompressed);
        }
    }

    int count_dedup = 0;
    std::vector<ParsedInput> privkeys;   // -> complete_destination
    std::vector<ParsedInput> others;     // -> only_addresses

    for (const auto& raw : raw_inputs) {
        // 1. Check raw match (stesso testo gia' in XLS o batch precedente)
        if (existing_addrs.count(raw) > 0) {
            count_dedup++;
            continue;
        }

        ParsedInput pi;
        if (!parse_input(raw, pi)) continue;

        // 2. Check normalizzato per dedup cross-formato
        bool is_dup = false;
        std::string normalized;
        if (is_private_key_format(pi.format)) {
            // Privkey: decodifica WIF/hex → hex padded 64 char lowercase
            ParsedKey pkey;
            if (parse_private_key(raw, pkey)) {
                normalized = uint256_to_hex_padded(pkey.privkey);
                if (existing_addrs.count(normalized) > 0) is_dup = true;
            }
        } else {
            // Address/pubkey: normalizza a lowercase
            normalized = raw;
            std::transform(normalized.begin(), normalized.end(),
                           normalized.begin(), ::tolower);
            if (normalized != raw && existing_addrs.count(normalized) > 0)
                is_dup = true;
        }

        if (is_dup) {
            count_dedup++;
            continue;
        }

        // 3. Aggiungi al set per dedup intra-batch
        existing_addrs.insert(raw);
        if (!normalized.empty()) existing_addrs.insert(normalized);

        if (is_private_key_format(pi.format))
            privkeys.push_back(pi);
        else
            others.push_back(pi);
    }

    int ml = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 2;
    int halfW = 85;  // 174 / 2 = 87, meno bordo = 85
    int sepCol = 1 + ml + halfW;  // colonna del separatore verticale
    int rightCol = sepCol + 1;    // colonna destra parte dopo il separatore

    // --- Helper: centra una stringa in una larghezza data ---
    auto center_str = [](const std::string& s, int width) -> std::string {
        int len = (int)s.size();
        if (len >= width) return s.substr(0, width);
        int pad_left = (width - len) / 2;
        int pad_right = width - len - pad_left;
        return std::string(pad_left, ' ') + s + std::string(pad_right, ' ');
    };

    // Intestazioni colonne (centrate)
    std::string hdr_left = center_str("COMPLETE DESTINATION", halfW);
    std::string hdr_right = center_str("ONLY ADDRESSES", halfW);
    printf("\033[%d;%dH" BYELLOW "%s" RST BWHITE "\u2502" RST BYELLOW "%s" RST,
           startRow, 1 + ml, hdr_left.c_str(), hdr_right.c_str());

    // Linea separatrice orizzontale
    printf("\033[%d;%dH", startRow + 1, 1 + ml);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);
    printf(BWHITE "\u253c" RST);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);

    // Counter (centrati)
    {
        char cbuf[128];
        snprintf(cbuf, sizeof(cbuf), "Chiavi private: %zu", privkeys.size());
        std::string cl = center_str(cbuf, halfW);
        snprintf(cbuf, sizeof(cbuf), "Indirizzi/PubKey: %zu", others.size());
        std::string cr = center_str(cbuf, halfW);
        printf("\033[%d;%dH" WHITE "%s" RST BWHITE "\u2502" RST WHITE "%s" RST,
               startRow + 2, 1 + ml, cl.c_str(), cr.c_str());
    }

    // Linea separatrice sotto contatori
    printf("\033[%d;%dH", startRow + 3, 1 + ml);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);
    printf(BWHITE "\u253c" RST);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);

    int dataStartRow = startRow + 4;
    int maxVisible = 20;  // mostra 20 righe alla volta

    // Disegna separatori verticali per tutta l'area dati
    for (int r = 0; r < maxVisible; r++) {
        printf("\033[%d;%dH" BWHITE "\u2502" RST, dataStartRow + r, sepCol);
    }
    fflush(stdout);

    // Imposta terminale per lettura non-bloccante
    struct termios saved_t, nb_t;
    tcgetattr(STDIN_FILENO, &saved_t);
    nb_t = saved_t;
    nb_t.c_lflag &= ~(ECHO | ICANON);
    nb_t.c_cc[VMIN] = 0;
    nb_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
    tcflush(STDIN_FILENO, TCIFLUSH);

    // Helper: disegna una entry centrata in una colonna
    auto draw_entry = [&](int row, int col, int colW, int idx, int total,
                          const ParsedInput& pi) {
        char prefix[64];
        snprintf(prefix, sizeof(prefix), "[%d/%d] (%s)",
                 idx + 1, total, format_short_name(pi.format));
        std::string display = pi.original;
        int prefix_len = (int)strlen(prefix);
        int data_max = colW - prefix_len - 3;
        if ((int)display.size() > data_max && data_max > 3)
            display = display.substr(0, data_max - 3) + "...";

        std::string full_line = std::string(prefix) + " " + display;
        int pad_left = ((int)colW - (int)full_line.size()) / 2;
        if (pad_left < 1) pad_left = 1;
        printf("\033[%d;%dH" BGREEN "%s" RST " " WHITE "%s" RST,
               row, col + pad_left, prefix, display.c_str());
    };

    // Helper: pulisci una riga in una colonna (senza toccare il separatore)
    auto clear_col_row = [&](int row, int col, int colW) {
        printf("\033[%d;%dH%-*s", row, col, colW, "");
    };

    // Unisci entrambe le liste per lo scorrimento unificato
    // Indice globale: ogni step avanza di 1 su entrambe le colonne indipendentemente
    int left_total = (int)privkeys.size();
    int right_total = (int)others.size();
    int max_total = std::max(left_total, right_total);
    if (max_total == 0) max_total = 1;

    // ESC/ENTER labels a destra del MENU PRINCIPALE
    {
        int boxW = MENU_INNER + 2;
        int boxEndCol = 1 + ml + boxW - 6;
        int labelCol = boxEndCol + 3;
        int mbr = g_menuBoxRow.load();
        printf("\033[%d;%dH" BRED "ESC" RST "   " WHITE "= ABORT WORK" RST,
               mbr + 3, labelCol);
        printf("\033[%d;%dH" BYELLOW "ENTER" RST " " WHITE "= SAVE AND EXIT" RST,
               mbr + 5, labelCol);
    }
    fflush(stdout);

    // --- Colonna sinistra: disegna subito (statica, no scroll se vuota) ---
    if (left_total > 0) {
        int show = std::min(left_total, maxVisible);
        for (int r = 0; r < show; r++) {
            draw_entry(dataStartRow + r, 1 + ml, halfW,
                       r, left_total, privkeys[r]);
        }
    } else {
        std::string msg = center_str("(nessuna chiave privata)", halfW);
        printf("\033[%d;%dH" WHITE "%s" RST, dataStartRow, 1 + ml, msg.c_str());
    }
    // Ridisegna separatori verticali
    for (int r = 0; r < maxVisible; r++) {
        printf("\033[%d;%dH" BWHITE "\u2502" RST, dataStartRow + r, sepCol);
    }
    fflush(stdout);

    // --- Colonna destra: scorrimento 200ms, 1 alla volta, fino a 20 poi scrolla ---
    int right_cursor = 0;
    int right_vis_start = 0;
    // Tiene traccia della pagina sinistra se >20
    int left_page = 0;
    bool left_needs_scroll = (left_total > maxVisible);

    // exitMode: 0=completamento naturale, 1=ESC(abort), 2=ENTER(save&exit)
    int exitMode = 0;
    bool keepCycling = true;
    while (keepCycling && !g_killSwitch) {
        // Condizione completamento: mostra al massimo 2 pagine poi procede
        int maxCycle = std::min(max_total, maxVisible * 2);
        if (right_cursor >= maxCycle) {
            exitMode = 0;
            keepCycling = false;
            break;
        }

        // --- Colonna destra ---
        if (right_total > 0) {
            int ri = right_cursor % right_total;
            int vis_row = right_cursor - right_vis_start;

            if (vis_row >= maxVisible) {
                right_vis_start = right_cursor - maxVisible + 1;
                for (int r = 0; r < maxVisible; r++) {
                    printf("\033[%d;%dH\033[K", dataStartRow + r, rightCol);
                    int idx = (right_vis_start + r) % right_total;
                    draw_entry(dataStartRow + r, rightCol, halfW,
                               idx, right_total, others[idx]);
                }

                // Se anche la sinistra ha >20 entries, scrolla insieme
                if (left_needs_scroll) {
                    left_page++;
                    int l_start = (left_page * maxVisible) % left_total;
                    int show = std::min(maxVisible, left_total);
                    for (int r = 0; r < maxVisible; r++) {
                        clear_col_row(dataStartRow + r, 1 + ml, halfW);
                        if (r < show) {
                            int idx = (l_start + r) % left_total;
                            draw_entry(dataStartRow + r, 1 + ml, halfW,
                                       idx, left_total, privkeys[idx]);
                        }
                    }
                }
            } else {
                // Aggiungi nuova riga
                draw_entry(dataStartRow + vis_row, rightCol, halfW,
                           ri, right_total, others[ri]);
            }
        }

        // Ridisegna separatori verticali
        for (int r = 0; r < maxVisible; r++) {
            printf("\033[%d;%dH" BWHITE "\u2502" RST, dataStartRow + r, sepCol);
        }

        fflush(stdout);

        // Attendi 5ms, controlla tasti (solo ESC e ENTER)
        for (int w = 0; w < 1 && keepCycling; w++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            unsigned char ch;
            if (read(STDIN_FILENO, &ch, 1) == 1) {
                if (ch == 0x1B) {
                    // ESC: drain remaining escape sequence bytes
                    unsigned char drain[32];
                    nb_t.c_cc[VTIME] = 1;
                    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
                    while (read(STDIN_FILENO, drain, sizeof(drain)) > 0) {}
                    nb_t.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
                    exitMode = 1;
                    keepCycling = false;
                } else if (ch == '\n' || ch == '\r') {
                    exitMode = 2;
                    keepCycling = false;
                }
                // altri tasti: ignorare, lo scroll continua
            }
        }

        right_cursor++;
    }

    // Ripristina terminale
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_t);

    // Gestione post-loop in base a exitMode
    if ((exitMode == 0 || exitMode == 2) && !g_killSwitch) {
        // Attendi 1 secondo con le colonne ancora visibili
        std::this_thread::sleep_for(std::chrono::seconds(1));

        // Pulisci area colonne
        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);

        // Riepilogo: i duplicati sono gia' stati filtrati a inizio funzione
        ensure_data_dir();

        int count_complete = (int)privkeys.size();
        int count_only     = (int)others.size();

        // --- Mostra subito la pagina riepilogo con LOADING!!! ---
        int totalW = 174;
        int msgRow = startRow;

        // Riga 1: "XXXX indirizzi correttamente caricati"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d indirizzi correttamente caricati",
                     count_complete + count_only);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BGREEN "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;

        // Riga 2: "XXXX complete destination"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d complete destination", count_complete);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BWHITE "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;

        // Riga 3: "XXX only addresses"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d only addresses", count_only);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BWHITE "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;

        // Riga 4: "XXX cancel while duplicated"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d cancel while duplicated", count_dedup);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BYELLOW "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 3;

        // ASCII art "LOADING!!!" (lampeggiante)
        const char* LOADING_ART_F1[] = {
            "██╗      ██████╗  █████╗ ██████╗ ██╗███╗   ██╗ ██████╗ ██╗██╗██╗",
            "██║     ██╔═══██╗██╔══██╗██╔══██╗██║████╗  ██║██╔════╝ ██║██║██║",
            "██║     ██║   ██║███████║██║  ██║██║██╔██╗ ██║██║  ███╗██║██║██║",
            "██║     ██║   ██║██╔══██║██║  ██║██║██║╚██╗██║██║   ██║╚═╝╚═╝╚═╝",
            "███████╗╚██████╔╝██║  ██║██████╔╝██║██║ ╚████║╚██████╔╝██╗██╗██╗",
            "╚══════╝ ╚═════╝ ╚═╝  ╚═╝╚═════╝ ╚═╝╚═╝  ╚═══╝ ╚═════╝ ╚═╝╚═╝╚═╝"
        };
        int artRow = msgRow;
        std::string artPad(50, ' ');

        // Disegna LOADING!!! (lampeggiante con \033[5m)
        for (int i = 0; i < 6; i++) {
            printf("\033[%d;%dH\033[5m" BYELLOW "%s%s" RST, artRow + i, 1 + ml,
                   artPad.c_str(), LOADING_ART_F1[i]);
        }
        // Riga progresso sotto LOADING!!!
        int progressRow = artRow + 8;
        fflush(stdout);

        // --- Ora processa mentre LOADING!!! lampeggia ---
        // Lambda per aggiornare riga progresso centrata
        auto showProgress = [&](const char* msg) {
            int ppad = (totalW - (int)strlen(msg)) / 2;
            if (ppad < 1) ppad = 1;
            printf("\033[%d;1H\033[K", progressRow);
            printf("\033[%d;%dH" BWHITE "%s" RST, progressRow, ppad + ml, msg);
            fflush(stdout);
        };

        // Salva chiavi private -> GPU derivation + blockchain -> complete_destination.xls
        if (!privkeys.empty()) {
            showProgress("GPU derivation...");

            std::vector<ParsedKey> valid_keys;
            for (const auto& pk : privkeys) {
                ParsedKey pkey;
                if (parse_private_key(pk.original, pkey))
                    valid_keys.push_back(pkey);
            }

            if (!valid_keys.empty()) {
                std::vector<AddressSet> all_addrs;
                bool gpu_ok = gpu_process_privkeys(valid_keys, all_addrs);

                if (gpu_ok && !all_addrs.empty()) {
                    blockchain_init();
                    std::vector<std::string> query_addrs(all_addrs.size());
                    for (size_t i = 0; i < all_addrs.size(); i++)
                        query_addrs[i] = all_addrs[i].addr_compressed;

                    std::vector<BlockchainInfo> bci_results;
                    query_multiaddr_batch(query_addrs, bci_results, 100, 20,
                        [&](int done, int tot) {
                            char pbuf[128];
                            snprintf(pbuf, sizeof(pbuf),
                                     "Blockchain query (complete): %d/%d", done, tot);
                            showProgress(pbuf);
                        });

                    for (size_t i = 0; i < all_addrs.size(); i++) {
                        if (i < bci_results.size() && bci_results[i].success) {
                            all_addrs[i].total_fund    = satoshi_to_btc(bci_results[i].total_fund);
                            all_addrs[i].total_send    = satoshi_to_btc(bci_results[i].total_send);
                            all_addrs[i].total_receive = satoshi_to_btc(bci_results[i].total_receive);
                            all_addrs[i].date_last_tx  = bci_results[i].date_last_tx;
                            all_addrs[i].date_first_tx = bci_results[i].date_first_tx;
                        }
                    }
                    blockchain_cleanup();

                    showProgress("Scrittura complete_destination.xls...");
                    bool had_existing = false;
                    FILE* fp_c = open_xls_append("RS1_FILE_ADDRESSES/complete_destination.xls",
                                                  "Complete Destination", had_existing);
                    if (fp_c) {
                        if (had_existing) write_session_separator_row(fp_c);
                        for (const auto& a : all_addrs)
                            write_xls_data_row(fp_c, a);
                        fprintf(fp_c, "%s", XLS_FOOTER);
                        fclose(fp_c);
                    }

                    count_complete = (int)all_addrs.size();
                }
            }
        }

        // Salva indirizzi/pubkey -> blockchain query -> only_addresses.xls
        if (!others.empty()) {
            std::vector<AddressSet> other_addrs(others.size());
            std::vector<std::string> query_addrs(others.size());
            for (size_t i = 0; i < others.size(); i++) {
                other_addrs[i] = generate_partial_addresses(others[i]);
                query_addrs[i] = get_queryable_address(other_addrs[i], others[i]);
            }

            blockchain_init();
            std::vector<BlockchainInfo> bci_results;
            query_multiaddr_batch(query_addrs, bci_results, 100, 20,
                [&](int done, int tot) {
                    char pbuf[128];
                    snprintf(pbuf, sizeof(pbuf),
                             "Blockchain query (only): %d/%d", done, tot);
                    showProgress(pbuf);
                });

            for (size_t i = 0; i < others.size(); i++) {
                if (i < bci_results.size() && bci_results[i].success) {
                    other_addrs[i].total_fund    = satoshi_to_btc(bci_results[i].total_fund);
                    other_addrs[i].total_send    = satoshi_to_btc(bci_results[i].total_send);
                    other_addrs[i].total_receive = satoshi_to_btc(bci_results[i].total_receive);
                    other_addrs[i].date_last_tx  = bci_results[i].date_last_tx;
                    other_addrs[i].date_first_tx = bci_results[i].date_first_tx;
                }
            }
            blockchain_cleanup();

            showProgress("Scrittura only_addresses.xls...");
            bool had_existing = false;
            FILE* fp_o = open_xls_append("RS1_FILE_ADDRESSES/only_addresses.xls",
                                          "Only Addresses", had_existing);
            if (fp_o) {
                if (had_existing) write_session_separator_row(fp_o);
                for (const auto& a : other_addrs)
                    write_xls_data_row(fp_o, a);
                fprintf(fp_o, "%s", XLS_FOOTER);
                fclose(fp_o);
            }
        }

        // Trace log
        showProgress("Pulizia import.csv...");
        {
            std::string ts = get_log_timestamp();
            if (count_complete > 0)
                write_trace(ts + " >>> F1: aggiunti n." + std::to_string(count_complete)
                            + " indirizzi nel file complete_destination.xls");
            if (count_only > 0)
                write_trace(ts + " >>> F1: aggiunti n." + std::to_string(count_only)
                            + " indirizzi nel file only_addresses.xls");
            if (count_dedup > 0)
                write_trace(ts + " >>> F1: scartati n." + std::to_string(count_dedup)
                            + " indirizzi duplicati");
        }

        // Rimuovi righe processate da import.csv
        std::set<std::string> processed_set(raw_inputs.begin(), raw_inputs.end());
        std::vector<std::string> all_lines;
        {
            std::ifstream ifs("RS1_FILE_ADDRESSES/import.csv");
            std::string ln;
            while (std::getline(ifs, ln)) {
                while (!ln.empty() && ln.back() == '\r') ln.pop_back();
                if (!ln.empty()) all_lines.push_back(ln);
            }
        }
        FILE* fp = fopen("RS1_FILE_ADDRESSES/import.csv", "w");
        if (fp) {
            for (const auto& ln : all_lines) {
                if (processed_set.find(ln) == processed_set.end())
                    fprintf(fp, "%s\n", ln.c_str());
            }
            fclose(fp);
        }

        // Pulisci riga progresso
        printf("\033[%d;1H\033[K", progressRow);

        // --- Processing finito: aggiorna conteggi e sostituisci LOADING con COMPLETE ---
        // Aggiorna conteggi sulla pagina
        msgRow = startRow;
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d indirizzi correttamente caricati",
                     count_complete + count_only);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;1H\033[K", msgRow);
            printf("\033[%d;%dH" BGREEN "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d complete destination", count_complete);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;1H\033[K", msgRow);
            printf("\033[%d;%dH" BWHITE "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d only addresses", count_only);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;1H\033[K", msgRow);
            printf("\033[%d;%dH" BWHITE "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 2;
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d cancel while duplicated", count_dedup);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;1H\033[K", msgRow);
            printf("\033[%d;%dH" BYELLOW "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 3;

        // Sostituisci LOADING!!! con COMPLETE!!!
        const char* COMPLETE_ART[] = {
            " ██████╗ ██████╗ ███╗   ███╗██████╗ ██╗     ███████╗████████╗███████╗██╗██╗██╗",
            "██╔════╝██╔═══██╗████╗ ████║██╔══██╗██║     ██╔════╝╚══██╔══╝██╔════╝██║██║██║",
            "██║     ██║   ██║██╔████╔██║██████╔╝██║     █████╗     ██║   █████╗  ██║██║██║",
            "██║     ██║   ██║██║╚██╔╝██║██╔═══╝ ██║     ██╔══╝     ██║   ██╔══╝  ╚═╝╚═╝╚═╝",
            "╚██████╗╚██████╔╝██║ ╚═╝ ██║██║     ███████╗███████╗   ██║   ███████╗██╗██╗██╗",
            " ╚═════╝ ╚═════╝ ╚═╝     ╚═╝╚═╝     ╚══════╝╚══════╝   ╚═╝   ╚══════╝╚═╝╚═╝╚═╝"
        };

        for (int i = 0; i < 6; i++) {
            printf("\033[%d;1H\033[K", artRow + i);
            printf("\033[%d;%dH" BGREEN "%s%s" RST, artRow + i, 1 + ml,
                   artPad.c_str(), COMPLETE_ART[i]);
        }
        msgRow = artRow + 8;

        // "PRESS ENTER" centrato
        {
            const char* press = "PRESS ENTER";
            int pad = (totalW - (int)strlen(press)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BYELLOW "%s" RST, msgRow, pad + ml, press);
        }
        fflush(stdout);

        // Aspetta ENTER → riavvia programma (come F8)
        enableRawMode();
        while (!g_killSwitch) {
            unsigned char kch;
            if (read(STDIN_FILENO, &kch, 1) == 1) {
                if (kch == '\n' || kch == '\r') break;
            }
        }

        // Riavvia programma
        disableRawMode();
        resetScrollRegion();
        printf("\033[?25h");
        fflush(stdout);
        g_running = false;
        std::vector<char*> restart_args;
        for (int i = 0; i < g_argc; i++) restart_args.push_back(g_argv[i]);
        restart_args.push_back(nullptr);
        execv(g_argv[0], restart_args.data());
        return;  // se execv fallisce
    }
    // exitMode == 1 (ESC/abort): non tocca import.csv

    // Pulisci area
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);
}

// ============================================================================
// F2 - Secret to Public (GPU derivation + blockchain query)
// ============================================================================

static void f2_debug(const char* fmt, ...) {
    FILE* dbg = fopen("RS2_FILE_CASUAL/f2_debug.log", "a");
    if (!dbg) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(dbg, fmt, ap);
    va_end(ap);
    fprintf(dbg, "\n");
    fclose(dbg);
}

static void tui_secret_to_public() {
    f2_debug("=== F2 START ===");
    int ml = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 2;

    // Reset scroll region per accesso completo
    resetScrollRegion();

    // Flush input stale PRIMA di mostrare il prompt
    tcflush(STDIN_FILENO, TCIFLUSH);

    // Configura terminale: non-canonico, NO echo
    struct termios saved_t, input_t;
    tcgetattr(STDIN_FILENO, &saved_t);
    input_t = saved_t;
    input_t.c_lflag &= ~ICANON;
    input_t.c_lflag &= ~ECHO;
    input_t.c_cc[VMIN] = 1;
    input_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    // Disabilita bracket paste mode (evita \e[200~ / \e[201~ nel paste)
    printf("\033[?2004l");

    // Pulisci area sotto il menu
    printf("\033[%d;1H\033[J", startRow);

    // Mostra prompt centrato
    {
        const char* line1 = "Incolla le chiavi private (hex, WIF o mnemonic):";
        const char* line2 = "In attesa di dati...";
        int totalW = 174;
        int pad1 = (totalW - (int)strlen(line1)) / 2;
        int pad2 = (totalW - (int)strlen(line2)) / 2;
        if (pad1 < 1) pad1 = 1;
        if (pad2 < 1) pad2 = 1;
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow, ml + pad1, line1);
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow + 2, ml + pad2, line2);
    }
    fflush(stdout);
    f2_debug("prompt mostrato, attendo paste...");

    std::string all_input;
    char buf[4096];
    int line_count = 0;

    // Fase 1: Leggi primo blocco (bloccante)
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    f2_debug("read1: n=%zd", n);
    if (n > 0) {
        all_input.append(buf, n);
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n') line_count++;
        // Log primi 200 byte
        std::string preview(buf, std::min(n, (ssize_t)200));
        for (auto& c : preview) if (c < 32 && c != '\n') c = '?';
        f2_debug("read1 preview: [%s]", preview.c_str());
    }

    // Fase 2: Drain buffer paste (500ms timeout per paste grandi)
    input_t.c_cc[VMIN] = 0;
    input_t.c_cc[VTIME] = 5;
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    while (true) {
        n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) break;
        all_input.append(buf, n);
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] == '\n') line_count++;
    }
    f2_debug("drain completo: all_input.size()=%zu, line_count=%d", all_input.size(), line_count);

    // Rimuovi sequenze bracket paste se presenti (\e[200~ e \e[201~)
    {
        std::string clean;
        clean.reserve(all_input.size());
        size_t i = 0;
        while (i < all_input.size()) {
            if (i + 5 < all_input.size() && all_input[i] == '\033' && all_input[i+1] == '[') {
                if (all_input.substr(i, 6) == "\033[200~" || all_input.substr(i, 6) == "\033[201~") {
                    i += 6;
                    continue;
                }
            }
            clean += all_input[i];
            i++;
        }
        if (clean.size() != all_input.size())
            f2_debug("bracket paste rimosso: %zu -> %zu bytes", all_input.size(), clean.size());
        all_input = std::move(clean);
    }

    // Aggiorna contatore centrato
    {
        char cnt_buf[128];
        snprintf(cnt_buf, sizeof(cnt_buf), "Ricevute %d righe",
                 line_count > 0 ? line_count : 1);
        int totalW = 174;
        int pad_c = (totalW - (int)strlen(cnt_buf)) / 2;
        if (pad_c < 1) pad_c = 1;
        printf("\033[%d;1H\033[K", startRow + 2);
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow + 2, ml + pad_c, cnt_buf);
    }

    // Prompt INVIO centrato
    {
        const char* inv_msg = ">> Premi INVIO per confermare...";
        int totalW = 174;
        int pad_i = (totalW - (int)strlen(inv_msg)) / 2;
        if (pad_i < 1) pad_i = 1;
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow + 4, ml + pad_i, inv_msg);
    }
    fflush(stdout);

    // Aspetta INVIO
    input_t.c_cc[VMIN] = 1;
    input_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &input_t);

    f2_debug("attendo INVIO...");
    char ch;
    while (read(STDIN_FILENO, &ch, 1) == 1) {
        if (ch == '\n' || ch == '\r') break;
    }
    f2_debug("INVIO ricevuto");

    // Wait 1s, poi pulisci
    std::this_thread::sleep_for(std::chrono::seconds(1));

    tcsetattr(STDIN_FILENO, TCSANOW, &saved_t);
    enableRawMode();
    printf("\033[?25l");

    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);

    // Parsa righe
    std::vector<std::string> lines;
    std::istringstream iss(all_input);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }

    f2_debug("parse righe: lines=%zu", lines.size());
    if (!lines.empty()) {
        f2_debug("prima: [%.80s]", lines[0].c_str());
        if (lines.size() > 1) f2_debug("ultima: [%.80s]", lines.back().c_str());
    }

    if (lines.empty()) {
        f2_debug("ERRORE: nessuna riga valida, return");
        const char* nodata = "Nessun dato inserito.";
        int pad_nd = (174 - (int)strlen(nodata)) / 2;
        if (pad_nd < 1) pad_nd = 1;
        printf("\033[%d;%dH" BYELLOW "%s" RST, startRow, pad_nd + ml, nodata);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(2));
        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);
        setScrollRegion(g_fixedRows.load() + 1);
        return;
    }

    // Parse: filtra solo chiavi private valide (con estrazione primo campo CSV)
    mkdir("RS2_FILE_CASUAL", 0777);
    std::vector<ParsedKey> valid_keys;
    int parse_fail = 0;
    for (const auto& l : lines) {
        // Estrai primo campo prima della virgola (supporto CSV)
        std::string field = l;
        size_t comma = field.find(',');
        if (comma != std::string::npos)
            field = field.substr(0, comma);

        ParsedKey pk;
        if (parse_private_key(field, pk))
            valid_keys.push_back(pk);
        else
            parse_fail++;
    }
    f2_debug("parse_private_key: valid=%zu, failed=%d", valid_keys.size(), parse_fail);
    if (parse_fail > 0 && !lines.empty()) {
        // Log prima riga che fallisce
        for (const auto& l : lines) {
            std::string field = l;
            size_t comma = field.find(',');
            if (comma != std::string::npos) field = field.substr(0, comma);
            ParsedKey pk;
            if (!parse_private_key(field, pk)) {
                f2_debug("prima riga fallita: [%.80s] len=%zu", field.c_str(), field.size());
                break;
            }
        }
    }

    // Salva SOLO chiavi valide in RS2_FILE_CASUAL/private.csv
    if (!valid_keys.empty()) {
        FILE* fp_priv = fopen("RS2_FILE_CASUAL/private.csv", "a");
        if (fp_priv) {
            for (const auto& pk : valid_keys)
                fprintf(fp_priv, "%s\n", pk.original.c_str());
            fclose(fp_priv);
        }
    }

    if (valid_keys.empty()) {
        f2_debug("ERRORE: nessuna chiave valida, return");
        printf("\033[%d;1H\033[J", startRow);
        {
            char msg_buf[256];
            snprintf(msg_buf, sizeof(msg_buf),
                     "Nessuna chiave privata valida trovata (%zu righe ricevute).",
                     lines.size());
            const char* msg = msg_buf;
            int totalW = 174;
            int pad_m = (totalW - (int)strlen(msg)) / 2;
            if (pad_m < 1) pad_m = 1;
            printf("\033[%d;%dH" BRED "%s" RST, startRow, ml + pad_m, msg);
        }
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(3));
        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);
        setScrollRegion(g_fixedRows.load() + 1);
        return;
    }

    // Mostra quante chiavi valide trovate su quante righe
    {
        char info_buf[256];
        snprintf(info_buf, sizeof(info_buf),
                 "Trovate %zu chiavi valide su %zu righe. Elaborazione...",
                 valid_keys.size(), lines.size());
        int totalW = 174;
        int pad_i = (totalW - (int)strlen(info_buf)) / 2;
        if (pad_i < 1) pad_i = 1;
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow, ml + pad_i, info_buf);
        fflush(stdout);
    }

    // LOADING lampeggiante + GPU + Blockchain in background
    std::string loadPad(59, ' ');
    int artRow = startRow + 1;
    int progressRow = artRow + 7;  // riga sotto LOADING art per il progresso

    // Stato condiviso per il thread LOADING
    std::atomic<bool> workDone{false};
    std::string progressText;
    std::mutex progressMtx;

    auto setProgress = [&](const char* fmt, ...) {
        char buf[256];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        std::lock_guard<std::mutex> lock(progressMtx);
        progressText = buf;
    };

    // Thread animazione LOADING lampeggiante (gira finche' workDone == false)
    std::thread loadingThread([&]() {
        bool vis = true;
        while (!workDone.load() && !g_killSwitch.load()) {
            // Disegna/cancella LOADING art
            for (int i = 0; i < 6; i++) {
                if (vis) {
                    printf("\033[%d;%dH" BGREEN "%s%s" RST, artRow + i, 1 + ml,
                           loadPad.c_str(), LOADING_ART[i]);
                } else {
                    printf("\033[%d;%dH\033[2K", artRow + i, 1);
                }
            }
            // Disegna riga progresso sotto LOADING
            {
                std::lock_guard<std::mutex> lock(progressMtx);
                if (!progressText.empty()) {
                    int totalW = 174;
                    int p = (totalW - (int)progressText.size()) / 2;
                    if (p < 1) p = 1;
                    printf("\033[%d;%dH\033[K" BYELLOW "%s" RST,
                           progressRow, ml + p, progressText.c_str());
                }
            }
            fflush(stdout);
            vis = !vis;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    });

    // --- GPU derivation ---
    setProgress("GPU derivation: 0 / %zu chiavi...", valid_keys.size());
    f2_debug("GPU start: %zu chiavi", valid_keys.size());

    std::vector<AddressSet> all_addrs;
    bool gpu_ok = gpu_process_privkeys(valid_keys, all_addrs,
        [&](int done, int total) {
            setProgress("GPU derivation: %d / %d chiavi...", done, total);
        });

    f2_debug("GPU done: ok=%d, addrs=%zu", gpu_ok, all_addrs.size());

    if (!gpu_ok || all_addrs.empty()) {
        workDone = true;
        loadingThread.join();
        const char* err = "Errore GPU durante la derivazione.";
        int totalW = 174;
        int pad_e = (totalW - (int)strlen(err)) / 2;
        if (pad_e < 1) pad_e = 1;
        printf("\033[%d;1H\033[J", startRow);
        printf("\033[%d;%dH" BRED "%s" RST, startRow, ml + pad_e, err);
        fflush(stdout);
        f2_debug("GPU ERRORE, return");
        std::this_thread::sleep_for(std::chrono::seconds(3));
        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);
        setScrollRegion(g_fixedRows.load() + 1);
        return;
    }

    // --- Blockchain query con multiaddr ---
    blockchain_init();

    size_t processed = all_addrs.size();
    std::vector<std::string> query_addrs(processed);
    for (size_t i = 0; i < processed; i++)
        query_addrs[i] = all_addrs[i].addr_compressed;

    setProgress("Blockchain query: 0 / %zu indirizzi...", processed);
    f2_debug("blockchain multiaddr start: %zu indirizzi", processed);

    std::vector<BlockchainInfo> bci_results;
    query_multiaddr_batch(query_addrs, bci_results, 100, 4,
        [&](int done, int total) {
            setProgress("Blockchain query: %d / %d indirizzi...", done, total);
        });
    f2_debug("blockchain query done");

    for (size_t i = 0; i < processed; i++) {
        if (i < bci_results.size() && bci_results[i].success) {
            all_addrs[i].total_fund    = satoshi_to_btc(bci_results[i].total_fund);
            all_addrs[i].total_send    = satoshi_to_btc(bci_results[i].total_send);
            all_addrs[i].total_receive = satoshi_to_btc(bci_results[i].total_receive);
            all_addrs[i].date_last_tx  = bci_results[i].date_last_tx;
            all_addrs[i].date_first_tx = bci_results[i].date_first_tx;
        }
    }

    blockchain_cleanup();

    // Ferma animazione LOADING
    workDone = true;
    loadingThread.join();

    // Pulisci area LOADING
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);

    // Messaggio conferma centrato (3s)
    {
        char msg[256];
        snprintf(msg, sizeof(msg), "Processate %zu chiavi private", processed);
        int totalW = 174;
        int pad_m = (totalW - (int)strlen(msg)) / 2;
        if (pad_m < 1) pad_m = 1;
        printf("\033[%d;%dH" BGREEN "%s" RST, startRow, ml + pad_m, msg);
        fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }

    // Salva in CSV -> RS2_FILE_CASUAL/complete.csv (con indirizzo)
    mkdir("RS2_FILE_CASUAL", 0777);
    {
        FILE* fp_csv = fopen("RS2_FILE_CASUAL/complete.csv", "a");
        if (fp_csv) {
            // Header se file vuoto
            fseek(fp_csv, 0, SEEK_END);
            if (ftell(fp_csv) == 0) {
                fprintf(fp_csv, "PRIVATE_KEY,ADDRESS_COMPRESSED,ADDRESS_UNCOMPRESSED,WIF,PUB_COMPRESSED,PUB_UNCOMPRESSED,RIPEMD160,SHA256,TOTAL_FUND,TOTAL_SEND,TOTAL_RECEIVE,DATE_LAST_TX,DATE_FIRST_TX\n");
            }
            for (size_t i = 0; i < processed; i++) {
                const AddressSet& a = all_addrs[i];
                fprintf(fp_csv, "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n",
                        a.privkey_hex.c_str(),
                        a.addr_compressed.c_str(),
                        a.addr_uncompressed.c_str(),
                        a.wif.c_str(),
                        a.pub_compressed.c_str(),
                        a.pub_uncompressed.c_str(),
                        a.ripemd160_hex.c_str(),
                        a.sha256_hex.c_str(),
                        a.total_fund.c_str(),
                        a.total_send.c_str(),
                        a.total_receive.c_str(),
                        a.date_last_tx.c_str(),
                        a.date_first_tx.c_str());
            }
            fclose(fp_csv);
        }

        std::string ts = get_log_timestamp();
        write_trace(ts + " >>> F2: aggiunti n." + std::to_string(processed)
                    + " indirizzi nel file RS2_FILE_CASUAL/complete.csv");
    }

    // Salva indirizzi con fund > 0 in RS2_FILE_CASUAL/fund.csv
    int count_found = 0;
    {
        FILE* fp_found = fopen("RS2_FILE_CASUAL/fund.csv", "a");
        if (fp_found) {
            fseek(fp_found, 0, SEEK_END);
            if (ftell(fp_found) == 0) {
                fprintf(fp_found, "PRIVATE_KEY,ADDRESS_COMPRESSED,ADDRESS_UNCOMPRESSED,WIF,PUB_COMPRESSED,PUB_UNCOMPRESSED,RIPEMD160,SHA256,TOTAL_FUND,TOTAL_SEND,TOTAL_RECEIVE,DATE_LAST_TX,DATE_FIRST_TX\n");
            }
            for (size_t i = 0; i < processed; i++) {
                const AddressSet& a = all_addrs[i];
                // Controlla se total_fund > 0
                double fund_val = 0.0;
                try { fund_val = std::stod(a.total_fund); } catch (...) {}
                if (fund_val > 0.0) {
                    fprintf(fp_found, "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n",
                            a.privkey_hex.c_str(),
                            a.addr_compressed.c_str(),
                            a.addr_uncompressed.c_str(),
                            a.wif.c_str(),
                            a.pub_compressed.c_str(),
                            a.pub_uncompressed.c_str(),
                            a.ripemd160_hex.c_str(),
                            a.sha256_hex.c_str(),
                            a.total_fund.c_str(),
                            a.total_send.c_str(),
                            a.total_receive.c_str(),
                            a.date_last_tx.c_str(),
                            a.date_first_tx.c_str());
                    count_found++;
                }
            }
            fclose(fp_found);
        }
        if (count_found > 0) {
            std::string ts2 = get_log_timestamp();
            write_trace(ts2 + " >>> F2: trovati n." + std::to_string(count_found)
                        + " indirizzi con fund in RS2_FILE_CASUAL/fund.csv");
        }
    }

    // Pulisci e mostra risultati in due colonne
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);

    // --- Display a due colonne scroll 200ms ---
    int halfW = 85;
    int sepCol = 1 + ml + halfW;
    int rightCol = sepCol + 1;

    auto center_str = [](const std::string& s, int width) -> std::string {
        int len = (int)s.size();
        if (len >= width) return s.substr(0, width);
        int pad_left = (width - len) / 2;
        int pad_right = width - len - pad_left;
        return std::string(pad_left, ' ') + s + std::string(pad_right, ' ');
    };

    // Intestazioni
    std::string hdr_left = center_str("PRIVATE KEY / WIF / ADDRESS", halfW);
    std::string hdr_right = center_str("PUBLIC KEY / BALANCE / DATE", halfW);
    printf("\033[%d;%dH" BYELLOW "%s" RST BWHITE "\u2502" RST BYELLOW "%s" RST,
           startRow, 1 + ml, hdr_left.c_str(), hdr_right.c_str());

    // Linea separatrice
    printf("\033[%d;%dH", startRow + 1, 1 + ml);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);
    printf(BWHITE "\u253c" RST);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);

    // Counter
    {
        char cbuf[128];
        snprintf(cbuf, sizeof(cbuf), "Chiavi processate: %zu", processed);
        std::string cl = center_str(cbuf, halfW * 2 + 1);
        printf("\033[%d;%dH" WHITE "%s" RST, startRow + 2, 1 + ml, cl.c_str());
    }

    // Linea sotto contatori
    printf("\033[%d;%dH", startRow + 3, 1 + ml);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);
    printf(BWHITE "\u253c" RST);
    for (int i = 0; i < halfW; i++) printf(YELLOW "\u2500" RST);

    int dataStartRow = startRow + 4;
    int maxVisible = 20;

    // Separatori verticali
    for (int r = 0; r < maxVisible; r++) {
        printf("\033[%d;%dH" BWHITE "\u2502" RST, dataStartRow + r, sepCol);
    }

    // ESC/ENTER labels a destra del MENU PRINCIPALE
    {
        int boxW_f2 = MENU_INNER + 2;
        int boxEndCol = 1 + ml + boxW_f2 - 6;
        int labelCol = boxEndCol + 3;
        int mbr = g_menuBoxRow.load();
        printf("\033[%d;%dH" BRED "ESC" RST "   " WHITE "= ABORT WORK" RST,
               mbr + 3, labelCol);
        printf("\033[%d;%dH" BYELLOW "ENTER" RST " " WHITE "= SAVE AND EXIT" RST,
               mbr + 5, labelCol);
    }
    fflush(stdout);

    // Non-blocking terminal per scroll
    struct termios nb_saved, nb_t;
    tcgetattr(STDIN_FILENO, &nb_saved);
    nb_t = nb_saved;
    nb_t.c_lflag &= ~(ECHO | ICANON);
    nb_t.c_cc[VMIN] = 0;
    nb_t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
    tcflush(STDIN_FILENO, TCIFLUSH);

    // Helper: trunca stringa a max chars
    auto trunc = [](const std::string& s, int maxw) -> std::string {
        if ((int)s.size() <= maxw) return s;
        if (maxw > 3) return s.substr(0, maxw - 3) + "...";
        return s.substr(0, maxw);
    };

    // Scorrimento: una entry alla volta
    int cursor = 0;
    int vis_start = 0;
    // exitMode: 0=completamento naturale, 1=ESC(abort), 2=ENTER(save&exit)
    int exitMode_f2 = 0;
    bool keepCycling = true;

    while (keepCycling && !g_killSwitch) {
        // Condizione completamento: tutti gli elementi mostrati
        if (cursor >= (int)processed) {
            exitMode_f2 = 0;
            keepCycling = false;
            break;
        }

        int idx = cursor % (int)processed;
        int vis_row = cursor - vis_start;

        if (vis_row >= maxVisible) {
            vis_start = cursor - maxVisible + 1;
            // Ridisegna tutto
            for (int r = 0; r < maxVisible; r++) {
                int ri = (vis_start + r) % (int)processed;
                const AddressSet& a = all_addrs[ri];

                // Sinistra: privkey hex troncato + WIF troncato + address
                char left_buf[256];
                snprintf(left_buf, sizeof(left_buf), "[%d/%zu] %s",
                         ri + 1, processed, trunc(a.privkey_hex, 20).c_str());
                printf("\033[%d;%dH\033[K" BGREEN "%s" RST, dataStartRow + r, 1 + ml, left_buf);

                // Destra: pubkey comp troncato + balance + date
                char right_buf[256];
                snprintf(right_buf, sizeof(right_buf), "%s | %s BTC | %s",
                         trunc(a.pub_compressed, 20).c_str(),
                         a.total_fund.c_str(),
                         a.date_last_tx.empty() ? "-" : a.date_last_tx.c_str());
                printf("\033[%d;%dH\033[K" WHITE "%s" RST, dataStartRow + r, rightCol,
                       trunc(std::string(right_buf), halfW - 1).c_str());
            }
        } else {
            const AddressSet& a = all_addrs[idx];

            char left_buf[256];
            snprintf(left_buf, sizeof(left_buf), "[%d/%zu] %s",
                     idx + 1, processed, trunc(a.privkey_hex, 20).c_str());
            printf("\033[%d;%dH" BGREEN "%s" RST, dataStartRow + vis_row, 1 + ml, left_buf);

            char right_buf[256];
            snprintf(right_buf, sizeof(right_buf), "%s | %s BTC | %s",
                     trunc(a.pub_compressed, 20).c_str(),
                     a.total_fund.c_str(),
                     a.date_last_tx.empty() ? "-" : a.date_last_tx.c_str());
            printf("\033[%d;%dH" WHITE "%s" RST, dataStartRow + vis_row, rightCol,
                   trunc(std::string(right_buf), halfW - 1).c_str());
        }

        // Ridisegna separatori verticali
        for (int r = 0; r < maxVisible; r++) {
            printf("\033[%d;%dH" BWHITE "\u2502" RST, dataStartRow + r, sepCol);
        }
        fflush(stdout);

        // Attendi 5ms, controlla tasti (solo ESC e ENTER)
        for (int w = 0; w < 1 && keepCycling; w++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            unsigned char kch;
            if (read(STDIN_FILENO, &kch, 1) == 1) {
                if (kch == 0x1B) {
                    unsigned char drain[32];
                    nb_t.c_cc[VTIME] = 1;
                    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
                    while (read(STDIN_FILENO, drain, sizeof(drain)) > 0) {}
                    nb_t.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &nb_t);
                    exitMode_f2 = 1;
                    keepCycling = false;
                } else if (kch == '\n' || kch == '\r') {
                    exitMode_f2 = 2;
                    keepCycling = false;
                }
                // altri tasti: ignorare
            }
        }

        cursor++;
    }

    tcsetattr(STDIN_FILENO, TCSANOW, &nb_saved);

    // Gestione post-loop
    if ((exitMode_f2 == 0 || exitMode_f2 == 2) && !g_killSwitch) {
        // Completamento naturale o ENTER: mostra riepilogo + COMPLETE!!! + PRESS ENTER → restart
        int totalW = 174;

        printf("\033[%d;1H\033[J", startRow);
        fflush(stdout);

        int msgRow = startRow;

        // Riga 1: "N chiavi correttamente processate"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%zu chiavi correttamente processate", processed);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BGREEN "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 1;

        // Riga 2: "N salvate in complete.csv"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%zu salvate in complete.csv", processed);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BWHITE "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 1;

        // Riga 3: "N con fund (fund.csv)"
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%d con fund (fund.csv)", count_found);
            int pad = (totalW - (int)strlen(buf)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BYELLOW "%s" RST, msgRow, pad + ml, buf);
        }
        msgRow += 3;

        // ASCII art "COMPLETE!!!"
        const char* COMPLETE_ART[] = {
            " \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2557   \u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2557     \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557",
            "\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2554\u2550\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2551     \u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u2550\u2588\u2588\u2554\u2550\u2550\u255d\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551",
            "\u2588\u2588\u2551     \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2554\u2588\u2588\u2588\u2588\u2554\u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551     \u2588\u2588\u2588\u2588\u2588\u2557     \u2588\u2588\u2551   \u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551",
            "\u2588\u2588\u2551     \u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2551\u255a\u2588\u2588\u2554\u255d\u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u255d \u2588\u2588\u2551     \u2588\u2588\u2554\u2550\u2550\u255d     \u2588\u2588\u2551   \u2588\u2588\u2554\u2550\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d",
            "\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551 \u255a\u2550\u255d \u2588\u2588\u2551\u2588\u2588\u2551     \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557   \u2588\u2588\u2551   \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557",
            " \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u255d     \u255a\u2550\u255d\u255a\u2550\u255d     \u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d   \u255a\u2550\u255d   \u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d"
        };

        std::string artPad(50, ' ');
        for (int i = 0; i < 6; i++) {
            printf("\033[%d;%dH" BGREEN "%s%s" RST, msgRow + i, 1 + ml,
                   artPad.c_str(), COMPLETE_ART[i]);
        }
        msgRow += 8;

        // "PRESS ENTER" centrato
        {
            const char* press = "PRESS ENTER";
            int pad = (totalW - (int)strlen(press)) / 2;
            if (pad < 1) pad = 1;
            printf("\033[%d;%dH" BYELLOW "%s" RST, msgRow, pad + ml, press);
        }
        fflush(stdout);

        // Aspetta ENTER → riavvia programma (come F8)
        enableRawMode();
        while (!g_killSwitch) {
            unsigned char kch;
            if (read(STDIN_FILENO, &kch, 1) == 1) {
                if (kch == '\n' || kch == '\r') break;
            }
        }

        // Riavvia programma
        disableRawMode();
        resetScrollRegion();
        printf("\033[?25h");
        fflush(stdout);
        g_running = false;
        std::vector<char*> restart_args;
        for (int i = 0; i < g_argc; i++) restart_args.push_back(g_argv[i]);
        restart_args.push_back(nullptr);
        execv(g_argv[0], restart_args.data());
        return;
    }
    // exitMode_f2 == 1 (ESC/abort): non salva nulla

    // Pulisci area
    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);
    setScrollRegion(g_fixedRows.load() + 1);
}

// (batch pipeline helpers removed — F3-B handles everything automatically)


// ============================================================================
// F3 ADDRESSES FFOUNDER - STRUMENTI sub-loop
// ============================================================================
static void tui_ffounder_strumenti_loop() {
    int ml = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 2;

    while (!g_killSwitch) {
        int choice = readToolsChoice();

        if (choice == 27) {
            // ESC = ABORT — esce dal programma (come Ctrl+C)
            disableRawMode();
            resetScrollRegion();
            printf("\033[?25h\033[0m\n");
            fflush(stdout);
            _exit(0);
        }

        if (choice == 0) continue;

        // I = SAVE AND QUIT — salva e riavvia il programma
        if (choice == 'i') {
            disableRawMode();
            resetScrollRegion();
            printf("\033[?25h");
            fflush(stdout);
            g_running = false;
            std::vector<char*> args;
            for (int i = 0; i < g_argc; i++) args.push_back(g_argv[i]);
            args.push_back(nullptr);
            execv(g_argv[0], args.data());
            _exit(1);
        }

        switch (choice) {
            case 'a': {
                // A = DB SEARCH — batch vulnerability scanner su tutti gli indirizzi in only_addresses.xls
                printf("\033[%d;1H\033[J", startRow);
                fflush(stdout);

                const int A_BOX_W = MENU_INNER + 2;
                auto aBoxCol = [&](int textLen) -> int {
                    int boxStart = 1 + ml - 6;
                    int c = boxStart + (A_BOX_W - textLen) / 2;
                    return (c < boxStart) ? boxStart : c;
                };
                int aCol = 1 + ml - 6;  // left-aligned to box

                // [1] Carica indirizzi da XLS
                auto allAddrs = read_xls_file("RS1_FILE_ADDRESSES/only_addresses.xls");
                if (allAddrs.empty()) {
                    printf("\033[%d;%dH" BRED "ERRORE: only_addresses.xls vuoto o non trovato" RST,
                           startRow, aBoxCol(48));
                    printf("\033[%d;%dH" BYELLOW "Press ESC per tornare al menu" RST,
                           startRow + 1, aBoxCol(30));
                    fflush(stdout);
                    struct termios a_esc_cur, a_esc_saved;
                    tcgetattr(STDIN_FILENO, &a_esc_saved);
                    a_esc_cur = a_esc_saved;
                    a_esc_cur.c_lflag &= ~(ECHO | ICANON);
                    a_esc_cur.c_cc[VMIN] = 1; a_esc_cur.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_cur);
                    while (!g_killSwitch) {
                        unsigned char kch;
                        if (read(STDIN_FILENO, &kch, 1) == 1 && kch == 0x1B) break;
                    }
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_saved);
                    printf("\033[%d;1H\033[J", startRow);
                    fflush(stdout);
                    break;
                }

                // [2] Crea directory
                mkdir("RS3A_DB_SEARCH", 0777);
                mkdir("RS3A_DB_SEARCH/COMPLETE", 0777);

                // [3] Costruisci mappa addr→AddressSet per lookup rapido
                //     e lista indirizzi validi nell'ordine originale
                std::map<std::string, const AddressSet*> a_addr_map;
                std::vector<std::string> a_all_addrs_ordered;
                for (const auto& a : allAddrs) {
                    std::string addr = a.addr_compressed.empty()
                        ? a.addr_uncompressed : a.addr_compressed;
                    if (!addr.empty()) {
                        a_addr_map[addr] = &a;
                        a_all_addrs_ordered.push_back(addr);
                    }
                }
                int a_total_all = (int)a_all_addrs_ordered.size();

                // [4] Resume: controlla quali file <addr>.csv esistono in COMPLETE/
                std::set<std::string> a_already_done;
                {
                    DIR* dir = opendir("RS3A_DB_SEARCH/COMPLETE");
                    if (dir) {
                        struct dirent* ent;
                        while ((ent = readdir(dir)) != nullptr) {
                            if (ent->d_type != DT_REG) continue;
                            std::string fname(ent->d_name);
                            // Cerca file che finiscono con .csv ma NON result.csv
                            if (fname.size() > 4 && fname.substr(fname.size() - 4) == ".csv"
                                && fname != "result.csv") {
                                // Nome file = indirizzo.csv → indirizzo
                                std::string done_addr = fname.substr(0, fname.size() - 4);
                                a_already_done.insert(done_addr);
                            }
                        }
                        closedir(dir);
                    }
                }

                // [5] Scrivi addresses.csv con TUTTI i dati — solo indirizzi non ancora processati
                {
                    FILE* fp_addr = fopen("RS3A_DB_SEARCH/addresses.csv", "w");
                    if (fp_addr) {
                        fprintf(fp_addr, "ADDR_UNCOMPRESSED,ADDR_COMPRESSED,PRIVKEY_HEX,"
                                "PUB_COMPRESSED,PUB_UNCOMPRESSED,WIF,RIPEMD160,SHA256,"
                                "TOTAL_FUND,TOTAL_SEND,TOTAL_RECEIVE,DATE_LAST_TX,DATE_FIRST_TX\n");
                        for (const auto& addr : a_all_addrs_ordered) {
                            if (a_already_done.count(addr)) continue;  // già processato
                            auto it = a_addr_map.find(addr);
                            if (it == a_addr_map.end()) continue;
                            const AddressSet& a = *it->second;
                            fprintf(fp_addr, "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n",
                                    a.addr_uncompressed.c_str(), a.addr_compressed.c_str(),
                                    a.privkey_hex.c_str(), a.pub_compressed.c_str(),
                                    a.pub_uncompressed.c_str(), a.wif.c_str(),
                                    a.ripemd160_hex.c_str(), a.sha256_hex.c_str(),
                                    a.total_fund.c_str(), a.total_send.c_str(),
                                    a.total_receive.c_str(), a.date_last_tx.c_str(),
                                    a.date_first_tx.c_str());
                        }
                        fclose(fp_addr);
                    }
                }

                // [6] Filtra indirizzi da processare (quelli non in COMPLETE/)
                std::vector<std::string> a_todo;
                for (const auto& addr : a_all_addrs_ordered) {
                    if (a_already_done.count(addr) == 0)
                        a_todo.push_back(addr);
                }

                if (a_todo.empty()) {
                    printf("\033[%d;%dH" BGREEN "Tutti gli indirizzi sono gia' stati processati (%d)" RST,
                           startRow, aBoxCol(52), (int)a_already_done.size());
                    printf("\033[%d;%dH" BYELLOW "Press ESC per tornare al menu" RST,
                           startRow + 1, aBoxCol(30));
                    fflush(stdout);
                    struct termios a_esc_cur, a_esc_saved;
                    tcgetattr(STDIN_FILENO, &a_esc_saved);
                    a_esc_cur = a_esc_saved;
                    a_esc_cur.c_lflag &= ~(ECHO | ICANON);
                    a_esc_cur.c_cc[VMIN] = 1; a_esc_cur.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_cur);
                    while (!g_killSwitch) {
                        unsigned char kch;
                        if (read(STDIN_FILENO, &kch, 1) == 1 && kch == 0x1B) break;
                    }
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_saved);
                    printf("\033[%d;1H\033[J", startRow);
                    fflush(stdout);
                    break;
                }

                // [7] Config + blockchain init
                VulnConfig a_cfg;
                {
                    const char* cfg_path = "vulnerability_config.cfg";
                    FILE* fp_cfg = fopen(cfg_path, "r");
                    if (!fp_cfg) write_default_vuln_config(cfg_path);
                    else fclose(fp_cfg);
                    a_cfg = load_vuln_config(cfg_path);
                }
                blockchain_init();

                // [8] Apri/crea result.csv — header con i 52 vuln key (solo se nuovo)
                static const char* VULN_KEYS[52] = {
                    "PHANTOM_SIG","DESERIALIZE_SIG","SIGHASH_SINGLE_BUG","LOW_S",
                    "WEAK_R","NONCE_REUSE","ANDROID_SECURERANDOM","DUPLICATE_Z_CROSS",
                    "RANGE_NONCE_KZ","K_EQUALS_D","RANGE_NONCE_KZP","K_XOR_Z",
                    "K_PLUS_D","K_MUL_D","BIP32_PARENT_LEAK","MINI_PRIVATE_KEY",
                    "BRAINWALLET_SHA256","BRAINWALLET_SHA256x2","K_SEQUENTIAL","WARPWALLET",
                    "K_TIMESTAMP","CROSSCHAIN_ETH","WEAK_R_LATTICE","K_FROM_LCG",
                    "JACOBIAN_COORD","K_FROM_MT","PARTIAL_NONCE_LATTICE","WEAK_R_BSGS",
                    "K_EQUALS_NEG_Z","K_EQUALS_NEG_D","R_EQUALS_S","K_FROM_R",
                    "S_EQUALS_R_INV","BRAINWALLET_SHA1","BRAINWALLET_MD5","BRAINWALLET_HMAC",
                    "BRAINWALLET_ELECTRUM","K_FROM_XORSHIFT","PRIVKEY_SMALL","DEBIAN_WEAK_KEY",
                    "SAME_K_DIFF_HASHTYPE","SCHNORR_NONCE_REUSE","PADDING_ORACLE","GAUSS_JACOBI",
                    "BTC_RECOVER","POHLIG_HELLMAN","WHITEBOX","FAULT_INJECTION",
                    "SCALAR_TIMING","QUANTUM_ESTIMATE","VECTOR76","DUST_TRACKING"
                };
                bool a_result_exists = (access("RS3A_DB_SEARCH/COMPLETE/result.csv", F_OK) == 0);
                FILE* a_fp_result = fopen("RS3A_DB_SEARCH/COMPLETE/result.csv", "a");
                if (!a_result_exists && a_fp_result) {
                    fprintf(a_fp_result, "ADDRESS,TOTAL_FUND");
                    for (int i = 0; i < 52; i++) fprintf(a_fp_result, ",%s", VULN_KEYS[i]);
                    fprintf(a_fp_result, "\n");
                    fflush(a_fp_result);
                }

                // [9] VUCHECK panel — stessa posizione di case 'b'
                int a_panelCol = 1 + ml + (MENU_INNER + 2) + 2 - 6;
                int a_origFixedRows = g_fixedRows.load();
                int a_panelBottom   = g_menuBoxRow.load() + 18;
                g_fixedRows         = a_panelBottom;
                setScrollRegion(a_panelBottom + 1);
                showVulnPanel(g_menuBoxRow.load(), a_panelCol, a_cfg);

                // [10] Setup terminale non-bloccante per ESC check
                struct termios a_old_t, a_new_t;
                tcgetattr(STDIN_FILENO, &a_old_t);
                a_new_t = a_old_t;
                a_new_t.c_lflag &= ~(ICANON | ECHO);
                a_new_t.c_cc[VMIN] = 0;
                a_new_t.c_cc[VTIME] = 0;
                tcsetattr(STDIN_FILENO, TCSANOW, &a_new_t);

                int a_processed = 0;
                int a_total_found = 0;     // indirizzi con almeno 1 vuln
                int a_total_vulns = 0;     // totale vulnerabilità trovate
                int a_total_todo = (int)a_todo.size();
                bool a_interrupted = false;
                bool a_save_quit = false;

                // Cleanup lambda: erase panel + restore scroll region
                auto a_cleanup = [&]() {
                    clearVulnPanel(g_menuBoxRow.load(), a_panelCol);
                    g_fixedRows = a_origFixedRows;
                    setScrollRegion(a_origFixedRows + 1);
                    printf("\033[%d;1H\033[J", a_origFixedRows + 1);
                    fflush(stdout);
                };

                // Lambda per riscrivere addresses.csv senza gli indirizzi già completati
                auto a_rewrite_addresses_csv = [&](const std::set<std::string>& done_set) {
                    FILE* fp_rw = fopen("RS3A_DB_SEARCH/addresses.csv", "w");
                    if (!fp_rw) return;
                    fprintf(fp_rw, "ADDR_UNCOMPRESSED,ADDR_COMPRESSED,PRIVKEY_HEX,"
                            "PUB_COMPRESSED,PUB_UNCOMPRESSED,WIF,RIPEMD160,SHA256,"
                            "TOTAL_FUND,TOTAL_SEND,TOTAL_RECEIVE,DATE_LAST_TX,DATE_FIRST_TX\n");
                    for (const auto& addr : a_all_addrs_ordered) {
                        if (done_set.count(addr)) continue;
                        auto it = a_addr_map.find(addr);
                        if (it == a_addr_map.end()) continue;
                        const AddressSet& a = *it->second;
                        fprintf(fp_rw, "%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n",
                                a.addr_uncompressed.c_str(), a.addr_compressed.c_str(),
                                a.privkey_hex.c_str(), a.pub_compressed.c_str(),
                                a.pub_uncompressed.c_str(), a.wif.c_str(),
                                a.ripemd160_hex.c_str(), a.sha256_hex.c_str(),
                                a.total_fund.c_str(), a.total_send.c_str(),
                                a.total_receive.c_str(), a.date_last_tx.c_str(),
                                a.date_first_tx.c_str());
                    }
                    fclose(fp_rw);
                };

                // Righe di output sotto il pannello VUCHECK
                int a_outRow = a_panelBottom + 2;

                // =============================================================
                // Parallel worker pool: N thread processano indirizzi in parallelo
                // =============================================================
                const int NUM_WORKERS = 4;

                // Risultato completato da un worker
                struct WorkerResult {
                    std::string addr;
                    std::vector<VulnResult> results;
                    int found_count;
                    int sig_count;
                };

                // Coda thread-safe per indirizzi da processare e risultati
                std::mutex a_mtx;
                std::condition_variable a_cv_result;
                std::atomic<int> a_next_idx(0);         // prossimo indirizzo da prendere
                std::queue<WorkerResult> a_result_queue; // risultati completati
                std::atomic<int> a_workers_done(0);

                // Worker thread: prende indirizzi dalla coda, fa collect+scan
                auto worker_fn = [&]() {
                    while (!g_killSwitch && !a_interrupted && !a_save_quit) {
                        int my_idx = a_next_idx.fetch_add(1);
                        if (my_idx >= a_total_todo) break;

                        const std::string& addr = a_todo[my_idx];

                        // Collect signatures (network I/O — this is the bottleneck)
                        std::vector<SigRow> sigs;
                        collect_single_address_data(addr, sigs, nullptr);

                        if (g_killSwitch || a_interrupted || a_save_quit) break;

                        // Run vulnerability scan (no TUI callbacks in worker)
                        std::vector<VulnResult> results;
                        int found = 0;
                        run_vuln_scan(addr, sigs, a_cfg,
                            nullptr,  // no check_cb (no TUI from worker)
                            [&](const VulnResult& res) {
                                results.push_back(res);
                                if (res.enabled && res.implemented && res.found)
                                    found++;
                            });

                        // Push result to queue
                        {
                            std::lock_guard<std::mutex> lk(a_mtx);
                            a_result_queue.push({addr, std::move(results), found, (int)sigs.size()});
                        }
                        a_cv_result.notify_one();
                    }
                    a_workers_done.fetch_add(1);
                    a_cv_result.notify_one();
                };

                // Launch worker threads
                std::vector<std::thread> a_workers;
                for (int w = 0; w < NUM_WORKERS; w++)
                    a_workers.emplace_back(worker_fn);

                // Main thread: consume results and update TUI
                while (a_processed < a_total_todo && !g_killSwitch) {
                    // Check ESC / I non-bloccante
                    unsigned char esc_check;
                    if (read(STDIN_FILENO, &esc_check, 1) == 1) {
                        if (esc_check == 0x1B) { a_interrupted = true; break; }
                        if (esc_check == 'i' || esc_check == 'I') { a_save_quit = true; break; }
                    }

                    // Wait for a result (with timeout for ESC check)
                    WorkerResult wr;
                    bool got_result = false;
                    {
                        std::unique_lock<std::mutex> lk(a_mtx);
                        if (!a_result_queue.empty()) {
                            wr = std::move(a_result_queue.front());
                            a_result_queue.pop();
                            got_result = true;
                        } else if (a_workers_done.load() >= NUM_WORKERS) {
                            break; // all workers finished and queue empty
                        } else {
                            a_cv_result.wait_for(lk, std::chrono::milliseconds(100));
                            if (!a_result_queue.empty()) {
                                wr = std::move(a_result_queue.front());
                                a_result_queue.pop();
                                got_result = true;
                            }
                        }
                    }

                    if (!got_result) continue;

                    // --- Update TUI with this result (single-threaded, safe) ---
                    const std::string& addr = wr.addr;
                    int addr_found = wr.found_count;

                    // Reset pannello VUCHECK per mostrare ultimo indirizzo
                    showVulnPanel(g_menuBoxRow.load(), a_panelCol, a_cfg);
                    int a_menuRow = g_menuBoxRow.load();

                    // Aggiorna pallini panel con i risultati
                    for (const auto& res : wr.results) {
                        updateVulnPanelRow(a_menuRow, a_panelCol,
                                           res.vuln_id - 1,
                                           res.implemented, res.enabled, res.found);
                    }

                    // Mostra progresso
                    printf("\033[%d;%dH\033[2K" BWHITE "DB SEARCH: %d / %d  (totale DB: %d)  [%d thread]" RST,
                           a_outRow, aCol, a_processed + 1, a_total_todo, a_total_all, NUM_WORKERS);
                    if ((int)a_already_done.size() > 0)
                        printf("\033[%d;%dH\033[2K" BYELLOW "Resume: %d gia' fatti" RST,
                               a_outRow + 1, aCol, (int)a_already_done.size());
                    else
                        printf("\033[%d;%dH\033[2K", a_outRow + 1, aCol);

                    // Mostra indirizzo e firme
                    if (wr.sig_count == 0) {
                        printf("\033[%d;%dH\033[2K" BWHITE "%s" BYELLOW "  [0 firme]" RST,
                               a_outRow + 2, aCol, addr.c_str());
                    } else {
                        printf("\033[%d;%dH\033[2K" BWHITE "%s" BCYAN "  [%d firme]" RST,
                               a_outRow + 2, aCol, addr.c_str(), wr.sig_count);
                    }

                    printf("\033[%d;%dH\033[2K" BCYAN "Trovati: %d vulnerabilita' su %d indirizzi" RST,
                           a_outRow + 3, aCol, a_total_vulns, a_total_found);
                    printf("\033[%d;%dH\033[2K" BWHITE "Processati: %d / %d" RST,
                           a_outRow + 4, aCol, a_processed, a_total_todo);
                    printf("\033[%d;%dH\033[2K" BYELLOW "ESC interrompi  |  I salva e esci" RST,
                           a_outRow + 5, aCol);

                    if (addr_found > 0) {
                        a_total_found++;
                        a_total_vulns += addr_found;
                        printf("\033[%d;%dH\033[2K" BGREEN "[+] %s \xe2\x80\x94 %d vuln trovate" RST,
                               a_outRow + 6 + a_total_found - 1, aCol, addr.c_str(), addr_found);
                    }
                    fflush(stdout);

                    // Scrivi per-address CSV in COMPLETE/<addr>.csv
                    {
                        std::string path = "RS3A_DB_SEARCH/COMPLETE/" + addr + ".csv";
                        FILE* fp = fopen(path.c_str(), "w");
                        if (fp) {
                            fprintf(fp, "VULN_ID,VULN_KEY,STATUS,PRIVKEY_HEX,PRIVKEY_WIF,NOTE\n");
                            for (const auto& r : wr.results) {
                                const char* st = (!r.enabled || !r.implemented) ? "SKIP" :
                                                 r.found ? "FOUND" : "NOT_FOUND";
                                fprintf(fp, "%d,%s,%s,%s,%s,\"%s\"\n",
                                    r.vuln_id, r.vuln_key.c_str(), st,
                                    r.privkey_hex.c_str(), r.privkey_wif.c_str(),
                                    r.note.c_str());
                            }
                            fclose(fp);
                        }
                    }

                    // result.csv: append SOLO se ha almeno 1 vulnerabilità
                    if (addr_found > 0 && a_fp_result) {
                        std::string a_fund_str = "0";
                        auto a_fund_it = a_addr_map.find(addr);
                        if (a_fund_it != a_addr_map.end())
                            a_fund_str = a_fund_it->second->total_fund;
                        fprintf(a_fp_result, "%s,%s", addr.c_str(), a_fund_str.c_str());
                        for (const auto& r : wr.results) {
                            const char* val = (!r.enabled || !r.implemented) ? "SKIP" :
                                              r.found ? "SI" : "NO";
                            fprintf(a_fp_result, ",%s", val);
                        }
                        fprintf(a_fp_result, "\n");
                        fflush(a_fp_result);
                    }

                    // Rimuovi indirizzo da addresses.csv
                    a_already_done.insert(addr);
                    a_rewrite_addresses_csv(a_already_done);

                    a_processed++;
                }

                // Signal workers to stop and join
                a_interrupted = true;
                for (auto& t : a_workers) {
                    if (t.joinable()) t.join();
                }

                if (a_fp_result) fclose(a_fp_result);
                blockchain_cleanup();
                tcsetattr(STDIN_FILENO, TCSANOW, &a_old_t);

                // SAVE AND QUIT: salva dati e riavvia
                if (a_save_quit) {
                    a_cleanup();
                    disableRawMode();
                    resetScrollRegion();
                    printf("\033[?25h"); fflush(stdout);
                    g_running = false;
                    std::vector<char*> args;
                    for (int i = 0; i < g_argc; i++) args.push_back(g_argv[i]);
                    args.push_back(nullptr);
                    execv(g_argv[0], args.data());
                    _exit(1);
                }

                // Messaggio finale sotto il pannello
                printf("\033[%d;%dH\033[2K", a_outRow, aCol);
                if (a_interrupted) {
                    printf(BYELLOW "INTERROTTO: %d / %d processati, %d vulnerabilita' su %d indirizzi" RST,
                           a_processed, a_total_todo, a_total_vulns, a_total_found);
                } else {
                    printf(BGREEN "DB SEARCH COMPLETATO: %d processati, %d vulnerabilita' su %d indirizzi" RST,
                           a_processed, a_total_vulns, a_total_found);
                }
                printf("\033[%d;%dH\033[2K" BYELLOW "Press ESC per tornare al menu" RST,
                       a_outRow + 1, aCol);
                fflush(stdout);

                // Attendi ESC
                {
                    struct termios a_esc_cur, a_esc_saved;
                    tcgetattr(STDIN_FILENO, &a_esc_saved);
                    a_esc_cur = a_esc_saved;
                    a_esc_cur.c_lflag &= ~(ECHO | ICANON);
                    a_esc_cur.c_cc[VMIN] = 1;
                    a_esc_cur.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_cur);
                    while (!g_killSwitch) {
                        unsigned char kch;
                        if (read(STDIN_FILENO, &kch, 1) != 1) continue;
                        if (kch == 0x1B) break;
                    }
                    tcsetattr(STDIN_FILENO, TCSANOW, &a_esc_saved);
                }

                // Pulisci pannello + ripristina scroll region
                a_cleanup();
                break;
            }

            case 'b': {
                // B = SINGLE ADDRESS AUTO-SCANNER (27 vulnerability checks)

                std::string pastedAddr;
                bool addrConfirmed = false;

                // [1] Prompt indirizzo — tutto centrato nella larghezza del box STRUMENTI
                // Box: larghezza MENU_INNER+2, inizia alla colonna 1+ml-6
                const int B_BOX_W = MENU_INNER + 2;
                auto bBoxCol = [&](int textLen) -> int {
                    int boxStart = 1 + ml - 6;
                    int c = boxStart + (B_BOX_W - textLen) / 2;
                    return (c < boxStart) ? boxStart : c;
                };

                // [1] Address input using ORIGINAL startRow — panel not shown yet
                while (!g_killSwitch && !addrConfirmed) {
                    printf("\033[%d;1H\033[J", startRow);
                    {
                        const char* prompt = "Incolla un indirizzo Bitcoin:";
                        printf("\033[%d;%dH" BYELLOW "%s" RST,
                               startRow, bBoxCol((int)strlen(prompt)), prompt);
                    }

                    if (!pastedAddr.empty()) {
                        printf("\033[%d;%dH" BWHITE "%s" RST,
                               startRow + 1, bBoxCol((int)pastedAddr.size()) + 4, pastedAddr.c_str());
                    }

                    {
                        const char* hint1 = "ESC  inserire un indirizzo diverso";
                        const char* hint2 = "ENTER  confermare indirizzo";
                        printf("\033[%d;%dH" BGREEN "%s" RST,
                               startRow + 2, bBoxCol((int)strlen(hint1)), hint1);
                        printf("\033[%d;%dH" BGREEN "%s" RST,
                               startRow + 3, bBoxCol((int)strlen(hint2)), hint2);
                    }

                    int inputRow = startRow + 1;
                    int inputCol = bBoxCol(42) + 4;  // +4: centrato nella larghezza effettiva
                    printf("\033[%d;%dH" BWHITE, inputRow, inputCol);
                    printf("\033[?25h");
                    fflush(stdout);

                    pastedAddr.clear();
                    struct termios cur_b, saved_b;
                    tcgetattr(STDIN_FILENO, &saved_b);
                    cur_b = saved_b;
                    cur_b.c_lflag &= ~(ECHO | ICANON);
                    cur_b.c_cc[VMIN] = 1;
                    cur_b.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &cur_b);

                    bool escPressed = false;
                    while (!g_killSwitch) {
                        unsigned char kch;
                        if (read(STDIN_FILENO, &kch, 1) != 1) continue;
                        if (kch == 0x1B) { escPressed = true; break; }
                        if (kch == '\n' || kch == '\r') {
                            if (!pastedAddr.empty()) addrConfirmed = true;
                            break;
                        }
                        if (kch == 127 || kch == 8) {
                            if (!pastedAddr.empty()) {
                                pastedAddr.pop_back();
                                printf("\033[%d;%dH\033[K" BWHITE "%s" RST, inputRow, inputCol, pastedAddr.c_str());
                                fflush(stdout);
                            }
                            continue;
                        }
                        if (kch >= 32 && kch < 127 && pastedAddr.size() < 130) {
                            pastedAddr += (char)kch;
                            printf("%c", kch);
                            fflush(stdout);
                        }
                    }

                    tcsetattr(STDIN_FILENO, TCSANOW, &saved_b);
                    printf("\033[?25l");
                    fflush(stdout);

                    if (g_killSwitch) break;
                    if (escPressed && pastedAddr.empty()) {
                        printf("\033[%d;1H\033[J", startRow);
                        fflush(stdout);
                        break;
                    }
                }

                if (!addrConfirmed || pastedAddr.empty()) {
                    // Panel not shown yet — just clear prompt area and return
                    printf("\033[%d;1H\033[J", startRow);
                    fflush(stdout);
                    break;
                }

                // Address confirmed — load config; extend scroll protection FIRST, then draw panel
                VulnConfig b_cfg;
                {
                    const char* cfg_path = "vulnerability_config.cfg";
                    FILE* fp_cfg = fopen(cfg_path, "r");
                    if (!fp_cfg) write_default_vuln_config(cfg_path);
                    else fclose(fp_cfg);
                    b_cfg = load_vuln_config(cfg_path);
                }
                int b_panelCol = 1 + ml + (MENU_INNER + 2) + 2 - 6;  // 2-col gap after STRUMENTI (menu shifted -6)

                // Extend fixed area BEFORE drawing panel so all 19 rows are protected
                int b_origFixedRows = g_fixedRows.load();
                int b_panelBottom   = g_menuBoxRow.load() + 18;
                g_fixedRows         = b_panelBottom;
                setScrollRegion(b_panelBottom + 1);

                showVulnPanel(g_menuBoxRow.load(), b_panelCol, b_cfg);  // now fully protected

                int b_startRow = b_panelBottom + 2;  // scroll area starts here
                // Status messages to the right of the panel (col b_panelCol+64, rows title area)
                int b_msgCol  = b_panelCol + 75;
                int b_msgRow  = g_menuBoxRow.load() + 1;   // next to VUCHECK title

                // Timer thread: aggiorna "Time Elapsed: DD:HH:MM:SS" ogni secondo
                int b_timerRow = startRow + 5;
                std::atomic<bool> b_timer_running{true};
                auto b_scan_start = std::chrono::steady_clock::now();
                std::thread b_timer_thread([&]() {
                    while (b_timer_running.load()) {
                        auto now  = std::chrono::steady_clock::now();
                        long secs = (long)std::chrono::duration_cast<std::chrono::seconds>(now - b_scan_start).count();
                        long dd = secs / 86400; secs %= 86400;
                        long hh = secs / 3600;  secs %= 3600;
                        long mm = secs / 60;    secs %= 60;
                        long ss = secs;
                        printf("\033[%d;%dH\033[1;36mTime Elapsed: %02ld:%02ld:%02ld:%02ld\033[0m\033[48;2;0;0;0m",
                               b_timerRow, bBoxCol(26), dd, hh, mm, ss);
                        fflush(stdout);
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                });

                // Cleanup lambda: erase panel + msg area + restore scroll region
                auto b_cleanup = [&]() {
                    b_timer_running = false;
                    if (b_timer_thread.joinable()) b_timer_thread.join();
                    clearVulnPanel(g_menuBoxRow.load(), b_panelCol);
                    for (int ci = 0; ci < 5; ci++)
                        printf("\033[%d;%dH\033[K", b_msgRow + ci, b_msgCol);
                    printf("\033[%d;%dH\033[K", b_timerRow, bBoxCol(26));  // cancella timer
                    printf("\033[%d;1H\033[K", b_timerRow - 1);            // cancella LOADING/COMPLETE
                    g_fixedRows = b_origFixedRows;
                    setScrollRegion(b_origFixedRows + 1);
                    printf("\033[%d;1H\033[J", b_origFixedRows + 1);
                    fflush(stdout);
                };

                // Mostra LOADING!!! come testo normale (tra hint ENTER e timer)
                printf("\033[%d;%dHLOADING!!!", b_timerRow - 1, bBoxCol(10));
                fflush(stdout);

                // [2] PREPARAZIONE FILE — sotto il blocco VUCHECK, allineato al suo bordo sinistro
                printf("\033[%d;%dH\033[2K" BYELLOW "PREPARAZIONE FILE..." RST, b_startRow, b_panelCol);
                fflush(stdout);

                // [4] Raccolta dati con progress callback
                blockchain_init();
                std::vector<SigRow> b_sigs;
                collect_single_address_data(pastedAddr, b_sigs, nullptr);
                blockchain_cleanup();

                if (g_killSwitch) { b_cleanup(); break; }

                // [5] Mostra FILE PRONTO — sotto il blocco VUCHECK, bordo sinistro VUCHECK
                {
                    char msg5[256];
                    snprintf(msg5, sizeof(msg5),
                             "FILE PRONTO  \xe2\x80\x94  %d firme  \xe2\x80\x94  avvio scan...",
                             (int)b_sigs.size());
                    printf("\033[%d;%dH\033[2K" BGREEN "%s" RST, b_startRow, b_panelCol, msg5);
                }
                fflush(stdout);

                // [7] Scan 27 check — aggiorna solo i pallini nel pannello (no output esterno)
                std::vector<VulnResult> b_results;
                int b_found_count   = 0;
                int b_enabled_count = 0;
                int b_found_row     = b_startRow + 1;  // righe per privkey trovate sotto il pannello VUCHECK

                run_vuln_scan(pastedAddr, b_sigs, b_cfg,
                    // check_cb: fa lampeggiare il pallino rosso della riga in corso
                    [&](int vid, const std::string& key, const std::string& name) {
                        (void)key; (void)name;
                        int midx = vid - 1;
                        blinkVulnPanelRow(g_menuBoxRow.load(), b_panelCol, midx);
                        updateVulnDetailRow(g_menuBoxRow.load(), b_panelCol, midx);
                    },
                    // result_cb: aggiorna pallino panel + conta risultati
                    [&](const VulnResult& res) {
                        if (g_killSwitch) return;
                        b_results.push_back(res);

                        if (res.enabled && res.implemented && res.found) {
                            b_found_count++;
                            b_enabled_count++;
                            // Mostra privkey/note a destra pannello
                            printf("\033[%d;%dH\033[2K" BGREEN "[%2d] privkey: %s" RST,
                                   b_found_row++, b_panelCol, res.vuln_id,
                                   res.privkey_hex.empty() ? "(vedi note)" : res.privkey_hex.c_str());
                            bool b_has_wif = !res.privkey_wif.empty();
                            if (b_has_wif)
                                printf("\033[%d;%dH\033[2K" BGREEN "     WIF:     %s" RST,
                                       b_found_row++, b_panelCol, res.privkey_wif.c_str());
                            if (!res.note.empty())
                                printf("\033[%d;%dH\033[2K" BYELLOW "%s%s" RST,
                                       b_found_row++, b_panelCol,
                                       b_has_wif ? "              " : "     ",
                                       res.note.c_str());
                        } else if (res.enabled && res.implemented) {
                            b_enabled_count++;
                        }
                        // Aggiorna pallino nel pannello: rosso→verde, mostra 0/1
                        updateVulnPanelRow(g_menuBoxRow.load(), b_panelCol,
                                           res.vuln_id - 1,
                                           res.implemented, res.enabled, res.found);
                        fflush(stdout);
                        usleep(220000);  // 220ms pausa tra check
                    });

                if (g_killSwitch) { b_cleanup(); break; }

                // [8] Scrivi results CSV
                {
                    std::string res_path = "RS3B_SINGLE_ADDRESSES/" + pastedAddr + "_results.csv";
                    FILE* fp_res = fopen(res_path.c_str(), "w");
                    if (fp_res) {
                        fprintf(fp_res, "VULN_ID,VULN_KEY,STATUS,PRIVKEY_HEX,PRIVKEY_WIF,NOTE\n");
                        for (const auto& vr : b_results) {
                            std::string status;
                            if (!vr.enabled)       status = "SKIP_DISABLED";
                            else if (!vr.implemented) status = "SKIP_NOT_IMPL";
                            else if (vr.found)     status = "FOUND";
                            else                   status = "NOT_FOUND";
                            fprintf(fp_res, "%d,%s,%s,%s,%s,\"%s\"\n",
                                    vr.vuln_id,
                                    vr.vuln_key.c_str(),
                                    status.c_str(),
                                    vr.privkey_hex.c_str(),
                                    vr.privkey_wif.c_str(),
                                    vr.note.c_str());
                        }
                        fclose(fp_res);
                    }
                }

                // [9] SCAN COMPLETATO: ferma timer, mostra riepilogo
                b_timer_running = false;
                if (b_timer_thread.joinable()) b_timer_thread.join();
                // Sostituisce LOADING!!! con COMPLETE!!! (testo normale)
                printf("\033[%d;%dH\033[KCOMPLETE!!!", b_timerRow - 1, bBoxCol(10));
                fflush(stdout);
                {
                    char fin[256];
                    snprintf(fin, sizeof(fin),
                             "SCAN COMPLETATO \xe2\x80\x94 %d trovate / %d abilitate / 52 totali",
                             b_found_count, b_enabled_count);
                    printf("\033[%d;%dH\033[2K" BGREEN "%s" RST, b_found_row++, b_panelCol, fin);
                    printf("\033[%d;%dH\033[2K" BYELLOW "Press ESC per tornare al menu" RST,
                           b_found_row++, b_panelCol);
                    fflush(stdout);
                }

                // Attendi ESC
                {
                    struct termios esc_cur, esc_saved;
                    tcgetattr(STDIN_FILENO, &esc_saved);
                    esc_cur = esc_saved;
                    esc_cur.c_lflag &= ~(ECHO | ICANON);
                    esc_cur.c_cc[VMIN] = 1;
                    esc_cur.c_cc[VTIME] = 0;
                    tcsetattr(STDIN_FILENO, TCSANOW, &esc_cur);
                    while (!g_killSwitch) {
                        unsigned char kch;
                        if (read(STDIN_FILENO, &kch, 1) != 1) continue;
                        if (kch == 0x1B) break;
                    }
                    tcsetattr(STDIN_FILENO, TCSANOW, &esc_saved);
                }

                // Erase vuln panel + restore scroll region before returning
                b_cleanup();
                break;
            }

            default:
                break;
        }
    }
}

// ============================================================================
// F4 FPRINT FFOUNDER — helpers
// ============================================================================

static void redrawToolsBoxF4() {
    int sc = 1 + g_marginLeft.load() - 6;
    drawDualColBox(g_toolsBoxRow.load(), sc, "FPRINT FFOUNDER",
                   FP_TOOLS_LEFT, FP_TOOLS_RIGHT, BOX_ROWS);
    fflush(stdout);
}

// Print a fingerprint panel to the scroll area
static void showFingerprintPanel(const AddressFingerprint& fp) {
    int ml  = g_marginLeft.load();
    int col = 1 + ml;
    int row = g_fixedRows.load() + 1;

    // Clear scroll area
    printf("\033[%d;1H\033[J", row);

    int tx  = (fp.tx_count  > 0) ? fp.tx_count  : 1;
    int sig = (fp.sig_count > 0) ? fp.sig_count : 1;

    int v1p   = fp.version1_count        * 100 / tx;
    int v2p   = fp.version2_count        * 100 / tx;
    int lt0p  = fp.locktime_zero_count   * 100 / tx;
    int ltnz  = fp.locktime_nonzero_count* 100 / tx;
    int rbfp  = fp.rbf_count             * 100 / tx;
    int segp  = fp.segwit_count          * 100 / tx;
    int lowsp = (fp.sig_count - fp.low_s_violations) * 100 / sig;
    int weakp = fp.weak_r_count          * 100 / sig;
    int sha_p = fp.sighash_all           * 100 / sig;
    int shn_p = fp.sighash_none          * 100 / sig;
    int shs_p = fp.sighash_single        * 100 / sig;
    int acp_p = 100 - sha_p - shn_p - shs_p;
    if (acp_p < 0) acp_p = 0;

    // Panel inner width (body) = 67 chars
    const int IW = 67;

    // Truncate address for title if needed
    std::string addrDisp = fp.address;
    if ((int)addrDisp.size() > 50) addrDisp = addrDisp.substr(0, 47) + "...";
    std::string titleText = " FINGERPRINT: " + addrDisp + " ";
    int rem = IW - (int)titleText.size();
    if (rem < 0) rem = 0;
    int lrem = rem / 2, rrem = rem - lrem;

    // Top border
    {
        std::string border = "\u2554";
        for (int i = 0; i < lrem; i++) border += "\u2550";
        border += titleText;
        for (int i = 0; i < rrem; i++) border += "\u2550";
        border += "\u2557";
        printf("\033[%d;%dH" BCYAN "%s" RST "\n", row++, col, border.c_str());
    }

    // Helper: print a data row
    auto dataRow = [&](const char* content, const char* color) {
        printf("\033[%d;%dH" WHITE "\u2551" "%s%-*s" WHITE "\u2551" RST "\n",
               row++, col, color, IW, content);
    };

    // Helper: print a separator
    auto sepRow = [&]() {
        std::string sep = "\u2560";
        for (int i = 0; i < IW; i++) sep += "\u2550";
        sep += "\u2563";
        printf("\033[%d;%dH" BCYAN "%s" RST "\n", row++, col, sep.c_str());
    };

    // TX / SIG counts
    {
        char line[128];
        snprintf(line, sizeof(line), " TX: %-5d   FIRME: %-5d", fp.tx_count, fp.sig_count);
        dataRow(line, WHITE);
    }
    sepRow();

    // Wallet type + confidence
    {
        char line[128];
        snprintf(line, sizeof(line), " WALLET TYPE   %-28s  confidence: %d%%",
                 fp.wallet_label.c_str(), fp.confidence);
        const char* wc = (fp.wallet_label != "UNKNOWN") ? BGREEN : BWHITE;
        dataRow(line, wc);
    }
    // Nonce method
    {
        char line[128];
        snprintf(line, sizeof(line), " NONCE METHOD  %s", fp.nonce_method.c_str());
        dataRow(line, WHITE);
    }
    sepRow();

    // TX version
    {
        char line[128];
        snprintf(line, sizeof(line), " TX VERSION    V1:%d%%  V2:%d%%", v1p, v2p);
        dataRow(line, WHITE);
    }
    // Locktime
    {
        char line[128];
        snprintf(line, sizeof(line), " LOCKTIME      ZERO:%d%%  >0:%d%%", lt0p, ltnz);
        dataRow(line, WHITE);
    }
    // RBF signal
    {
        char line[128];
        bool rbf_any = (fp.rbf_count > 0);
        snprintf(line, sizeof(line), " RBF SIGNAL    %s  (%d%%)",
                 rbf_any ? "SI" : "NO", rbfp);
        dataRow(line, WHITE);
    }
    // Segwit
    {
        char line[32];
        snprintf(line, sizeof(line), " SEGWIT        %s  (%d%%)",
                 fp.segwit_count > 0 ? "SI" : "NO", segp);
        dataRow(line, WHITE);
    }
    sepRow();

    // Low-S
    {
        char line[128];
        int ok = fp.sig_count - fp.low_s_violations;
        snprintf(line, sizeof(line), " LOW-S OK      %d/%d (%d%%)   VIOLATIONS: %d",
                 ok, fp.sig_count, lowsp, fp.low_s_violations);
        const char* lc = (fp.low_s_violations > 0) ? BRED : BGREEN;
        dataRow(line, lc);
    }
    // Weak R
    {
        char line[128];
        snprintf(line, sizeof(line), " WEAK-R        %d/%d (%d%%)",
                 fp.weak_r_count, fp.sig_count, weakp);
        const char* wc = (fp.weak_r_count > 0) ? BRED : BGREEN;
        dataRow(line, wc);
    }
    // Nonce reuse
    {
        char line[128];
        snprintf(line, sizeof(line), " NONCE REUSE   %d collisioni su %d firme",
                 fp.nonce_reuse_pairs, fp.sig_count);
        const char* nc = (fp.nonce_reuse_pairs > 0) ? BRED : BGREEN;
        dataRow(line, nc);
    }
    // Avg R zeros
    {
        char line[128];
        snprintf(line, sizeof(line), " AVG R ZEROS   %.1f bits", fp.avg_r_leading_zero_bits);
        dataRow(line, WHITE);
    }
    sepRow();

    // SIGHASH breakdown
    {
        char line[128];
        snprintf(line, sizeof(line), " SIGHASH       ALL:%d%%  NONE:%d%%  SINGLE:%d%%  ACP:%d%%",
                 sha_p, shn_p, shs_p, acp_p);
        dataRow(line, WHITE);
    }

    // Bottom border
    {
        std::string border = "\u255a";
        for (int i = 0; i < IW; i++) border += "\u2550";
        border += "\u255d";
        printf("\033[%d;%dH" BCYAN "%s" RST "\n", row++, col, border.c_str());
    }

    fflush(stdout);
}

// ---- input_address helper (reusable prompt) ----
// Returns true + fills out_addr, false on ESC/cancel
static bool fp_prompt_address(const std::string& prompt_text, std::string& out_addr) {
    int ml       = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 1;
    const int BOX_W = MENU_INNER + 2;

    auto bBoxCol = [&](int textLen) -> int {
        int boxStart = 1 + ml - 6;
        int c = boxStart + (BOX_W - textLen) / 2;
        return (c < boxStart) ? boxStart : c;
    };

    out_addr.clear();
    bool confirmed = false;

    while (!g_killSwitch && !confirmed) {
        printf("\033[%d;1H\033[J", startRow);

        printf("\033[%d;%dH" BYELLOW "%s" RST,
               startRow, bBoxCol((int)prompt_text.size()), prompt_text.c_str());

        if (!out_addr.empty()) {
            printf("\033[%d;%dH" BWHITE "%s" RST,
                   startRow + 1, bBoxCol((int)out_addr.size()) + 4, out_addr.c_str());
        }

        const char* hint1 = "ESC  annulla";
        const char* hint2 = "ENTER  conferma";
        printf("\033[%d;%dH" BGREEN "%s" RST,
               startRow + 2, bBoxCol((int)strlen(hint1)), hint1);
        printf("\033[%d;%dH" BGREEN "%s" RST,
               startRow + 3, bBoxCol((int)strlen(hint2)), hint2);

        int inputRow = startRow + 1;
        int inputCol = bBoxCol(42) + 4;
        printf("\033[%d;%dH" BWHITE, inputRow, inputCol);
        printf("\033[?25h");
        fflush(stdout);

        out_addr.clear();
        struct termios cur_t, saved_t;
        tcgetattr(STDIN_FILENO, &saved_t);
        cur_t = saved_t;
        cur_t.c_lflag &= ~(ECHO | ICANON);
        cur_t.c_cc[VMIN] = 1;
        cur_t.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &cur_t);

        bool escPressed = false;
        while (!g_killSwitch) {
            unsigned char kch;
            if (read(STDIN_FILENO, &kch, 1) != 1) continue;
            if (kch == 0x1B) { escPressed = true; break; }
            if (kch == '\n' || kch == '\r') {
                if (!out_addr.empty()) confirmed = true;
                break;
            }
            if (kch == 127 || kch == 8) {
                if (!out_addr.empty()) {
                    out_addr.pop_back();
                    printf("\033[%d;%dH\033[K" BWHITE "%s" RST,
                           inputRow, inputCol, out_addr.c_str());
                    fflush(stdout);
                }
                continue;
            }
            if (kch >= 32 && kch < 127 && out_addr.size() < 130) {
                out_addr += (char)kch;
                printf("%c", kch);
                fflush(stdout);
            }
        }

        tcsetattr(STDIN_FILENO, TCSANOW, &saved_t);
        printf("\033[?25l");
        fflush(stdout);

        if (escPressed) {
            printf("\033[%d;1H\033[J", startRow);
            fflush(stdout);
            return false;
        }
    }

    printf("\033[%d;1H\033[J", startRow);
    fflush(stdout);
    return confirmed && !out_addr.empty();
}

// Ensure RS4_FINGERPRINT directory structure exists and indirizzi.csv template is created
static void fp_init_dirs() {
    mkdir("RS4_FINGERPRINT", 0777);
    mkdir("RS4_FINGERPRINT/RSB4_FINGERPRINT_AUTHOR", 0777);

    // Create indirizzi.csv template if not present
    FILE* f = fopen("RS4_FINGERPRINT/indirizzi.csv", "r");
    if (!f) {
        f = fopen("RS4_FINGERPRINT/indirizzi.csv", "w");
        if (f) {
            fprintf(f, "# Inserisci un indirizzo Bitcoin per riga\n");
            fprintf(f, "# Linee che iniziano con # sono ignorate\n");
            fprintf(f, "# Esempio:\n");
            fprintf(f, "# 1A1zP1eP5QGefi2DMPTfTL5SLmv7Divf Na\n");
            fclose(f);
        }
    } else {
        fclose(f);
    }
}

// Fetch sigs (from cache or network) + metadata for all unique txids
static bool fp_collect_data(
    const std::string& addr,
    std::vector<SigRow>& out_sigs,
    std::vector<TxMetadata>& out_metas,
    int startRow)
{
    int ml = g_marginLeft.load();

    auto showMsg = [&](const char* color, const char* msg) {
        printf("\033[%d;1H\033[2K", startRow);
        int pad = (174 - (int)strlen(msg)) / 2;
        if (pad < 1) pad = 1;
        printf("\033[%d;%dH%s%s" RST, startRow, pad + ml, color, msg);
        fflush(stdout);
    };

    // 1. Load from cache if CSV exists (does NOT call collect_single_address_data
    //    which would move all other cached CSVs to OLD_SEARCH)
    mkdir("RS3B_SINGLE_ADDRESSES", 0777);
    std::string csvPath = "RS3B_SINGLE_ADDRESSES/" + addr + ".csv";
    FILE* fc = fopen(csvPath.c_str(), "r");
    if (fc) {
        fclose(fc);
        showMsg(BWHITE, "Cache: caricamento firme...");
        load_single_address_csv(csvPath, out_sigs);
    } else {
        // Fetch diretto senza spostare i CSV già presenti (no side effects)
        showMsg(BYELLOW, "Fetch blockchain...");
        blockchain_init();
        CURL* curl = curl_easy_init();
        if (curl) {
            auto outTxs = query_outgoing_txs(addr, curl);
            std::set<std::string> uniqueTxids;
            for (const auto& otx : outTxs)
                if (!otx.txid.empty()) uniqueTxids.insert(otx.txid);

            int tidx = 0, ttot = (int)uniqueTxids.size();
            for (const auto& txid : uniqueTxids) {
                if (g_killSwitch) break;
                tidx++;
                {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "TX [%d/%d] %.20s...", tidx, ttot, txid.c_str());
                    showMsg(BWHITE, msg);
                }
                std::string rawtx = query_rawtx_hex(txid, curl);
                if (rawtx.empty()) continue;

                auto sigs = parse_tx_signatures(txid, rawtx);
                for (const auto& sig : sigs) {
                    ParsedInput pi;
                    if (!parse_input(sig.pubkey_hex, pi)) continue;
                    AddressSet as = generate_partial_addresses(pi);
                    if (as.addr_compressed != addr && as.addr_uncompressed != addr)
                        continue;
                    SigRow row;
                    row.address      = addr;
                    row.txid         = sig.txid;
                    row.input_idx    = sig.input_idx;
                    row.r            = sig.r_hex;
                    row.s            = sig.s_hex;
                    row.sighash_type = sig.sighash_type;
                    row.pubkey       = sig.pubkey_hex;
                    row.z            = compute_z_for_input(rawtx, sig.input_idx,
                                                           sig.sighash_type, curl);
                    out_sigs.push_back(std::move(row));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            curl_easy_cleanup(curl);

            // Salva CSV in cache (senza spostare gli altri)
            if (!out_sigs.empty()) {
                FILE* fp = fopen(csvPath.c_str(), "w");
                if (fp) {
                    fprintf(fp, "ADDRESS,TXID,INPUT_IDX,R,S,SIGHASH_TYPE,PUBKEY,Z\n");
                    for (const auto& row : out_sigs)
                        fprintf(fp, "%s,%s,%d,%s,%s,%02x,%s,%s\n",
                                row.address.c_str(), row.txid.c_str(),
                                row.input_idx, row.r.c_str(), row.s.c_str(),
                                row.sighash_type, row.pubkey.c_str(), row.z.c_str());
                    fclose(fp);
                }
            }
        }
        blockchain_cleanup();
    }

    if (out_sigs.empty()) {
        showMsg(BRED, "Nessuna firma trovata per questo indirizzo.");
        return false;
    }

    // 2. Collect unique txids
    std::set<std::string> txids;
    for (const auto& s : out_sigs) if (!s.txid.empty()) txids.insert(s.txid);

    if (txids.empty()) return true;

    // 3. Fetch metadata for each txid (raw tx già fetchati sopra, ma serve per TxMetadata)
    blockchain_init();
    CURL* curl2 = curl_easy_init();

    int done = 0, total = (int)txids.size();
    for (const auto& txid : txids) {
        if (g_killSwitch) break;
        {
            char msg[256];
            snprintf(msg, sizeof(msg), "Metadata tx %d/%d...", done + 1, total);
            showMsg(BWHITE, msg);
        }
        std::string raw = query_rawtx_hex(txid, curl2);
        if (!raw.empty()) {
            TxMetadata meta = parse_tx_metadata(txid, raw);
            out_metas.push_back(std::move(meta));
        }
        done++;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (curl2) curl_easy_cleanup(curl2);
    blockchain_cleanup();

    printf("\033[%d;1H\033[2K", startRow);
    fflush(stdout);
    return true;
}

// ============================================================================
// FP line buffer — scrollable panel support
// ============================================================================
enum FpLineKind { FPL_TOP, FPL_SEP, FPL_BOT, FPL_DATA };
struct FpLine {
    FpLineKind  kind;
    std::string content;     // for DATA / title for TOP
    const char* fg  = BWHITE;
    const char* bc  = BCYAN;
};
static std::vector<FpLine> g_fp_lines;
static bool                g_fp_collecting = false;

// Renders a window of lines [scroll_off .. scroll_off+vis_rows) at given screen pos
static void fp_render_page(int dispRow, int dispCol, int IW,
                           int scroll_off, int vis_rows) {
    int r = dispRow;
    int limit = std::min((int)g_fp_lines.size(), scroll_off + vis_rows);
    for (int i = scroll_off; i < limit; i++, r++) {
        const auto& ln = g_fp_lines[i];
        switch (ln.kind) {
        case FPL_TOP: {
            int tlen = 0;
            // count visible chars (skip ANSI escape sequences)
            for (int k = 0; k < (int)ln.content.size(); ) {
                if (ln.content[k] == '\033') { while (k < (int)ln.content.size() && ln.content[k] != 'm') k++; k++; }
                else { tlen++; k++; }
            }
            int pad_l = (IW - tlen) / 2, pad_r = IW - tlen - pad_l;
            if (pad_l < 0) pad_l = 0;
            if (pad_r < 0) pad_r = 0;
            std::string top = "\u2554";
            for (int k = 0; k < pad_l; k++) top += "\u2550";
            top += ln.content;
            for (int k = 0; k < pad_r; k++) top += "\u2550";
            top += "\u2557";
            printf("\033[%d;%dH%s%s" RST, r, dispCol, ln.bc, top.c_str());
            break; }
        case FPL_SEP: {
            std::string s = "\u2560";
            for (int k = 0; k < IW; k++) s += "\u2550";
            s += "\u2563";
            printf("\033[%d;%dH%s%s" RST, r, dispCol, ln.bc, s.c_str());
            break; }
        case FPL_BOT: {
            std::string s = "\u255a";
            for (int k = 0; k < IW; k++) s += "\u2550";
            s += "\u255d";
            printf("\033[%d;%dH%s%s" RST, r, dispCol, ln.bc, s.c_str());
            break; }
        case FPL_DATA:
            printf("\033[%d;%dH%s\u2551%s%-*s%s\u2551" RST,
                   r, dispCol, ln.bc, ln.fg, IW, ln.content.c_str(), ln.bc);
            break;
        }
    }
    // Clear rows below last rendered line
    for (; r < dispRow + vis_rows; r++)
        printf("\033[%d;%dH%*s", r, dispCol, IW + 2, "");
    fflush(stdout);
}

// Reads a key: 27=ESC, 'u'=↑, 'd'=↓, 'U'=PgUp, 'D'=PgDn, 0=other
static int readScrollKey() {
    struct termios cur, saved;
    tcgetattr(STDIN_FILENO, &saved);
    cur = saved;
    cur.c_lflag &= ~(ECHO | ICANON);
    cur.c_cc[VMIN] = 1; cur.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &cur);

    unsigned char ch;
    if (read(STDIN_FILENO, &ch, 1) != 1) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 0;
    }
    if (ch == 0x1B) {
        cur.c_cc[VMIN] = 0; cur.c_cc[VTIME] = 2;
        tcsetattr(STDIN_FILENO, TCSANOW, &cur);
        unsigned char seq[2] = {0};
        if (read(STDIN_FILENO, seq, 1) == 1 && seq[0] == '[') {
            unsigned char c2 = 0;
            read(STDIN_FILENO, &c2, 1);
            if      (c2 == 'A') { tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 'u'; }
            else if (c2 == 'B') { tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 'd'; }
            else if (c2 == '5') { unsigned char t; read(STDIN_FILENO, &t, 1);
                                  tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 'U'; }
            else if (c2 == '6') { unsigned char t; read(STDIN_FILENO, &t, 1);
                                  tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 'D'; }
            // drain remaining
            unsigned char drain[16]; while(read(STDIN_FILENO, drain, sizeof(drain)) > 0) {}
        }
        tcsetattr(STDIN_FILENO, TCSANOW, &saved); return 27;
    }
    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    return 0;
}

// ---- Helper: disegna box risultati F4 ----
static void fp_draw_box(int& row, int col, int IW,
                        const char* title, const char* border_color) {
    if (g_fp_collecting) {
        g_fp_lines.push_back({FPL_TOP, title, BWHITE, border_color});
        row++; return;
    }
    std::string top = "\u2554";
    int tlen = (int)strlen(title);
    int pad_l = (IW - tlen) / 2, pad_r = IW - tlen - pad_l;
    for (int i = 0; i < pad_l; i++) top += "\u2550";
    top += title;
    for (int i = 0; i < pad_r; i++) top += "\u2550";
    top += "\u2557";
    printf("\033[%d;%dH%s%s" RST, row++, col, border_color, top.c_str());
}
static void fp_sep(int& row, int col, int IW, const char* bc) {
    if (g_fp_collecting) {
        g_fp_lines.push_back({FPL_SEP, "", BWHITE, bc});
        row++; return;
    }
    std::string s = "\u2560";
    for (int i = 0; i < IW; i++) s += "\u2550";
    s += "\u2563";
    printf("\033[%d;%dH%s%s" RST, row++, col, bc, s.c_str());
}
static void fp_bot(int& row, int col, int IW, const char* bc) {
    if (g_fp_collecting) {
        g_fp_lines.push_back({FPL_BOT, "", BWHITE, bc});
        row++; return;
    }
    std::string s = "\u255a";
    for (int i = 0; i < IW; i++) s += "\u2550";
    s += "\u255d";
    printf("\033[%d;%dH%s%s" RST, row++, col, bc, s.c_str());
}
static void fp_data_row(int& row, int col, int IW,
                        const char* content, const char* color, const char* bc) {
    if (g_fp_collecting) {
        g_fp_lines.push_back({FPL_DATA, content, color, bc});
        row++; return;
    }
    printf("\033[%d;%dH%s\u2551%s%-*s%s\u2551" RST,
           row++, col, bc, color, IW, content, bc);
}

// ---- A: CONFRONTO ARCHIVIO ----
// Calcola fingerprint dell'indirizzo incollato, poi lo confronta con tutti
// i fingerprint presenti nel DB locale, ordinando per similarità decrescente.
static void fp_match_archive() {
    int startRow = g_fixedRows.load() + 1;
    int ml       = g_marginLeft.load();
    int boxCol   = 1 + ml;

    auto showMsg = [&](const char* color, const char* msg) {
        printf("\033[%d;1H\033[2K\033[%d;%dH%s%s" RST,
               startRow, startRow, boxCol, color, msg);
        fflush(stdout);
    };

    std::string addr;
    if (!fp_prompt_address("Incolla un indirizzo Bitcoin:", addr)) return;

    // 1. Calcola fingerprint
    std::vector<SigRow>    sigs;
    std::vector<TxMetadata> metas;
    if (!fp_collect_data(addr, sigs, metas, startRow)) {
        showMsg(BRED, "Nessuna firma trovata. Premi ESC.");
        while (!g_killSwitch) { int c = readToolsChoice(); if (c == 27 || c == 0) break; }
        printf("\033[%d;1H\033[J", startRow); fflush(stdout);
        return;
    }
    showMsg(BWHITE, "Calcolo fingerprint...");
    AddressFingerprint fp = compute_fingerprint(addr, sigs, metas);
    save_fingerprint_db(fp);
    save_fingerprint_individual(fp);

    // 2. Carica DB e confronta
    showMsg(BWHITE, "Confronto con archivio...");
    auto db = list_fingerprint_db();

    struct Match { AddressFingerprint fp; int sim; };
    std::vector<Match> matches;
    for (const auto& dbfp : db) {
        if (dbfp.address == addr) continue;
        FingerprintDiff d = compare_fingerprints(fp, dbfp);
        matches.push_back({ dbfp, d.similarity });
    }
    std::sort(matches.begin(), matches.end(),
              [](const Match& a, const Match& b){ return a.sim > b.sim; });

    // 3. Visualizza pannello risultati
    printf("\033[%d;1H\033[J", startRow);
    int row = startRow;
    const int IW = 80;

    // Titolo
    {
        char t[64];
        snprintf(t, sizeof(t), " CONFRONTO ARCHIVIO ");
        fp_draw_box(row, boxCol, IW, t, BGREEN);
    }
    // Info indirizzo analizzato
    {
        char info[96];
        snprintf(info, sizeof(info), " Analizzato: %.34s  |  %-22s  conf:%d%%",
                 addr.c_str(), fp.wallet_label.c_str(), fp.confidence);
        fp_data_row(row, boxCol, IW, info, BCYAN, BGREEN);
    }
    fp_sep(row, boxCol, IW, BGREEN);
    // Header colonne
    {
        char hdr[96];
        snprintf(hdr, sizeof(hdr), " %-36s  %-22s  %3s  %4s",
                 "ADDRESS", "WALLET_TYPE", "TX", "SIM%");
        fp_data_row(row, boxCol, IW, hdr, BCYAN, BGREEN);
    }
    fp_sep(row, boxCol, IW, BGREEN);

    int high = 0, med = 0;
    if (matches.empty()) {
        fp_data_row(row, boxCol, IW,
                    " Archivio vuoto o nessun altro indirizzo nel DB.", BYELLOW, BGREEN);
    } else {
        for (const auto& m : matches) {
            if (g_killSwitch) break;
            const char* c = (m.sim >= 80) ? BGREEN :
                            (m.sim >= 50) ? BYELLOW : BRED;
            char line[96];
            snprintf(line, sizeof(line), " %-36s  %-22s  %3d  %3d%%",
                     m.fp.address.c_str(), m.fp.wallet_label.c_str(),
                     m.fp.tx_count, m.sim);
            fp_data_row(row, boxCol, IW, line, c, BGREEN);
            if (m.sim >= 80) high++;
            else if (m.sim >= 50) med++;
        }
        fp_sep(row, boxCol, IW, BGREEN);
        // Riepilogo
        char sum[96];
        snprintf(sum, sizeof(sum), " >= 80%%: %d  |  50-79%%: %d  |  totali: %d  |  Premi ESC.",
                 high, med, (int)matches.size());
        fp_data_row(row, boxCol, IW, sum, BWHITE, BGREEN);
    }
    fp_bot(row, boxCol, IW, BGREEN);
    fflush(stdout);

    while (!g_killSwitch) { int c = readToolsChoice(); if (c == 27) break; }
    printf("\033[%d;1H\033[J", startRow); fflush(stdout);
}

// ============================================================================
// Group Panel — VUCHECK-style grid for F4-B (shows addr similarity in-place)
// Layout: 2-column grid, GP_INNER = 43 inner cols (21 + │ + 21)
// Each cell: "%2d %-13.13s %3s%c" (21 chars)
// ============================================================================

static const int GP_INNER = 43;   // 21 + │ + 21
static const int GP_CELL  = 21;   // per column

static void showGroupPanel(int panelRow, int panelCol,
                           const std::vector<std::string>& addrs)
{
    int N = (int)addrs.size();
    std::string top = makeHBorder("\u2554", "\u2557", GP_INNER);
    std::string bot = makeHBorder("\u255a", "\u255d", GP_INNER);

    // Top border
    printf("\033[%d;%dH" BGREEN "%s" RST, panelRow, panelCol, top.c_str());

    // Title row
    char title[GP_INNER + 4];
    snprintf(title, sizeof(title), " GRUPPO DI CONFRONTO (%d indirizzi)", N);
    std::string titlePad = centerPad(std::string(title), GP_INNER);
    printf("\033[%d;%dH" BGREEN "\u2551" BYELLOW "%s" BGREEN "\u2551" RST,
           panelRow + 1, panelCol, titlePad.c_str());

    // Separator
    std::string sep = "\u2560";
    for (int i = 0; i < 21; i++) sep += "\u2550";
    sep += "\u2566";
    for (int i = 0; i < 21; i++) sep += "\u2550";
    sep += "\u2563";
    printf("\033[%d;%dH" BGREEN "%s" RST, panelRow + 2, panelCol, sep.c_str());

    // Data rows
    int dataRows = (N + 1) / 2;
    for (int r = 0; r < dataRows; r++) {
        int iL = r * 2;        // left cell index
        int iR = r * 2 + 1;   // right cell index

        // Buffer large enough for: 2+1+13+2+6bytes(3 UTF8 dots)+1+NUL = 26 bytes
        char cellL[GP_CELL + 16], cellR[GP_CELL + 16];
        // Left cell
        if (iL < N) {
            std::string a = addrs[iL].size() > 13 ? addrs[iL].substr(0, 13) : addrs[iL];
            snprintf(cellL, sizeof(cellL), "%2d %-13.13s  \xc2\xb7\xc2\xb7\xc2\xb7 ", iL, a.c_str());
        } else {
            snprintf(cellL, sizeof(cellL), "%-21s", "");
        }
        // Right cell
        if (iR < N) {
            std::string a = addrs[iR].size() > 13 ? addrs[iR].substr(0, 13) : addrs[iR];
            snprintf(cellR, sizeof(cellR), "%2d %-13.13s  \xc2\xb7\xc2\xb7\xc2\xb7 ", iR, a.c_str());
        } else {
            snprintf(cellR, sizeof(cellR), "%-21s", "");
        }
        printf("\033[%d;%dH" BGREEN "\u2551" BWHITE "%-21.21s" BGREEN "\u2502" BWHITE "%-21.21s" BGREEN "\u2551" RST,
               panelRow + 3 + r, panelCol, cellL, cellR);
    }

    // Bottom border
    printf("\033[%d;%dH" BGREEN "%s" RST, panelRow + 3 + dataRows, panelCol, bot.c_str());
    fflush(stdout);
}

static void updateGroupCell(int panelRow, int panelCol,
                            int idx, int sim,
                            const std::string& wallet_label)
{
    if (sim < 0) return;

    int dataRow = panelRow + 3 + idx / 2;
    int isRight = (idx % 2 == 1);
    // Column: panelCol+1 for left cell, panelCol+1+21+1 for right cell (after ║ and │)
    int cellCol = isRight ? panelCol + 1 + 21 + 1 : panelCol + 1;

    const char* color = (sim >= 70) ? BGREEN : (sim >= 40) ? BYELLOW : BRED;
    const char* icon  = (sim >= 70) ? "\xe2\x9c\x93" : "\xe2\x9c\x97";  // ✓ or ✗

    // Print ASCII part (20 visible chars) + UTF-8 icon separately (1 visible char).
    // Do NOT use %-21.21s on a string containing multi-byte UTF-8: it counts bytes,
    // not terminal columns, and would truncate the 3-byte icon to an invalid fragment.
    char cell[64];
    snprintf(cell, sizeof(cell), "%2d %-13.13s%3d%%", idx,
             wallet_label.empty() ? "" : wallet_label.substr(0,13).c_str(),
             sim);
    printf("\033[%d;%dH%s%s%s" RST, dataRow, cellCol, color, cell, icon);
    fflush(stdout);
}

static void clearGroupPanel(int panelRow, int panelCol, int height)
{
    for (int r = panelRow; r < panelRow + height; r++)
        printf("\033[%d;%dH%*s", r, panelCol, GP_INNER + 2, "");
    fflush(stdout);
}

// ---- B: ANALISI GRUPPO ----
// Input multi-indirizzo (uno per riga, riga vuota = fine).
// F4-B: Analisi completa di un indirizzo TARGET rispetto a un gruppo di confronto.
// Sezioni: [1] Fingerprint target  [1b] Conferma gruppo  [2] ECDSA constraints
//          [3] Strada A (puzzle PRNG)  [4] Strada C (WEAK_R cross-group)
//          [5] Stima finale + salvataggio AUTHOR
static void fp_group_analysis() {
    const int IW = 110;
    int startRow = g_fixedRows.load() + 1;
    int ml       = g_marginLeft.load();
    int msgCol   = 1 + ml;
    // Result box to the right of MENU PRINCIPALE + STRUMENTI boxes
    int dispCol  = 1 + ml - 6 + MENU_INNER + 2 + 2 - 5 + 2;  // ml + 46
    int boxCol   = msgCol;  // used for loading messages; reassigned before display

    auto showMsg = [&](const char* color, const char* msg) {
        printf("\033[%d;1H\033[2K\033[%d;%dH%s%s" RST,
               startRow, startRow, msgCol, color, msg);
        fflush(stdout);
    };

    // ── Passo 1: Indirizzo TARGET ──────────────────────────────────────────
    std::string target;
    if (!fp_prompt_address("Indirizzo TARGET (quello da analizzare):", target)) return;

    // ── Passo 1b: Fetch TARGET subito (necessario per auto-rilevamento gruppo)
    showMsg(BWHITE, "Analisi TARGET in corso...");
    std::vector<SigRow>      target_sigs;
    std::vector<TxMetadata>  target_metas;
    if (!fp_collect_data(target, target_sigs, target_metas, startRow + 1)) {
        showMsg(BRED, "Nessuna firma trovata per il TARGET. Premi ESC.");
        while (!g_killSwitch) { int c = readToolsChoice(); if (c == 27 || c == 0) break; }
        printf("\033[%d;1H\033[J", startRow); fflush(stdout);
        return;
    }
    AddressFingerprint target_fp = compute_fingerprint(target, target_sigs, target_metas);
    save_fingerprint_db(target_fp);

    // ── Passo 1c: Auto-rilevamento co-firmatari dalla/e TX del target ──────
    showMsg(BWHITE, "Rilevamento co-firmatari dalla TX del target...");
    std::vector<std::string> auto_group_addrs;
    {
        // Raccoglie pubkey del target per escluderli
        std::set<std::string> target_pubkeys;
        for (const auto& s : target_sigs) target_pubkeys.insert(s.pubkey);

        // Per ogni TXID del target, scarica il raw TX e ne analizza TUTTI gli input
        std::set<std::string> target_txids;
        for (const auto& s : target_sigs) if (!s.txid.empty()) target_txids.insert(s.txid);

        std::set<std::string> seen_addrs;
        blockchain_init();
        CURL* acurl = curl_easy_init();
        for (const auto& txid : target_txids) {
            if (g_killSwitch) break;
            std::string rawtx = query_rawtx_hex(txid, acurl);
            if (rawtx.empty()) continue;

            auto all_sigs = parse_tx_signatures(txid, rawtx);
            for (const auto& sig : all_sigs) {
                if (sig.pubkey_hex.empty()) continue;
                if (target_pubkeys.count(sig.pubkey_hex)) continue; // è il target

                ParsedInput pi;
                if (!parse_input(sig.pubkey_hex, pi)) continue;
                AddressSet as = generate_partial_addresses(pi);
                std::string addr = as.addr_compressed.empty()
                                   ? as.addr_uncompressed : as.addr_compressed;
                if (!addr.empty() && !seen_addrs.count(addr)) {
                    seen_addrs.insert(addr);
                    auto_group_addrs.push_back(addr);
                }
            }
        }
        if (acurl) curl_easy_cleanup(acurl);
        blockchain_cleanup();
    }

    // ── Passo 2: Gruppo — usa auto-rilevati + opzionale manuale ────────────
    std::vector<std::string> group_addrs;
    {
        printf("\033[%d;1H\033[J", startRow);

        // Helper: stampa testo centrato nell'area sinistra [1 .. dispCol-2]
        int leftW = dispCol - 2;
        auto printCentered = [&](int r, const char* color, const char* text) {
            int len = (int)strlen(text);
            int col = std::max(1, (leftW - len) / 2 + 1);
            printf("\033[%d;%dH%s%s" RST, r, col, color, text);
        };

        int infoRow = startRow;
        if (!auto_group_addrs.empty()) {
            printCentered(infoRow++, BGREEN,
                          "Co-firmatari rilevati automaticamente dalla TX del target:");
            {
                char nbuf[64];
                snprintf(nbuf, sizeof(nbuf), "(%d indirizzi trovati)",
                         (int)auto_group_addrs.size());
                printCentered(infoRow++, BCYAN, nbuf);
            }
            int show = std::min(8, (int)auto_group_addrs.size());
            for (int i = 0; i < show; i++) {
                std::string entry = "  " + auto_group_addrs[i] + "  ";
                printCentered(infoRow++, BCYAN, entry.c_str());
            }
            if ((int)auto_group_addrs.size() > 8) {
                char ebuf[64];
                snprintf(ebuf, sizeof(ebuf), "  ... e altri %d",
                         (int)auto_group_addrs.size() - 8);
                printCentered(infoRow++, BWHITE, ebuf);
            }
            infoRow++;  // blank line
            printCentered(infoRow++, BYELLOW, "ENTER vuoto = usa questi");
            printCentered(infoRow++, BYELLOW, "digita altri indirizzi da aggiungere");
            printCentered(infoRow++, BYELLOW, "ESC = annulla");
            infoRow++;  // blank line before input
        } else {
            printCentered(infoRow++, BYELLOW, "Nessun co-firmatario auto-rilevato.");
            infoRow++;
            printCentered(infoRow++, BYELLOW, "digita indirizzi di confronto — uno per riga");
            printCentered(infoRow++, BYELLOW, "ENTER vuoto = avvia analisi");
            printCentered(infoRow++, BYELLOW, "ESC = annulla");
            infoRow++;
        }
        printCentered(infoRow, BCYAN, "Manuali: 0          ");
        fflush(stdout);
        int countRow = infoRow++;
        int inputRow = infoRow;

        // Column for centered 62-char input field
        int inputCol = std::max(1, (leftW - 62) / 2 + 1);

        struct termios cur_t, saved_t;
        tcgetattr(STDIN_FILENO, &saved_t);
        cur_t = saved_t;
        cur_t.c_lflag &= ~(ECHO | ICANON);
        cur_t.c_cc[VMIN] = 1; cur_t.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &cur_t);

        std::vector<std::string> manual_addrs;
        std::string cur_addr;
        bool cancelled = false;

        auto redrawInput = [&]() {
            printf("\033[%d;%dH\033[K" BWHITE "%s" RST, inputRow, inputCol, cur_addr.c_str());
            char cbuf[32];
            snprintf(cbuf, sizeof(cbuf), "Manuali: %d          ",
                     (int)manual_addrs.size());
            printCentered(countRow, BCYAN, cbuf);
            fflush(stdout);
        };
        redrawInput();
        printf("\033[?25h"); fflush(stdout);

        while (!g_killSwitch) {
            unsigned char kch;
            if (read(STDIN_FILENO, &kch, 1) != 1) continue;
            if (kch == 0x1B) { cancelled = true; break; }
            if (kch == '\n' || kch == '\r') {
                // Strip leading/trailing whitespace
                while (!cur_addr.empty() && (cur_addr.front()==' '||cur_addr.front()=='\t'))
                    cur_addr = cur_addr.substr(1);
                while (!cur_addr.empty() && (cur_addr.back()==' '||cur_addr.back()=='\t'))
                    cur_addr.pop_back();
                // Riga vuota: se non ci sono manuali e ci sono auto → usa auto
                if (cur_addr.empty()) break;
                manual_addrs.push_back(cur_addr);
                cur_addr.clear();
                inputRow++;
                redrawInput();
                continue;
            }
            if ((kch == 127 || kch == 8) && !cur_addr.empty()) cur_addr.pop_back();
            else if (kch >= 32 && kch < 127 && cur_addr.size() < 62)
                cur_addr += (char)kch;
            redrawInput();
        }
        tcsetattr(STDIN_FILENO, TCSANOW, &saved_t);
        printf("\033[?25l"); fflush(stdout);

        if (cancelled) {
            printf("\033[%d;1H\033[J", startRow); fflush(stdout);
            return;
        }

        // Combina: auto-rilevati + manuali (deduplica)
        std::set<std::string> seen;
        seen.insert(target);  // escludi il target stesso
        // Prima gli auto (mantieni ordine input_idx)
        for (const auto& a : auto_group_addrs)
            if (!seen.count(a)) { seen.insert(a); group_addrs.push_back(a); }
        // Poi i manuali
        for (const auto& a : manual_addrs)
            if (!seen.count(a)) { seen.insert(a); group_addrs.push_back(a); }
    }

    // Pannello gruppo (stile VUCHECK)
    int gpRow    = startRow;
    int gpCol    = msgCol;
    int gpHeight = 4 + ((int)group_addrs.size() + 1) / 2;
    if (!group_addrs.empty())
        showGroupPanel(gpRow, gpCol, group_addrs);

    // ── Fetch dati per GRUPPO (sigs always stored for k-analysis) ─────────
    std::vector<AddressFingerprint>    group_fps;
    std::vector<std::vector<SigRow>>   group_sigs_all;   // raw sigs per group addr
    int gtotal = (int)group_addrs.size();
    for (int i = 0; i < gtotal && !g_killSwitch; i++) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Gruppo [%d/%d]: %.46s", i+1, gtotal,
                 group_addrs[i].c_str());
        showMsg(BWHITE, msg);

        std::vector<SigRow>     gsigs;
        std::vector<TxMetadata> gmetas;

        AddressFingerprint cached;
        if (load_fingerprint_db(group_addrs[i], cached)) {
            group_fps.push_back(cached);
            // Even if fingerprint cached, try to load raw sigs for k-analysis
            std::string csv = "RS3B_SINGLE_ADDRESSES/" + group_addrs[i] + ".csv";
            load_single_address_csv(csv, gsigs);
            // If CSV not found or empty, fetch fresh sigs for batch_txid detection
            if (gsigs.empty()) {
                fp_collect_data(group_addrs[i], gsigs, gmetas, startRow + 1);
            }
        } else if (fp_collect_data(group_addrs[i], gsigs, gmetas, startRow + 1)) {
            AddressFingerprint gfp = compute_fingerprint(group_addrs[i], gsigs, gmetas);
            save_fingerprint_db(gfp);
            group_fps.push_back(gfp);
        }
        group_sigs_all.push_back(gsigs);

        // Update group panel cell with similarity score
        {
            int sim_v = -1;
            if (!group_fps.empty()) {
                AddressFingerprint& gfp_last = group_fps.back();
                FingerprintDiff diff = compare_fingerprints(target_fp, gfp_last);
                sim_v = diff.similarity;
                updateGroupCell(gpRow, gpCol, i, sim_v, gfp_last.wallet_label);
            }
        }
    }

    // ── ECDSA constraint analysis (Sezione 2) ─────────────────────────────
    showMsg(BWHITE, "Analisi ECDSA constraints...");
    RangeConstraintResult rcr = compute_range_constraints(target_sigs);

    // ── Puzzle PRNG analysis — d-sequence (Strada A) + k-sequence (Strada K)
    showMsg(BWHITE, "Analisi puzzle PRNG (d-sequence)...");
    PuzzlePattern pp = analyze_puzzle_prng("RS4_FINGERPRINT/puzzle_solutions.csv");

    // Load addr→d map from puzzle_solutions.csv for k-analysis
    std::map<std::string,std::string> addr_to_d;
    {
        FILE* pf = fopen("RS4_FINGERPRINT/puzzle_solutions.csv", "r");
        if (pf) {
            char ln[512];
            while (fgets(ln, sizeof(ln), pf)) {
                if (ln[0] == '#' || ln[0] == '\n') continue;
                std::vector<std::string> parts;
                std::string cur;
                for (char* p = ln; *p && *p != '\n' && *p != '\r'; p++) {
                    if (*p == ',') { parts.push_back(cur); cur.clear(); }
                    else cur += *p;
                }
                parts.push_back(cur);
                if (parts.size() >= 3) {
                    std::string addr = parts[1];
                    while (!addr.empty() && (addr.front()==' '||addr.front()=='"'))
                        addr = addr.substr(1);
                    while (!addr.empty() && (addr.back()==' '||addr.back()=='"'))
                        addr.pop_back();
                    std::string hex = parts[2];
                    while (!hex.empty() && (hex.front()==' '||hex.front()=='"'))
                        hex = hex.substr(1);
                    while (!hex.empty() && (hex.back()==' '||hex.back()=='"'))
                        hex.pop_back();
                    if (!addr.empty() && hex.size() <= 64)
                        addr_to_d[addr] = hex;
                }
            }
            fclose(pf);
        }
    }

    // ── Batch tx detection (shared txid between target and group) ──────────
    showMsg(BWHITE, "Rilevamento batch tx...");
    std::string batch_txid;
    {
        std::set<std::string> target_txids;
        for (const auto& sig : target_sigs)
            if (!sig.txid.empty()) target_txids.insert(sig.txid);

        std::map<std::string,int> shared;
        for (const auto& gsigs : group_sigs_all) {
            std::set<std::string> seen;
            for (const auto& sig : gsigs) {
                if (!sig.txid.empty() && target_txids.count(sig.txid)
                    && !seen.count(sig.txid)) {
                    shared[sig.txid]++;
                    seen.insert(sig.txid);
                }
            }
        }
        int best = 0;
        for (const auto& kv : shared)
            if (kv.second > best) { best = kv.second; batch_txid = kv.first; }
    }

    // ── Batch Z pre-computation ──────────────────────────────────────────
    std::map<int,std::string> batch_z_map;
    if (!batch_txid.empty()) {
        showMsg(BWHITE, "Calcolo Z batch per tutti gli input...");
        blockchain_init();
        CURL* zcurl = curl_easy_init();
        std::string batch_rawtx = query_rawtx_hex(batch_txid, zcurl);
        if (!batch_rawtx.empty())
            batch_z_map = compute_z_all_inputs(batch_rawtx, 0x01, zcurl);
        if (zcurl) curl_easy_cleanup(zcurl);
        blockchain_cleanup();
        char zmsg[80];
        snprintf(zmsg, sizeof(zmsg), "Z batch: %d input calcolati",
                 (int)batch_z_map.size());
        showMsg(BWHITE, zmsg);
    }

    // ── K-sequence analysis (Strada K) ────────────────────────────────────
    showMsg(BWHITE, "Analisi sequenza nonce k...");
    NonceSeqResult nsr;
    nsr.batch_txid = batch_txid;
    {
        // Find target's sig in batch tx
        KSeqEntry target_kse;
        target_kse.address = target;
        for (const auto& sig : target_sigs) {
            if (!batch_txid.empty() && sig.txid == batch_txid) {
                target_kse.input_idx = sig.input_idx;
                target_kse.r_hex     = sig.r;
                target_kse.s_hex     = sig.s;
                target_kse.z_hex     = sig.z;
                target_kse.pubkey    = sig.pubkey;
                break;
            }
        }
        // If no batch txid, use first target sig
        if (target_kse.r_hex.empty() && !target_sigs.empty()) {
            const auto& sig = target_sigs[0];
            target_kse.input_idx = sig.input_idx;
            target_kse.r_hex     = sig.r;
            target_kse.s_hex     = sig.s;
            target_kse.z_hex     = sig.z;
            target_kse.pubkey    = sig.pubkey;
        }
        // Fill missing z from batch Z map
        if (target_kse.z_hex.empty() && !batch_z_map.empty()) {
            auto zit = batch_z_map.find(target_kse.input_idx);
            if (zit != batch_z_map.end()) target_kse.z_hex = zit->second;
        }

        // Build entries for solved group addresses
        std::vector<KSeqEntry> entries;
        for (int i = 0; i < (int)group_addrs.size(); i++) {
            auto dit = addr_to_d.find(group_addrs[i]);
            if (dit == addr_to_d.end()) continue;   // d unknown → skip

            const auto& gsigs = group_sigs_all[i];
            for (const auto& sig : gsigs) {
                // Prefer sig from batch tx; fall back to first available
                bool is_batch = (!batch_txid.empty() && sig.txid == batch_txid);
                bool is_first = (entries.empty() || entries.back().address != group_addrs[i]);
                if (!is_batch && !is_first) continue;

                KSeqEntry e;
                e.address   = group_addrs[i];
                e.input_idx = is_batch ? sig.input_idx : (int)entries.size();
                e.r_hex     = sig.r;
                e.s_hex     = sig.s;
                e.z_hex     = sig.z;
                e.d_hex     = dit->second;
                e.pubkey    = sig.pubkey;
                // Fill missing z from batch Z map
                if (e.z_hex.empty() && !batch_z_map.empty()) {
                    auto zit = batch_z_map.find(e.input_idx);
                    if (zit != batch_z_map.end()) e.z_hex = zit->second;
                }
                entries.push_back(e);
                if (is_batch) break;   // found the right one
            }
        }

        if (!entries.empty() && !target_kse.r_hex.empty())
            nsr = analyze_nonce_sequence(entries, target_kse);
        nsr.batch_txid = batch_txid;  // restore (may be overwritten)
    }

    // ── Pre-compute similarities ───────────────────────────────────────────
    struct GSim { int idx; int sim; bool confirms; };
    std::vector<GSim> gsims;
    int confirm_count = 0;
    for (int i = 0; i < (int)group_fps.size(); i++) {
        FingerprintDiff diff = compare_fingerprints(target_fp, group_fps[i]);
        bool confirms = (diff.similarity >= 70 &&
                         group_fps[i].wallet_label == target_fp.wallet_label);
        if (confirms) confirm_count++;
        gsims.push_back({i, diff.similarity, confirms});
    }
    std::sort(gsims.begin(), gsims.end(),
              [](const GSim& a, const GSim& b){ return a.sim > b.sim; });

    // ── Cross-group WEAK_R stats (Sezione 4 — Strada C) ───────────────────
    int grp_weak_r_count = 0;
    double grp_avg_zero_bits = 0.0;
    for (const auto& gfp : group_fps) {
        if (gfp.weak_r_count > 0) grp_weak_r_count++;
        grp_avg_zero_bits += gfp.avg_r_leading_zero_bits;
    }
    if (!group_fps.empty()) grp_avg_zero_bits /= (double)group_fps.size();

    // ── Salvataggio AUTHOR (cluster target + confirmers) ──────────────────
    showMsg(BWHITE, "Salvataggio AUTHOR...");
    std::string author_file;
    {
        std::vector<AddressFingerprint> all_fps;
        all_fps.push_back(target_fp);
        for (const auto& gfp : group_fps) all_fps.push_back(gfp);

        std::vector<int> cluster; cluster.push_back(0);
        for (int i = 0; i < (int)group_fps.size(); i++) {
            FingerprintDiff diff = compare_fingerprints(target_fp, group_fps[i]);
            if (diff.similarity >= 70) cluster.push_back(i + 1);
        }
        if ((int)cluster.size() >= 2) {
            std::vector<std::vector<int>> clusters = {cluster};
            auto saved = save_author_files(all_fps, clusters);
            if (!saved.empty()) {
                author_file = saved[0];
                size_t sl = author_file.rfind('/');
                if (sl != std::string::npos) author_file = author_file.substr(sl + 1);
            }
        }
    }

    // ══════════════════════════════════════════════════════════════════════
    // Display — right of MENU/STRUMENTI boxes
    // ══════════════════════════════════════════════════════════════════════
    // Clear right panel area (60 rows from menu row)
    {
        int mr = g_menuBoxRow.load();
        for (int r = mr; r < mr + 60; r++)
            printf("\033[%d;%dH%*s", r, dispCol, IW + 2, "");
    }
    // Clear ALL rows of the Passo-2 prompt (from startRow down to menu top)
    {
        int mr = g_menuBoxRow.load();
        for (int r = startRow; r < mr; r++)
            printf("\033[%d;1H\033[2K", r);
    }

    // Collect all display lines into buffer for scrollable rendering
    g_fp_lines.clear();
    g_fp_collecting = true;

    // Switch boxCol to right-panel column; row starts at menu row
    boxCol = dispCol;
    int row = g_menuBoxRow.load();

    // Title
    {
        std::string addr_t = target;
        if ((int)addr_t.size() > 34) addr_t = addr_t.substr(0, 31) + "...";
        char t[128]; snprintf(t, sizeof(t), " ANALISI TARGET: %s ", addr_t.c_str());
        fp_draw_box(row, boxCol, IW, t, BCYAN);
    }

    // ── [1] FINGERPRINT TARGET ─────────────────────────────────────────────
    fp_data_row(row, boxCol, IW, " [1] FINGERPRINT TARGET", BYELLOW, BCYAN);
    {
        char buf[IW + 1];
        const char* wc = (target_fp.confidence >= 70) ? BGREEN :
                         (target_fp.confidence >= 40) ? BYELLOW : BRED;
        snprintf(buf, sizeof(buf), "  WALLET  %-28.28s  conf: %d%%",
                 target_fp.wallet_label.c_str(), target_fp.confidence);
        fp_data_row(row, boxCol, IW, buf, wc, BCYAN);

        snprintf(buf, sizeof(buf), "  NONCE   %-28.28s",
                 target_fp.nonce_method.c_str());
        fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);

        int v1pct = target_fp.tx_count > 0
                    ? target_fp.version1_count * 100 / target_fp.tx_count : 0;
        int ltpct = target_fp.tx_count > 0
                    ? target_fp.locktime_zero_count * 100 / target_fp.tx_count : 0;
        snprintf(buf, sizeof(buf),
                 "  TX: %d  SIG: %d  V1: %d%%  LOCK0: %d%%  WEAK_R: %d  VIOL: %d",
                 target_fp.tx_count, target_fp.sig_count,
                 v1pct, ltpct,
                 target_fp.weak_r_count, target_fp.low_s_violations);
        fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
    }
    fp_sep(row, boxCol, IW, BCYAN);

    // ── [1b] GRUPPO DI CONFRONTO ───────────────────────────────────────────
    if (!group_fps.empty()) {
        char hdr[IW + 1];
        snprintf(hdr, sizeof(hdr), " [1b] GRUPPO DI CONFRONTO (%d indirizzi)",
                 (int)group_fps.size());
        fp_data_row(row, boxCol, IW, hdr, BYELLOW, BCYAN);

        int shown = 0;
        for (const auto& gs : gsims) {
            if (shown >= 12) {
                snprintf(hdr, sizeof(hdr), "  ... e altri %d indirizzi",
                         (int)gsims.size() - shown);
                fp_data_row(row, boxCol, IW, hdr, BWHITE, BCYAN);
                break;
            }
            const auto& gfp = group_fps[gs.idx];
            std::string as = gfp.address;
            if ((int)as.size() > 16) as = as.substr(0, 13) + "...";
            char buf[IW + 1];
            snprintf(buf, sizeof(buf), "  %-16s  sim=%3d%%  %-20.20s  %s",
                     as.c_str(), gs.sim,
                     gfp.wallet_label.c_str(),
                     gs.confirms ? "\xE2\x9C\x93 conferma" : "\xE2\x9C\x97 diverge");
            const char* cc = (gs.sim >= 70) ? BGREEN
                           : (gs.sim >= 40) ? BYELLOW : BRED;
            fp_data_row(row, boxCol, IW, buf, cc, BCYAN);
            shown++;
        }
        {
            int g = (int)group_fps.size();
            const char* conf_c = (confirm_count * 10 >= g * 7) ? BGREEN
                               : (confirm_count * 10 >= g * 4) ? BYELLOW : BRED;
            const char* conf_s = (confirm_count * 10 >= g * 7) ? "ALTA"
                               : (confirm_count * 10 >= g * 4) ? "MEDIA" : "BASSA";
            snprintf(hdr, sizeof(hdr), "  Conferma wallet type: %d/%d  \xe2\x86\x92  %s confidenza",
                     confirm_count, g, conf_s);
            fp_data_row(row, boxCol, IW, hdr, conf_c, BCYAN);
        }
        fp_sep(row, boxCol, IW, BCYAN);
    }

    // ── [2] ECDSA CONSTRAINTS ──────────────────────────────────────────────
    fp_data_row(row, boxCol, IW, " [2] ECDSA CONSTRAINTS \xe2\x80\x94 FIRME TARGET", BYELLOW, BCYAN);
    if (rcr.weak_r_count == 0) {
        fp_data_row(row, boxCol, IW,
                    "  Nessun bias WEAK_R rilevato nelle firme", BWHITE, BCYAN);
    } else {
        int shown = 0;
        for (const auto& sc : rcr.constraints) {
            if (sc.type == "NONE") continue;
            if (shown >= 4) {
                char buf[IW + 1];
                snprintf(buf, sizeof(buf), "  ... e altre %d firme WEAK_R",
                         rcr.weak_r_count - shown);
                fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
                break;
            }
            char buf[IW + 1];
            snprintf(buf, sizeof(buf),
                     "  tx:%.8s #%d  r_zero=%2d bit  [%s]",
                     sc.txid.c_str(), sc.input_idx,
                     sc.r_zero_bits, sc.type.c_str());
            fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);

            // Show candidates (first 32 chars + "...")
            const char* ok1 = sc.cand1_ok ? " \xe2\x9c\x93OK" : "";
            const char* ok2 = sc.cand2_ok ? " \xe2\x9c\x93OK" : "";
            snprintf(buf, sizeof(buf), "    k=r  d: %.32s...%s",
                     sc.d_cand1.c_str(), ok1);
            fp_data_row(row, boxCol, IW, buf,
                        sc.cand1_ok ? BGREEN : BWHITE, BCYAN);
            snprintf(buf, sizeof(buf), "    k=-r d: %.32s...%s",
                     sc.d_cand2.c_str(), ok2);
            fp_data_row(row, boxCol, IW, buf,
                        sc.cand2_ok ? BGREEN : BWHITE, BCYAN);
            shown++;
        }
        char buf[IW + 1];
        if (!rcr.verified_candidates.empty()) {
            snprintf(buf, sizeof(buf),
                     "  \xe2\x86\x92 CHIAVE TROVATA: %d candidati verificati vs pubkey!",
                     (int)rcr.verified_candidates.size());
            fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
        } else {
            snprintf(buf, sizeof(buf),
                     "  \xe2\x86\x92 %d firme WEAK_R \xe2\x86\x92 %d candidati d da verificare",
                     rcr.weak_r_count, rcr.weak_r_count * 2);
            fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
        }
    }
    fp_sep(row, boxCol, IW, BCYAN);

    // ── [3] ANALISI NONCE CREATORE (k-sequence + d-sequence) ──────────────
    fp_data_row(row, boxCol, IW,
                " [3] ANALISI NONCE CREATORE", BYELLOW, BCYAN);
    {
        char buf[IW + 1];
        // Batch tx
        if (!nsr.batch_txid.empty()) {
            snprintf(buf, sizeof(buf), "  Batch tx: %.32s...  condivisa con gruppo",
                     nsr.batch_txid.c_str());
            fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
        } else {
            fp_data_row(row, boxCol, IW,
                        "  Batch tx: non rilevata (inserisci indirizzi dalla stessa tx)",
                        BYELLOW, BCYAN);
        }

        // K sequence status
        if (nsr.pattern == "NO_DATA" || nsr.k_count == 0) {
            snprintf(buf, sizeof(buf),
                     "  Nonce k: 0 calcolabili (puzzle_solutions.csv o z mancante)");
            fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
        } else {
            snprintf(buf, sizeof(buf),
                     "  Nonce k: %d calcolati da puzzle risolti", nsr.k_count);
            fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);

            // Show k sample
            for (int ki = 0; ki < (int)nsr.k_sample.size(); ki++) {
                snprintf(buf, sizeof(buf), "    k[%d]: 0x%.32s...", ki,
                         nsr.k_sample[ki].c_str());
                fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
            }
            if (nsr.k_count > (int)nsr.k_sample.size()) {
                snprintf(buf, sizeof(buf), "    ... e altri %d nonce",
                         nsr.k_count - (int)nsr.k_sample.size());
                fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
            }

            // Nonce reuse in k sequence
            if (nsr.nonce_reuse_count > 0) {
                snprintf(buf, sizeof(buf),
                         "  !!! NONCE REUSE: %d k duplicati nella sequenza",
                         nsr.nonce_reuse_count);
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            }

            // Pattern result
            if (nsr.found) {
                snprintf(buf, sizeof(buf),
                         "  Pattern k: %s TROVATO \xe2\x86\x92 predizione attiva",
                         nsr.pattern.c_str());
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                if (nsr.pattern == "SEQUENTIAL") {
                    snprintf(buf, sizeof(buf), "    passo:  0x%.24s...", nsr.step_hex.c_str());
                    fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
                } else if (nsr.pattern == "LCG") {
                    snprintf(buf, sizeof(buf), "    LCG a=0x%.12s...  b=0x%.12s...",
                             nsr.lcg_a_hex.c_str(), nsr.lcg_b_hex.c_str());
                    fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
                }
                snprintf(buf, sizeof(buf), "  k TARGET: 0x%.32s...", nsr.k_pred_hex.c_str());
                fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
                if (!nsr.d_pred_hex.empty()) {
                    const char* dc = nsr.d_verified ? BGREEN : BRED;
                    const char* vs = nsr.d_verified ? " \xe2\x9c\x93 VERIFICATO vs pubkey" : " ✗ NON corrisponde a pubkey";
                    snprintf(buf, sizeof(buf), "  d TARGET: 0x%.32s...%s",
                             nsr.d_pred_hex.c_str(), vs);
                    fp_data_row(row, boxCol, IW, buf, dc, BCYAN);
                }
            } else {
                fp_data_row(row, boxCol, IW,
                            "  Pattern k: SEQUENTIAL \xe2\x86\x92 no",
                            BWHITE, BCYAN);
                fp_data_row(row, boxCol, IW,
                            "  Pattern k: LCG \xe2\x86\x92 no",
                            BWHITE, BCYAN);
                fp_data_row(row, boxCol, IW,
                            ("  " + nsr.note).c_str(), BWHITE, BCYAN);
            }

            // ── Bit-pattern analysis on k values ────────────────────────
            fp_data_row(row, boxCol, IW,
                        "  [\xe2\x80\x94 Bit pattern k (AND/XOR/entropy) \xe2\x80\x94]",
                        BYELLOW, BCYAN);

            if (nsr.k_common_prefix) {
                snprintf(buf, sizeof(buf),
                         "  !!! PREFISSO COMUNE: 0x%s (%d bit fissi)",
                         nsr.k_prefix_hex.c_str(), nsr.k_prefix_bits);
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
                snprintf(buf, sizeof(buf),
                         "      PRNG troncato — range k effettivo: 2^%d",
                         256 - nsr.k_prefix_bits);
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  Prefisso AND comune: no (k indipendenti)",
                            BWHITE, BCYAN);
            }

            if (nsr.k_xor_constant) {
                snprintf(buf, sizeof(buf),
                         "  !!! XOR COSTANTE: k[i] XOR k[i+1] = 0x%.16s...",
                         nsr.k_xor_hex.c_str());
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
                fp_data_row(row, boxCol, IW,
                            "      XorShift PRNG rilevato",
                            BRED, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  XOR consecutivo: no pattern fisso",
                            BWHITE, BCYAN);
            }

            snprintf(buf, sizeof(buf),
                     "  Entropia low32: %.1f bit  (atteso ~%.1f per %d k)",
                     nsr.k_low32_entropy,
                     log2(std::max(1, nsr.k_count)) < 32.0 ? log2(std::max(1, nsr.k_count)) : 32.0,
                     nsr.k_count);
            fp_data_row(row, boxCol, IW, buf,
                        nsr.k_low32_biased ? BRED : BWHITE, BCYAN);
            if (nsr.k_low32_biased) {
                fp_data_row(row, boxCol, IW,
                            "  !!! BIAS bit bassi — PRNG a output troncato",
                            BRED, BCYAN);
            }

            snprintf(buf, sizeof(buf), "  Bit effettivi k: %d / 256",
                     nsr.k_effective_bits);
            fp_data_row(row, boxCol, IW, buf,
                        nsr.k_effective_bits < 200 ? BRED : BWHITE, BCYAN);

            // ── R-value group pattern ───────────────────────────────────
            fp_data_row(row, boxCol, IW,
                        "  [\xe2\x80\x94 R-value pattern batch \xe2\x80\x94]",
                        BYELLOW, BCYAN);

            if (nsr.r_dup_count > 0) {
                snprintf(buf, sizeof(buf),
                         "  !!! R DUPLICATI: %d nel batch \xe2\x86\x92 NONCE REUSE IMMEDIATO",
                         nsr.r_dup_count);
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  R duplicati: nessuno",
                            BWHITE, BCYAN);
            }

            if (nsr.r_high32_fixed) {
                snprintf(buf, sizeof(buf),
                         "  !!! r>>224 FISSO: 0x%s per tutti — PRNG a 32 bit",
                         nsr.r_high32_hex.c_str());
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  r>>224: variabile (nessun prefisso fisso)",
                            BWHITE, BCYAN);
            }

            if (nsr.r_low_byte_seq) {
                fp_data_row(row, boxCol, IW,
                            "  !!! BYTE BASSO R SEQUENZIALE \xe2\x86\x92 nonce incrementale",
                            BRED, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  Byte basso R: non sequenziale",
                            BWHITE, BCYAN);
            }
        }

        // --- Analisi d-sequence (Strada A) come check supplementare ---
        fp_data_row(row, boxCol, IW,
                    "  [\xe2\x80\x94 Strada A: analisi sequenza d (chiavi private) \xe2\x80\x94]",
                    BYELLOW, BCYAN);
        if (pp.type == "NO_FILE") {
            fp_data_row(row, boxCol, IW,
                        "  puzzle_solutions.csv assente \xe2\x80\x94 crea: puzzle_num,address,privkey_hex",
                        BWHITE, BCYAN);
        } else if (pp.type == "FEW_KEYS") {
            snprintf(buf, sizeof(buf), "  %d chiavi — servono >=3 per test PRNG su d",
                     pp.num_known);
            fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
        } else {
            snprintf(buf, sizeof(buf), "  %d chiavi d note — test: ARITH/LCG/RATIO/SHA256/BIP32/MT",
                     pp.num_known);
            fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);
            if (pp.found) {
                snprintf(buf, sizeof(buf), "  Pattern d: %s TROVATO",
                         pp.type.c_str());
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                // Show details per type
                if (pp.type == "SHA256_CHAIN") {
                    snprintf(buf, sizeof(buf), "    variante: %s",
                             pp.sha_variant.c_str());
                    fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                } else if (pp.type == "RATIO") {
                    snprintf(buf, sizeof(buf), "    rapporto: 0x%.24s...",
                             pp.ratio_hex.c_str());
                    fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                } else if (pp.type == "BIP32_SEQ") {
                    snprintf(buf, sizeof(buf), "    path: %s<puzzle_num>",
                             pp.bip32_path_prefix.c_str());
                    fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                } else if (pp.type == "MT19937") {
                    fp_data_row(row, boxCol, IW,
                                "    stato PRNG parzialmente ricostruito",
                                BGREEN, BCYAN);
                }
                snprintf(buf, sizeof(buf), "  %s", pp.note.c_str());
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  Pattern d: nessuno (tutti i test negativi)", BWHITE, BCYAN);
            }
        }
    }
    fp_sep(row, boxCol, IW, BCYAN);

    // ── [4] STRADA C — WEAK_R CROSS-GROUP ─────────────────────────────────
    fp_data_row(row, boxCol, IW,
                " [4] STRADA C \xe2\x80\x94 WEAK_R CROSS-GROUP", BYELLOW, BCYAN);
    {
        char buf[IW + 1];
        snprintf(buf, sizeof(buf),
                 "  Target: %d firme WEAK_R  (max: %d zero bit  avg_r: %.1f bit)",
                 rcr.weak_r_count, rcr.max_zero_bits,
                 target_fp.avg_r_leading_zero_bits);
        fp_data_row(row, boxCol, IW, buf,
                    rcr.weak_r_count > 0 ? BRED : BWHITE, BCYAN);

        if (!group_fps.empty()) {
            snprintf(buf, sizeof(buf),
                     "  Gruppo: %d/%d indirizzi mostrano WEAK_R  (avg_zero: %.1f bit)",
                     grp_weak_r_count, (int)group_fps.size(), grp_avg_zero_bits);
            const char* gc = (grp_weak_r_count * 2 >= (int)group_fps.size())
                             ? BGREEN : BYELLOW;
            fp_data_row(row, boxCol, IW, buf, gc, BCYAN);

            if (rcr.weak_r_count > 0 && grp_weak_r_count > 0) {
                snprintf(buf, sizeof(buf),
                         "  \xe2\x9c\x93 PATTERN CONFERMATO: target + %d addr del gruppo con WEAK_R",
                         grp_weak_r_count);
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
                fp_data_row(row, boxCol, IW,
                            "  Stesso generatore nonce anomalo \xe2\x80\x94 altamente probabile",
                            BGREEN, BCYAN);
            } else if (rcr.weak_r_count > 0) {
                fp_data_row(row, boxCol, IW,
                            "  Target ha WEAK_R, gruppo no \xe2\x80\x94 anomalia isolata",
                            BYELLOW, BCYAN);
            } else {
                fp_data_row(row, boxCol, IW,
                            "  Nessun WEAK_R nel target \xe2\x80\x94 analisi cross non applicabile",
                            BWHITE, BCYAN);
            }
        } else {
            fp_data_row(row, boxCol, IW,
                        "  Nessun indirizzo di confronto fornito",
                        BWHITE, BCYAN);
        }
    }
    fp_sep(row, boxCol, IW, BCYAN);

    // ── [5] STIMA FINALE + RANGE PER LIGHTSPEED ───────────────────────────
    fp_data_row(row, boxCol, IW, " [5] STIMA FINALE \xe2\x80\x94 RANGE PER LIGHTSPEED", BYELLOW, BCYAN);
    {
        char buf[IW + 1];

        // K-sequence result (massima priorità)
        if (nsr.found && nsr.d_verified) {
            fp_data_row(row, boxCol, IW,
                        "  \xe2\x9c\x93 CHIAVE TROVATA via analisi sequenza nonce",
                        BGREEN, BCYAN);
            snprintf(buf, sizeof(buf), "  d TARGET: %s", nsr.d_pred_hex.c_str());
            fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
            fp_data_row(row, boxCol, IW,
                        "  Lightspeed: non necessario \xe2\x80\x94 chiave verificata",
                        BWHITE, BCYAN);
        } else if (nsr.found && !nsr.d_pred_hex.empty()) {
            fp_data_row(row, boxCol, IW,
                        "  k predetto ma d NON verificato vs pubkey \xe2\x80\x94 controlla z",
                        BRED, BCYAN);
            snprintf(buf, sizeof(buf), "  d candidato: 0x%.32s...", nsr.d_pred_hex.c_str());
            fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
        } else {
            // Wallet-type estimate
            const char* wallet_est = "2^256  (nessun bias noto)";
            if (target_fp.wallet_label == "ANDROID_SECURERANDOM_BUG")
                wallet_est = "~2^32  (seed Android PRNG)";
            else if (target_fp.wallet_label == "BITCOIN_CORE_MODERN")
                wallet_est = "2^256  (RFC6979 confermato)";
            else if (target_fp.wallet_label == "WEAK_NONCE_GENERATOR")
                wallet_est = "variabile (nonce debole)";
            snprintf(buf, sizeof(buf), "  Post-wallet :  %s", wallet_est);
            fp_data_row(row, boxCol, IW, buf, BWHITE, BCYAN);

            // Sequenza nonce: pattern o bit analysis
            if (nsr.k_count > 0) {
                if (nsr.k_common_prefix) {
                    snprintf(buf, sizeof(buf),
                             "  Bit k      :  %d bit fissi — range ridotto a 2^%d",
                             nsr.k_prefix_bits, 256 - nsr.k_prefix_bits);
                    fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
                } else if (nsr.k_xor_constant) {
                    fp_data_row(row, boxCol, IW,
                                "  Bit k      :  XOR costante — XorShift PRNG",
                                BRED, BCYAN);
                } else if (nsr.k_low32_biased) {
                    fp_data_row(row, boxCol, IW,
                                "  Bit k      :  bias low32 — PRNG troncato",
                                BRED, BCYAN);
                } else {
                    fp_data_row(row, boxCol, IW,
                                "  Sequenza k :  nessun pattern \xe2\x80\x94 range invariato",
                                BWHITE, BCYAN);
                }
            }

            // R-value findings
            if (nsr.r_dup_count > 0) {
                snprintf(buf, sizeof(buf),
                         "  R values   :  %d DUPLICATI nel batch — nonce reuse!",
                         nsr.r_dup_count);
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            }
            if (nsr.r_high32_fixed) {
                snprintf(buf, sizeof(buf),
                         "  R high32   :  FISSO 0x%s — PRNG a 32 bit mascherato",
                         nsr.r_high32_hex.c_str());
                fp_data_row(row, boxCol, IW, buf, BRED, BCYAN);
            }
            if (nsr.r_low_byte_seq) {
                fp_data_row(row, boxCol, IW,
                            "  R low byte :  SEQUENZIALE — nonce incrementale",
                            BRED, BCYAN);
            }

            // d-sequence pattern (Strada A)
            if (pp.found) {
                snprintf(buf, sizeof(buf),
                         "  Pattern d  :  %s \xe2\x80\x94 predizione d possibile",
                         pp.type.c_str());
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
            }

            // WEAK_R constraint
            if (!rcr.verified_candidates.empty()) {
                snprintf(buf, sizeof(buf),
                         "  WEAK_R     :  CHIAVE TROVATA (%d verificati)",
                         (int)rcr.verified_candidates.size());
                fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
            } else if (rcr.weak_r_count > 0) {
                snprintf(buf, sizeof(buf),
                         "  WEAK_R x%d :  %d candidati d \xe2\x80\x94 verifica vs pubkey",
                         rcr.weak_r_count, rcr.weak_r_count * 2);
                fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
            }

            // Lightspeed recommendation
            // Replace any "Kangaroo" mention with Lightspeed
            std::string rec = rcr.recommended;
            {
                size_t pos;
                while ((pos = rec.find("Kangaroo")) != std::string::npos)
                    rec.replace(pos, 8, "Lightspeed");
            }
            // If no constraints at all: suggest full range Lightspeed
            if (rcr.weak_r_count == 0 && nsr.k_count == 0 && !pp.found
                && !nsr.k_common_prefix && !nsr.k_xor_constant && !nsr.r_dup_count
                && !nsr.r_high32_fixed && !nsr.r_low_byte_seq)
                rec = "Lightspeed sul range completo del puzzle";
            snprintf(buf, sizeof(buf), "  Metodo     :  %s", rec.c_str());
            fp_data_row(row, boxCol, IW, buf, BYELLOW, BCYAN);
        }

        // AUTHOR file saved
        if (!author_file.empty()) {
            snprintf(buf, sizeof(buf), "  Cluster    :  %s", author_file.c_str());
            fp_data_row(row, boxCol, IW, buf, BGREEN, BCYAN);
        }
    }
    fp_bot(row, boxCol, IW, BCYAN);

    // Add any found private keys to the buffer
    if (nsr.d_verified && !nsr.d_pred_hex.empty()) {
        char line[128];
        snprintf(line, sizeof(line), " PRIVKEY (k-seq): %s", nsr.d_pred_hex.c_str());
        g_fp_lines.push_back({FPL_DATA, line, BGREEN, BCYAN});
    }
    for (const auto& dk : rcr.verified_candidates) {
        char line[128];
        snprintf(line, sizeof(line), " PRIVKEY (WEAK_R): %s", dk.c_str());
        g_fp_lines.push_back({FPL_DATA, line, BGREEN, BCYAN});
    }

    g_fp_collecting = false;

    // ── Scroll loop ────────────────────────────────────────────────────────
    int termH    = getTerminalHeight();
    int dispRow  = g_menuBoxRow.load();
    int vis_rows = std::max(8, termH - dispRow - 1);
    int total_lines = (int)g_fp_lines.size();
    int scroll_off  = 0;

    fp_render_page(dispRow, dispCol, IW, scroll_off, vis_rows);

    auto drawScrollInd = [&]() {
        int ind_row = dispRow + vis_rows;
        if (ind_row >= termH) ind_row = termH - 1;
        char ind[160];
        int shown_end = std::min(total_lines, scroll_off + vis_rows);
        snprintf(ind, sizeof(ind),
                 " \xe2\x86\x91\xe2\x86\x93 PgUp/PgDn scroll  [%d\xe2\x80\x93%d / %d]  ESC=esci ",
                 scroll_off + 1, shown_end, total_lines);
        printf("\033[%d;%dH" BWHITE "%-*s" RST, ind_row, dispCol, IW + 2, ind);
        fflush(stdout);
    };
    drawScrollInd();

    while (!g_killSwitch) {
        int c = readScrollKey();
        if (c == 27) break;
        int new_off = scroll_off;
        if      (c == 'u') new_off = std::max(0, scroll_off - 1);
        else if (c == 'd') new_off = std::min(std::max(0, total_lines - vis_rows), scroll_off + 1);
        else if (c == 'U') new_off = std::max(0, scroll_off - vis_rows);
        else if (c == 'D') new_off = std::min(std::max(0, total_lines - vis_rows), scroll_off + vis_rows);
        if (new_off != scroll_off) {
            scroll_off = new_off;
            fp_render_page(dispRow, dispCol, IW, scroll_off, vis_rows);
            drawScrollInd();
        }
    }

    // Clear right panel + indicator row
    {
        int mr = g_menuBoxRow.load();
        int ind_row = mr + vis_rows;
        if (ind_row < termH)
            printf("\033[%d;%dH%*s", ind_row, dispCol, IW + 2, "");
        for (int r = mr; r < mr + vis_rows; r++)
            printf("\033[%d;%dH%*s", r, dispCol, IW + 2, "");
    }
    clearGroupPanel(gpRow, gpCol, gpHeight);
    printf("\033[%d;1H\033[J", startRow); fflush(stdout);
}

// ============================================================================
// F4 FPRINT FFOUNDER — main loop
// ============================================================================
static void tui_fingerprint_loop() {
    fp_init_dirs();
    redrawToolsBoxF4();

    while (!g_killSwitch) {
        int ch = readToolsChoice();

        if (ch == 27) {
            // ESC = ABORT — esce dal programma
            disableRawMode();
            resetScrollRegion();
            printf("\033[?25h\033[0m\n");
            fflush(stdout);
            _exit(0);
        }

        if (ch == 0) continue;

        // I = SAVE AND QUIT — salva e riavvia
        if (ch == 'i') {
            disableRawMode();
            resetScrollRegion();
            printf("\033[?25h");
            fflush(stdout);
            g_running = false;
            std::vector<char*> args;
            for (int i = 0; i < g_argc; i++) args.push_back(g_argv[i]);
            args.push_back(nullptr);
            execv(g_argv[0], args.data());
            _exit(1);
        }

        switch (ch) {
            case 'a': fp_match_archive();   break;
            case 'b': fp_group_analysis();  break;
            default: break;
        }

        // Redraw tools box after returning from sub-function
        if (!g_killSwitch) redrawToolsBoxF4();
    }

    // Restore original STRUMENTI box
    int sc = 1 + g_marginLeft.load() - 6;
    drawDualColBox(g_toolsBoxRow.load(), sc, "STRUMENTI", TOOLS_LEFT, TOOLS_RIGHT, BOX_ROWS);
    fflush(stdout);
}

// ============================================================================
// STRUMENTI sub-loop (lettere A-J)
// ============================================================================
static void tui_strumenti_loop() {
    int ml = g_marginLeft.load();
    int startRow = g_fixedRows.load() + 2;

    // Dati caricati da DB SEARCH
    std::vector<AddressSet> loaded_addrs;

    while (!g_killSwitch) {
        int choice = readToolsChoice();

        if (choice == 27) {
            // ESC: torna al menu principale
            // Pulisci area scroll
            printf("\033[%d;1H\033[J", g_fixedRows.load() + 1);
            fflush(stdout);
            break;
        }

        if (choice == 0) continue;

        switch (choice) {
            case 'a': {
                // A = DB SEARCH: carica dati da complete_destination.xls e only_addresses.xls
                printf("\033[%d;1H\033[J", startRow);

                loaded_addrs.clear();

                // Carica complete_destination.xls
                auto addrs1 = read_xls_file("RS1_FILE_ADDRESSES/complete_destination.xls");
                for (auto& a : addrs1) loaded_addrs.push_back(std::move(a));

                // Carica only_addresses.xls
                auto addrs2 = read_xls_file("RS1_FILE_ADDRESSES/only_addresses.xls");
                for (auto& a : addrs2) loaded_addrs.push_back(std::move(a));

                // Mostra conteggio centrato
                {
                    char msg[256];
                    snprintf(msg, sizeof(msg), "n.%zu indirizzi caricati pronti alla ricerca",
                             loaded_addrs.size());
                    int totalW = 174;
                    int pad_m = (totalW - (int)strlen(msg)) / 2;
                    if (pad_m < 1) pad_m = 1;
                    printf("\033[%d;%dH" BGREEN "%s" RST, startRow, pad_m + ml, msg);
                    fflush(stdout);
                }
                break;
            }

            case 'b': {
                // B = ADDRESS SEARCH (non implementato)
                printf("\033[%d;1H\033[J", startRow);
                {
                    const char* msg = "ADDRESS SEARCH - non implementato";
                    int pad_m = (174 - (int)strlen(msg)) / 2;
                    if (pad_m < 1) pad_m = 1;
                    printf("\033[%d;%dH" BYELLOW "%s" RST, startRow, pad_m + ml, msg);
                    fflush(stdout);
                }
                break;
            }

            case 'd': {
                // D = OUTGOING TRANSACTION
                printf("\033[%d;1H\033[J", startRow);

                if (loaded_addrs.empty()) {
                    const char* msg = "Nessun indirizzo caricato. Premi prima A (DB SEARCH).";
                    int pad_m = (174 - (int)strlen(msg)) / 2;
                    if (pad_m < 1) pad_m = 1;
                    printf("\033[%d;%dH" BRED "%s" RST, startRow, pad_m + ml, msg);
                    fflush(stdout);
                    break;
                }

                // Crea directory output
                mkdir("RS1_FILE_ADDRESSES", 0777);
                mkdir("RS1_FILE_ADDRESSES/F4 OUTGOING TRANSACTION", 0777);

                blockchain_init();

                CURL* curl_handle = curl_easy_init();
                int total = (int)loaded_addrs.size();

                for (int i = 0; i < total && !g_killSwitch; i++) {
                    // Determina indirizzo da queryare
                    std::string addr;
                    if (!loaded_addrs[i].addr_compressed.empty())
                        addr = loaded_addrs[i].addr_compressed;
                    else if (!loaded_addrs[i].addr_uncompressed.empty())
                        addr = loaded_addrs[i].addr_uncompressed;
                    else
                        continue; // nessun indirizzo valido

                    // Query outgoing
                    auto txs = query_outgoing_txs(addr, curl_handle);

                    // Salva CSV
                    if (!txs.empty()) {
                        std::string csv_path = "RS1_FILE_ADDRESSES/F4 OUTGOING TRANSACTION/" + addr + ".csv";
                        FILE* fp = fopen(csv_path.c_str(), "w");
                        if (fp) {
                            fprintf(fp, "TXID,DATE,AMOUNT_BTC,DESTINATION_ADDRESS\n");
                            for (const auto& tx : txs) {
                                fprintf(fp, "%s,%s,%s,%s\n",
                                        tx.txid.c_str(),
                                        tx.date.c_str(),
                                        satoshi_to_btc(tx.value).c_str(),
                                        tx.dest_addr.c_str());
                            }
                            fclose(fp);
                        }
                    }

                    // Mostra progresso centrato
                    {
                        char prog_msg[256];
                        snprintf(prog_msg, sizeof(prog_msg), "Processato %d/%d indirizzi", i + 1, total);
                        int totalW = 174;
                        int pad_p = (totalW - (int)strlen(prog_msg)) / 2;
                        if (pad_p < 1) pad_p = 1;
                        printf("\033[%d;1H\033[2K", startRow);
                        printf("\033[%d;%dH" BWHITE "%s" RST, startRow, pad_p + ml, prog_msg);
                        fflush(stdout);
                    }

                    // Rate limiting: 200ms tra le query
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }

                if (curl_handle) curl_easy_cleanup(curl_handle);
                blockchain_cleanup();

                // Messaggio completamento
                {
                    printf("\033[%d;1H\033[2K", startRow);
                    const char* done_msg = "Operazione completata.";
                    int pad_d = (174 - (int)strlen(done_msg)) / 2;
                    if (pad_d < 1) pad_d = 1;
                    printf("\033[%d;%dH" BGREEN "%s" RST, startRow, pad_d + ml, done_msg);
                    fflush(stdout);
                    std::this_thread::sleep_for(std::chrono::seconds(3));
                    printf("\033[%d;1H\033[2K", startRow);
                    fflush(stdout);
                }
                break;
            }

            default:
                // Tasti non mappati: ignora
                break;
        }
    }
}

// ============================================================================
// Exit art - "GRAZIE!!!" in ASCII art
// ============================================================================
static void printExitArt() {
    int ml = g_marginLeft.load();
    int r = g_fixedRows.load() + 2;

    const char* grazie[] = {
        " \u2588\u2588\u2588\u2588\u2588\u2588\u2557 \u2588\u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557",
        "\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u255a\u2550\u2550\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2550\u2550\u255d\u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551",
        "\u2588\u2588\u2551  \u2588\u2588\u2588\u2557\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2551  \u2588\u2588\u2588\u2554\u255d \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2557  \u2588\u2588\u2551\u2588\u2588\u2551\u2588\u2588\u2551",
        "\u2588\u2588\u2551   \u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2557\u2588\u2588\u2554\u2550\u2550\u2588\u2588\u2551 \u2588\u2588\u2588\u2554\u255d  \u2588\u2588\u2551\u2588\u2588\u2554\u2550\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d",
        "\u255a\u2588\u2588\u2588\u2588\u2588\u2588\u2554\u255d\u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2551  \u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2551\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557\u2588\u2588\u2557",
        " \u255a\u2550\u2550\u2550\u2550\u2550\u255d \u255a\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u255d  \u255a\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u2550\u2550\u2550\u2550\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d\u255a\u2550\u255d"
    };

    // Center: art is ~51 chars wide, center in 174
    std::string pad(61, ' ');

    for (int i = 0; i < 6; i++) {
        printf("\033[%d;%dH" BGREEN "%s%s" RST "\n", r, 1 + ml, pad.c_str(), grazie[i]);
        r++;
    }

    // Show cursor and move below
    printf("\033[?25h");
    printf("\033[%d;%dH\n", r + 1, 1 + ml);
    fflush(stdout);
}

// ============================================================================
// Main TUI entry point
// ============================================================================
void tui_run(int argc, char* argv[]) {
    g_argc = argc;
    g_argv = argv;

    // Permessi file: mai bloccare (tutti i file creati saranno 777)
    umask(0);

    // Signal handlers
    signal(SIGWINCH, winchHandler);

    // Hide cursor
    printf("\033[?25l");
    fflush(stdout);

    clearScreen();
    recalcMargin();

    // Print banner
    int bannerRows = printBanner();

    // Start resize watcher
    std::thread resizeWatcher(resizeWatcherLoop);

    // Menu box below banner (1 gap row)
    g_menuBoxRow = bannerRows + 2;
    printMainMenuBox();

    // Calculate fixed rows: banner + gap(1) + menu box (10 rows)
    int menuBoxHeight = 9;
    g_fixedRows = bannerRows + 1 + menuBoxHeight;

    // Set scroll region
    setScrollRegion(g_fixedRows.load() + 1);

    // Main interactive loop
    enableRawMode();

    bool running = true;
    while (running) {
        int choice = readSilentChoice();

        // Kill switch
        if (choice == -99 && g_killSwitch) {
            emergencyMenuLoop();
            break;
        }

        if (choice < 0) continue;

        switch (choice) {
            case 1:   // F1: Inserimento Indirizzi
                tui_insert_addresses();
                break;

            case 2:   // F2: Secret to Public
                tui_secret_to_public();
                break;

            case 3:   // F3: ADDRESSES FFOUNDER
                showToolsBox();
                tui_ffounder_strumenti_loop();
                g_toolsVisible = false;
                restoreMainMenu();
                break;

            case 4:   // F4: FPRINT FFOUNDER
                showToolsBox();
                tui_fingerprint_loop();
                g_toolsVisible = false;
                restoreMainMenu();
                break;

            case 5:   // F5: EMPTY
                scrollPrint(BWHITE, "  F5 - EMPTY (non implementato)");
                break;

            case 8: {  // F8: Riavvia Programma
                disableRawMode();
                resetScrollRegion();
                printf("\033[?25h");
                fflush(stdout);
                g_running = false;
                resizeWatcher.join();
                std::vector<char*> args;
                for (int i = 0; i < argc; i++) args.push_back(argv[i]);
                args.push_back(nullptr);
                execv(argv[0], args.data());
                // If execv fails, exit
                fprintf(stderr, "  Errore riavvio programma\n");
                return;
            }

            case 9:   // F9: Kill Task
                scrollPrint(BRED, "  KILL TASK - Terminazione forzata...");
                running = false;
                break;

            case 0:   // F10: Esci
            case 10:  // 'q': Esci (alternativa)
                running = false;
                break;
        }
    }

    // Cleanup
    disableRawMode();
    g_running = false;
    resizeWatcher.join();

    resetScrollRegion();

    // Clear scroll area
    int clearRow = g_fixedRows.load() + 1;
    int ml = g_marginLeft.load();
    printf("\033[%d;%dH\033[J", clearRow, 1 + ml);
    fflush(stdout);

    // Print exit art
    printExitArt();
}
