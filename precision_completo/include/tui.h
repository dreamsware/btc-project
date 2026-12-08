#pragma once

// Inizializza e lancia la TUI (prende il controllo del terminale)
// argc/argv servono per execv (riavvio F4)
void tui_run(int argc, char* argv[]);

// Stato del menu (per comunicare con main.cu)
enum MenuAction {
    ACTION_NONE = 0,
    ACTION_QUIT,        // F10: esci
    ACTION_RESTART,     // F4: riavvia
    // Slots EMPTY per ora (F1-F3, F5)
    ACTION_SLOT_1,      // F1: EMPTY
    ACTION_SLOT_2,      // F2: EMPTY
    ACTION_SLOT_3,      // F3: EMPTY
    ACTION_SLOT_5,      // F5: EMPTY
};
