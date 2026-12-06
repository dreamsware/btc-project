#!/usr/bin/env python3
"""Generate RELAZIONE_BRUCITY.pdf — Brucity v4.5 Technical Report (updated)"""

from fpdf import FPDF

FONT_DIR = "/usr/share/fonts/truetype/dejavu/"

class Report(FPDF):
    def __init__(self):
        super().__init__()
        self.set_auto_page_break(auto=True, margin=25)
        # Register Unicode fonts
        self.add_font("DS", "", FONT_DIR + "DejaVuSans.ttf")
        self.add_font("DS", "B", FONT_DIR + "DejaVuSans-Bold.ttf")
        self.add_font("DS", "I", FONT_DIR + "DejaVuSans-Oblique.ttf")
        self.add_font("DS", "BI", FONT_DIR + "DejaVuSans-BoldOblique.ttf")
        self.add_font("DM", "", FONT_DIR + "DejaVuSansMono.ttf")
        self.add_font("DM", "B", FONT_DIR + "DejaVuSansMono-Bold.ttf")

    def header(self):
        pass

    def footer(self):
        self.set_y(-15)
        self.set_font("DS", "I", 8)
        self.set_text_color(100, 100, 100)
        self.cell(0, 10, f"Brucity v4.5 \u2014 Technical Report \u2014 February 2026   |   Pag. {self.page_no()}/{{nb}}", align="C")

    def section_title(self, num, title):
        self.set_font("DS", "B", 14)
        self.set_text_color(30, 60, 120)
        self.cell(0, 10, f"{num}. {title}", new_x="LMARGIN", new_y="NEXT")
        self.ln(1)

    def body_text(self, txt):
        self.set_font("DS", "", 10)
        self.set_text_color(30, 30, 30)
        self.multi_cell(0, 5.5, txt)
        self.ln(1)

    def bold_text(self, txt):
        self.set_font("DS", "B", 10)
        self.set_text_color(30, 30, 30)
        self.multi_cell(0, 5.5, txt)

    def spec_line(self, label, value):
        self.set_font("DS", "B", 10)
        self.set_text_color(30, 30, 30)
        self.cell(35, 6, label, new_x="END")
        self.set_font("DS", "", 10)
        self.cell(0, 6, value, new_x="LMARGIN", new_y="NEXT")

    def table_header(self, cols, widths):
        self.set_font("DS", "B", 9)
        self.set_fill_color(230, 235, 245)
        self.set_text_color(30, 30, 30)
        for i, col in enumerate(cols):
            self.cell(widths[i], 7, col, border=1, fill=True, align="C")
        self.ln()

    def table_row(self, cells, widths, bold_first=False):
        self.set_font("DS", "", 9)
        self.set_text_color(30, 30, 30)
        for i, cell in enumerate(cells):
            if i == 0 and bold_first:
                self.set_font("DS", "B", 9)
            else:
                self.set_font("DS", "", 9)
            self.cell(widths[i], 6.5, cell, border=1)
        self.ln()

    def pipeline_row(self, step, label, desc):
        self.set_font("DM", "B", 9)
        self.cell(8, 6, step, align="C")
        self.set_font("DS", "B", 9)
        self.cell(35, 6, label)
        self.set_font("DS", "", 9)
        self.cell(0, 6, desc, new_x="LMARGIN", new_y="NEXT")

    def pipeline_arrow(self):
        self.set_font("DS", "", 9)
        self.set_text_color(100, 130, 180)
        self.cell(8, 4, "", align="C")
        self.cell(5, 4, "\u2193")  # ↓
        self.ln()
        self.set_text_color(30, 30, 30)


def build_italian(pdf):
    # ── TITLE PAGE ──
    pdf.add_page()
    pdf.ln(15)
    pdf.set_font("DS", "B", 28)
    pdf.set_text_color(30, 60, 120)
    pdf.cell(0, 15, "BRUCITY v4.5", align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.set_font("DS", "", 13)
    pdf.set_text_color(80, 80, 80)
    pdf.cell(0, 8, "CUDA Bitcoin Vanity Address Finder — Relazione Tecnica", align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.ln(10)

    # ── 1. Cos'è Brucity ──
    pdf.section_title("1", "Cos'è Brucity")
    pdf.body_text(
        "Brucity è un software di ricerca ad alte prestazioni per indirizzi Bitcoin personalizzati "
        "(vanity address). Dato un prefisso o suffisso scelto dall'utente (es. 1PWo3JeB...), genera "
        "e verifica miliardi di chiavi private al secondo utilizzando GPU NVIDIA tramite CUDA, fino "
        "a trovare un indirizzo il cui formato Base58 corrisponda al pattern desiderato.\n\n"
        "È progettato per funzionare in modo continuativo con checkpoint automatico, supporto "
        "multi-GPU fino a 16 dispositivi, worker CPU ibridi, ed è ottimizzato per GPU Ampere "
        "(SM 86), Ada Lovelace (SM 89) e Blackwell (SM 100/120)."
    )

    # ── 2. Come Funziona ──
    pdf.section_title("2", "Come Funziona")
    pdf.body_text(
        "Il kernel CUDA opera sulla curva ellittica secp256k1 (standard Bitcoin). Per ogni chiave "
        "privata k, calcola il punto pubblico k·G, ne deriva l'indirizzo tramite la catena "
        "SHA-256 → RIPEMD-160 → Base58Check, e confronta il risultato con il target.\n\n"
        "Per massimizzare il throughput, Brucity usa un algoritmo a gruppi con inversione batch "
        "(Montgomery): per ogni gruppo di 1024 chiavi, calcola un solo punto centrale, poi ricava "
        "i restanti 1023 per addizione di offset precomputati — riducendo il costo per chiave di "
        "oltre 100×.\n\n"
        "L'endomorphismo GLV genera 3 varianti per punto senza moltiplicazioni extra; la simmetria "
        "EC (y negato) ne raddoppia il numero → 6 chiavi per punto. Un filtro rapido H160 a 8 byte "
        "in constant memory scarta il 99.999% dei candidati prima della conversione Base58."
    )

    # ── 3. Pipeline ──
    pdf.section_title("3", "Pipeline e Dettaglio del Calcolo")
    pdf.ln(2)

    pdf.pipeline_row("1.", "Punto Centrale", "k_center · G — una moltiplicazione scalare per 1024 chiavi")
    pdf.pipeline_arrow()
    pdf.pipeline_row("2.", "Offset ±i·G", "center ± table[i], i=1..512 — addizione affine batch")
    pdf.pipeline_arrow()
    pdf.pipeline_row("3.", "Endomorphismo GLV", "P → P, β·P, β²·P — triplica varianti a costo zero")
    pdf.pipeline_arrow()
    pdf.pipeline_row("4.", "Simmetria EC", "(x, y) → (x, −y) — raddoppia chiavi senza calcolo")
    pdf.pipeline_arrow()
    pdf.pipeline_row("5.", "Filtro H160", "8 byte constant memory — scarta ~99.999% candidati")
    pdf.pipeline_arrow()
    pdf.pipeline_row("6.", "Hash completo", "SHA-256 → RIPEMD-160 → Base58Check sui superstiti")
    pdf.pipeline_arrow()
    pdf.pipeline_row("7.", "Match finale", "confronto stringa prefisso/suffisso con indirizzo")

    pdf.ln(3)
    pdf.set_font("DS", "B", 10)
    pdf.set_text_color(30, 60, 120)
    pdf.cell(0, 7, "1024 × 6 = 6.144 chiavi/gruppo · 278.528 gruppi/batch · ~3.333 MKeys/s su RTX 3080",
             align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.set_text_color(30, 30, 30)
    pdf.ln(3)

    pdf.body_text(
        "Step 1 — Moltiplicazione scalare: per ogni gruppo viene calcolato un punto centrale "
        "C = (k + 512)·G tramite double-and-add su 256 bit. Questa è l'unica operazione costosa "
        "e viene eseguita una volta per 1024 chiavi. I 278.528 punti centrali vengono calcolati "
        "in parallelo sulla GPU."
    )
    pdf.body_text(
        "Step 2 — Offset precomputati: una tabella di 512 punti i·G (i=1..512) è precalcolata "
        "e caricata in constant memory GPU. Per ogni offset, si ricavano due chiavi: C + i·G e "
        "C − i·G (negando la coordinata y). L'inversione modulare necessaria per la conversione "
        "Jacobian→Affine viene ammortizzata sull'intero gruppo con il trucco di Montgomery "
        "(batch inversion): una sola inversione per 1024 punti."
    )
    pdf.body_text(
        "Step 3-4 — GLV + Simmetria: la curva secp256k1 ha un endomorfismo efficiente β tale che "
        "se P = (x, y) allora β·P = (β·x mod p, y) dove β è una radice cubica di 1 mod p. Questo "
        "dà 3 chiavi private distinte con la stessa x (a meno di segno). Combinando con la "
        "simmetria (x, −y), ogni punto produce 6 chiavi verificabili: k, λ·k, λ²·k e i rispettivi "
        "negati mod n."
    )
    pdf.body_text(
        "Step 5-7 — Filtro e hash: i primi 8 byte dell'hash RIPEMD-160 atteso vengono precaricati "
        "in constant memory GPU. Per ogni candidato si calcola solo SHA-256 + i primi 8 byte di "
        "RIPEMD-160: se non cadono nell'intervallo [H160_LOW, H160_HIGH] il candidato è scartato "
        "(early exit). Solo i superstiti (~0.001%) completano il RIPEMD-160 completo, la codifica "
        "Base58Check e il confronto stringa finale."
    )

    # ── 4. Specifiche Tecniche ──
    pdf.section_title("4", "Specifiche Tecniche")
    pdf.spec_line("Curva:", "secp256k1 (256 bit), ordine n ≈ 2²⁵⁶, standard Bitcoin/Ethereum")
    pdf.spec_line("Hash:", "SHA-256 → RIPEMD-160 → Base58Check (25 byte → 34 caratteri)")
    pdf.spec_line("Gruppo:", "1024 chiavi (GRP_SIZE), 512 offset precomputati in constant memory")
    pdf.spec_line("GPU:", "4 stream CUDA asincroni, fino a 278.528 gruppi/batch, multi-GPU fino a 16")
    pdf.spec_line("Checkpoint:", "binario ~1 KB, ogni 30s + Ctrl+C, resume automatico")
    pdf.spec_line("Architetture:", "SM 86 (Ampere), SM 89 (Ada Lovelace), SM 100/120 (Blackwell)")
    pdf.spec_line("Aritmetica:", "uint64_t[4] con PTX inline (mad.hi.cc, subc.u64) — branch-free")
    pdf.spec_line("Compilazione:", "--extra-device-vectorization + nvcc auto-detect multi-path")

    # ── 5. Ottimizzazioni v4.5 ──
    pdf.section_title("5", "Ottimizzazioni Chiave")
    pdf.ln(1)
    w = [65, 115]
    pdf.table_header(["Ottimizzazione", "Dettaglio"], w)
    opts = [
        ("Aritmetica 64-bit PTX", "uint64_t[4] con mad.hi.cc.u64 / madc.hi.cc.u64 — +26% vs 32-bit"),
        ("mod_sub branch-free", "PTX subc.u64 borrow mask + AND condizionale — zero warp divergence"),
        ("Vectorizzazione NVCC", "--extra-device-vectorization: load/store 128-bit raggruppati"),
        ("GLV Endomorphismo", "β, β² su secp256k1: 3 varianti/punto a costo zero (+200% effective)"),
        ("Simmetria EC", "(x, −y) raddoppia chiavi senza EC ops aggiuntive"),
        ("GRP_SIZE 1024", "1024 chiavi/thread: più throughput, meno overhead kernel launch"),
        ("Batch Inversion", "Montgomery: 1 inversione modulare per 1024 punti (vs 1024 inversioni)"),
        ("Warp-level Inversion", "Warp shuffle (__shfl_sync) — no shared memory, +12%"),
        ("SHA-256/RIPEMD LOP3", "lop3.b32 PTX: Ch/Maj/Xor3 in 1 istruzione (vs 3-4 istruzioni)"),
        ("Direct u256_64 Hash", "SHA-256 legge direttamente da u256_64, skip conversione byte (+5%)"),
        ("H160 Filter 8-byte", "Scarta 99.999% candidati prima di Base58Check"),
        ("Table Cache Disco", "512 punti (32 KB) su disco — avvio istantaneo senza ricalcolo"),
    ]
    for label, desc in opts:
        pdf.table_row([label, desc], w, bold_first=True)
    pdf.ln(3)

    # ── 6. Requisiti Minimi ──
    pdf.section_title("6", "Requisiti Minimi")
    pdf.spec_line("OS:", "Linux x86_64 (testato su Ubuntu 24.04 / kernel 6.x)")
    pdf.spec_line("GPU:", "NVIDIA con Compute Capability ≥ 8.6 (RTX 3060 o superiore)")
    pdf.spec_line("Driver:", "≥ 535.x (compatibile CUDA 12.x+)")
    pdf.spec_line("CUDA:", "≥ 12.0 (compilato con CUDA 13.1, runtime retrocompatibile)")
    pdf.spec_line("RAM:", "≥ 4 GB di sistema + ≥ 4 GB VRAM GPU")
    pdf.spec_line("CPU:", "qualsiasi x86_64; per CPU ibrido consigliati ≥ 4 core")
    pdf.spec_line("Disco:", "~50 MB (binario 10 MB + cache 32 KB + spazio per risultati)")

    # ── 7. Funzionalità ──
    pdf.section_title("7", "Funzionalità")
    pdf.ln(1)
    w2 = [40, 140]
    pdf.table_header(["Funzione", "Descrizione"], w2)
    feats = [
        ("Ricerca Prefisso", "Cerca indirizzi che iniziano con un pattern. Filtro H160 attivo per massima velocità."),
        ("Ricerca Suffisso", "Cerca indirizzi che terminano con un pattern. Filtro H160 bypassato — ~58× più lento."),
        ("Range di Ricerca", "Limita la ricerca a un intervallo START_KEY / END_KEY."),
        ("Modalità Random", "Partenza casuale + avanzamento incrementale. Ri-randomizzazione ogni ~1000 batch."),
        ("Checkpoint", "Salvataggio ogni 30s e al Ctrl+C. Al riavvio riprende da dove si era fermato (~1 KB)."),
        ("Cache Tabelle", "512 punti precomputati (32 KB) salvati su disco. Avvio istantaneo."),
        ("Multi-GPU", "Fino a 16 GPU in parallelo. Partizionamento automatico dello spazio chiavi."),
        ("CPU Ibrido", "Worker CPU opzionali (CPU_THREADS=N). ~270 KKeys/s per core, in parallelo con le GPU."),
        ("GLV Endomorphism", "Proprietà β di secp256k1: 3 varianti per punto a costo zero — triplica throughput."),
        ("Simmetria Punti", "Ogni punto ha simmetrico (x, −y). Raddoppia le chiavi verificate senza calcolo."),
    ]
    for label, desc in feats:
        pdf.table_row([label, desc], w2, bold_first=True)
    pdf.ln(3)

    # ── 8. Prestazioni Misurate ──
    pdf.section_title("8", "Prestazioni Misurate")
    pdf.ln(1)
    w3 = [50, 40, 90]
    pdf.table_header(["Worker", "Velocità", "Note"], w3)
    perfs = [
        ("GPU RTX 3080 (1×)", "3.333 MKeys/s", "68 SM, 278.528 gruppi/batch, GRP_SIZE=1024"),
        ("CPU core (1×)", "270 KKeys/s", "Ryzen 7 3800X, singolo thread"),
        ("GPU + 6 CPU", "~3.335 MKeys/s", "Contributo CPU: +0.05%"),
        ("Multi-GPU (2×)", "~6.600 MKeys/s", "Scalabilità quasi lineare"),
    ]
    for cells in perfs:
        pdf.table_row(list(cells), w3, bold_first=True)

    pdf.ln(3)
    pdf.body_text(
        "Benchmark eseguito il 24/02/2026 con prefisso '1PWo3JeB', modalità RANDOM, "
        "range 0x400000000000000000 → 0x7fffffffffffffffff. "
        "Velocità di picco: 3.333 MKeys/s. Media su 60 secondi: 3.234 MKeys/s. "
        "Chiavi controllate: 196,8 miliardi in 60 secondi."
    )

    # ── 9. Configurazione ──
    pdf.section_title("9", "Configurazione (config.txt)")
    pdf.ln(1)
    w4 = [55, 125]
    pdf.table_header(["Parametro", "Descrizione"], w4)
    cfgs = [
        ("ADDRESSES=1PWo3JeB", "Prefisso da cercare (oppure 'auto' per modo suffisso)"),
        ("SUFFIX=auto", "Suffisso da cercare (oppure 'auto' per modo prefisso)"),
        ("RANDOM=1", "0 = sequenziale, 1 = random start + incrementale"),
        ("START_KEY / END_KEY", "Range chiavi in esadecimale (opzionale)"),
        ("CPU_THREADS=6", "Thread CPU aggiuntivi (default: 0 = disabilitato)"),
    ]
    for cells in cfgs:
        pdf.table_row(list(cells), w4, bold_first=True)
    pdf.ln(3)

    # ── 10. Struttura del Progetto ──
    pdf.section_title("10", "Struttura del Progetto")
    pdf.ln(1)
    w5 = [65, 115]
    pdf.table_header(["File", "Descrizione"], w5)
    files = [
        ("brucity", "Binario CUDA compilato (eseguibile principale, ~10 MB fat binary)"),
        ("config.txt", "Configurazione runtime (prefisso, modalità, range, CPU)"),
        ("Makefile", "Build system — fat binary SM 86/89/100/120, nvcc auto-detect"),
        ("vanity_btc_ultra.cu", "Sorgente CUDA principale (~3.300 righe, kernel + host + multi-GPU)"),
        ("modular_arithmetic_64bit.cuh", "Aritmetica 256-bit con PTX inline (branch-free mod_sub)"),
        ("hash_functions_optimized.cuh", "SHA-256/RIPEMD-160 con LOP3 PTX (lop3.b32)"),
        ("hash_functions_direct_u256_64.cuh", "SHA-256 diretto su u256_64 (skip byte conversion)"),
        ("secp256k1_glv.cuh", "Endomorphismo GLV: costanti β, β², λ, λ², decomposizione"),
        ("secp256k1_core.cuh", "Operazioni EC: point add/double in coordinate Jacobiane"),
        ("secp256k1_optimized.cuh", "Montgomery ladder + windowed multiply (4-bit window)"),
        ("warp_primitives.cuh", "Batch inversion warp-level con __shfl_sync"),
        ("precomputed_tables.cuh", "Tabella 16 punti per windowed multiply"),
        ("header/config.h", "Parametri compilazione (batch size, max GPU, group size)"),
        ("brucity_addresses.csv", "Output: indirizzi trovati + chiave privata + WIF"),
        ("brucity_tables.cache", "Cache tabelle precomputate (32 KB, generato a runtime)"),
        ("brucity_checkpoint.dat", "Checkpoint di stato (~1 KB, generato a runtime)"),
    ]
    for cells in files:
        pdf.table_row(list(cells), w5, bold_first=True)


def build_english(pdf):
    # ── ENGLISH SECTION ──
    pdf.add_page()
    pdf.ln(15)
    pdf.set_font("DS", "B", 28)
    pdf.set_text_color(30, 60, 120)
    pdf.cell(0, 15, "BRUCITY v4.5", align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.set_font("DS", "", 13)
    pdf.set_text_color(80, 80, 80)
    pdf.cell(0, 8, "CUDA Bitcoin Vanity Address Finder — Technical Report", align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.ln(10)

    # ── 1. What is Brucity ──
    pdf.section_title("1", "What is Brucity")
    pdf.body_text(
        "Brucity is a high-performance search tool for custom Bitcoin addresses (vanity addresses). "
        "Given a user-chosen prefix or suffix (e.g. 1PWo3JeB...), it generates and verifies billions "
        "of private keys per second using NVIDIA GPUs via CUDA, until it finds an address whose "
        "Base58 format matches the desired pattern.\n\n"
        "It is designed for continuous operation with automatic checkpointing, multi-GPU support "
        "for up to 16 devices, hybrid CPU workers, and is optimized for Ampere (SM 86), Ada "
        "Lovelace (SM 89) and Blackwell (SM 100/120) GPU architectures."
    )

    # ── 2. How It Works ──
    pdf.section_title("2", "How It Works")
    pdf.body_text(
        "The CUDA kernel operates on the secp256k1 elliptic curve (Bitcoin standard). For each "
        "private key k, it computes the public point k*G, derives the Bitcoin address through the "
        "cryptographic chain SHA-256 -> RIPEMD-160 -> Base58Check, and compares the result against "
        "the target.\n\n"
        "To maximize throughput, Brucity uses a grouped algorithm with batch modular inversion "
        "(Montgomery): for each group of 1024 keys, it computes a single center point, then derives "
        "the remaining 1023 by simple addition of precomputed offsets — reducing per-key cost by "
        "over 100x.\n\n"
        "The GLV endomorphism yields 3 variants per point at no extra cost; EC point symmetry "
        "(negated y) doubles that number -> 6 keys per point. A fast 8-byte H160 filter in GPU "
        "constant memory discards 99.999% of candidates before Base58 conversion."
    )

    # ── 3. Pipeline ──
    pdf.section_title("3", "Computation Pipeline and Details")
    pdf.ln(2)

    pdf.pipeline_row("1.", "Center Point", "k_center * G — one scalar multiplication per 1024 keys")
    pdf.pipeline_arrow()
    pdf.pipeline_row("2.", "Offset +/-i*G", "center +/- table[i], i=1..512 — batch affine addition")
    pdf.pipeline_arrow()
    pdf.pipeline_row("3.", "GLV Endomorphism", "P -> P, beta*P, beta^2*P — triples variants at zero cost")
    pdf.pipeline_arrow()
    pdf.pipeline_row("4.", "EC Symmetry", "(x, y) -> (x, -y) — doubles keys with no computation")
    pdf.pipeline_arrow()
    pdf.pipeline_row("5.", "H160 Filter", "8-byte constant memory check — discards ~99.999%")
    pdf.pipeline_arrow()
    pdf.pipeline_row("6.", "Full Hash", "SHA-256 -> RIPEMD-160 -> Base58Check on survivors")
    pdf.pipeline_arrow()
    pdf.pipeline_row("7.", "Final Match", "prefix/suffix string comparison against address")

    pdf.ln(3)
    pdf.set_font("DS", "B", 10)
    pdf.set_text_color(30, 60, 120)
    pdf.cell(0, 7, "1024 x 6 = 6,144 keys/group * 278,528 groups/batch * ~3,333 MKeys/s on RTX 3080",
             align="C", new_x="LMARGIN", new_y="NEXT")
    pdf.set_text_color(30, 30, 30)
    pdf.ln(3)

    pdf.body_text(
        "Step 1 — Scalar multiplication: for each group a center point C = (k + 512)*G is computed "
        "via double-and-add over 256 bits. This is the only expensive operation and is performed "
        "once per 1024 keys. The 278,528 center points are computed in parallel on the GPU."
    )
    pdf.body_text(
        "Step 2 — Precomputed offsets: a table of 512 points i*G (i=1..512) is precomputed and "
        "loaded into GPU constant memory. For each offset, two keys are derived: C + i*G and "
        "C - i*G (by negating the y coordinate). The modular inversion needed for Jacobian->Affine "
        "conversion is amortized over the entire group using Montgomery's batch inversion trick: "
        "a single inversion for 1024 points."
    )
    pdf.body_text(
        "Steps 3-4 — GLV + Symmetry: secp256k1 has an efficient endomorphism beta such that if "
        "P = (x, y) then beta*P = (beta*x mod p, y) where beta is a cube root of 1 mod p. This "
        "yields 3 distinct private keys sharing the same x (up to sign). Combined with symmetry "
        "(x, -y), each point produces 6 verifiable keys: k, lambda*k, lambda^2*k and their "
        "respective negations mod n."
    )
    pdf.body_text(
        "Steps 5-7 — Filter and hash: the expected first 8 bytes of the RIPEMD-160 hash are "
        "preloaded into GPU constant memory. For each candidate only SHA-256 + the first 8 bytes "
        "of RIPEMD-160 are computed: if they fall outside [H160_LOW, H160_HIGH] the candidate is "
        "discarded (early exit). Only survivors (~0.001%) complete the full RIPEMD-160, Base58Check "
        "encoding and final string comparison."
    )

    # ── 4. Technical Specifications ──
    pdf.section_title("4", "Technical Specifications")
    pdf.spec_line("Curve:", "secp256k1 (256-bit), order n ~ 2^256, Bitcoin/Ethereum standard")
    pdf.spec_line("Hash:", "SHA-256 -> RIPEMD-160 -> Base58Check (25 bytes -> 34 characters)")
    pdf.spec_line("Group:", "1024 keys (GRP_SIZE), 512 precomputed offsets in constant memory")
    pdf.spec_line("GPU:", "4 async CUDA streams, up to 278,528 groups/batch, multi-GPU up to 16")
    pdf.spec_line("Checkpoint:", "binary ~1 KB, saved every 30s + on Ctrl+C, automatic resume")
    pdf.spec_line("Architectures:", "SM 86 (Ampere), SM 89 (Ada Lovelace), SM 100/120 (Blackwell)")
    pdf.spec_line("Arithmetic:", "uint64_t[4] with PTX inline (mad.hi.cc, subc.u64) — branch-free")
    pdf.spec_line("Compilation:", "--extra-device-vectorization + nvcc auto-detect multi-path")

    # ── 5. Key Optimizations ──
    pdf.section_title("5", "Key Optimizations")
    pdf.ln(1)
    w = [65, 115]
    pdf.table_header(["Optimization", "Detail"], w)
    opts = [
        ("64-bit PTX Arithmetic", "uint64_t[4] with mad.hi.cc.u64 / madc.hi.cc.u64 — +26% vs 32-bit"),
        ("Branch-free mod_sub", "PTX subc.u64 borrow mask + conditional AND — zero warp divergence"),
        ("NVCC Vectorization", "--extra-device-vectorization: grouped 128-bit load/store ops"),
        ("GLV Endomorphism", "beta, beta^2 on secp256k1: 3 variants/point at zero cost (+200%)"),
        ("EC Symmetry", "(x, -y) doubles keys with no extra EC operations"),
        ("GRP_SIZE 1024", "1024 keys/thread: higher throughput, less kernel launch overhead"),
        ("Batch Inversion", "Montgomery: 1 modular inversion per 1024 points (vs 1024 inversions)"),
        ("Warp-level Inversion", "Warp shuffle (__shfl_sync) — no shared memory needed, +12%"),
        ("SHA-256/RIPEMD LOP3", "lop3.b32 PTX: Ch/Maj/Xor3 in 1 instruction (vs 3-4 instructions)"),
        ("Direct u256_64 Hash", "SHA-256 reads directly from u256_64, skips byte conversion (+5%)"),
        ("H160 8-byte Filter", "Discards 99.999% of candidates before Base58Check"),
        ("Disk Table Cache", "512 points (32 KB) on disk — instant startup without recomputation"),
    ]
    for label, desc in opts:
        pdf.table_row([label, desc], w, bold_first=True)
    pdf.ln(3)

    # ── 6. Minimum Requirements ──
    pdf.section_title("6", "Minimum Requirements")
    pdf.spec_line("OS:", "Linux x86_64 (tested on Ubuntu 24.04 / kernel 6.x)")
    pdf.spec_line("GPU:", "NVIDIA with Compute Capability >= 8.6 (RTX 3060 or higher)")
    pdf.spec_line("Driver:", ">= 535.x (CUDA 12.x+ compatible)")
    pdf.spec_line("CUDA:", ">= 12.0 (compiled with CUDA 13.1, runtime backward-compatible)")
    pdf.spec_line("RAM:", ">= 4 GB system + >= 4 GB GPU VRAM")
    pdf.spec_line("CPU:", "any x86_64; for CPU hybrid mode >= 4 cores recommended")
    pdf.spec_line("Disk:", "~50 MB (10 MB binary + 32 KB cache + space for results)")

    # ── 7. Features ──
    pdf.section_title("7", "Features")
    pdf.ln(1)
    w2 = [40, 140]
    pdf.table_header(["Feature", "Description"], w2)
    feats = [
        ("Prefix Search", "Finds addresses starting with a chosen pattern. H160 filter active for max speed."),
        ("Suffix Search", "Finds addresses ending with a chosen pattern. H160 filter bypassed — ~58x slower."),
        ("Key Range", "Restricts search to a private key range (START_KEY / END_KEY)."),
        ("Random Mode", "Random start + incremental advance. Re-randomizes every ~1000 batches."),
        ("Checkpoint", "Auto-save every 30s and on Ctrl+C. Resumes exactly where it left off (~1 KB)."),
        ("Table Cache", "512 precomputed points (32 KB) saved to disk. Instant startup."),
        ("Multi-GPU", "Up to 16 GPUs in parallel. Automatic keyspace partitioning."),
        ("CPU Hybrid", "Optional CPU workers (CPU_THREADS=N). ~270 KKeys/s per core alongside GPUs."),
        ("GLV Endomorphism", "Exploits secp256k1 beta: 3 key variants per point at zero cost — 3x throughput."),
        ("Point Symmetry", "Each EC point has symmetric (x, -y). Doubles verified keys with no extra computation."),
    ]
    for label, desc in feats:
        pdf.table_row([label, desc], w2, bold_first=True)
    pdf.ln(3)

    # ── 8. Measured Performance ──
    pdf.section_title("8", "Measured Performance")
    pdf.ln(1)
    w3 = [50, 40, 90]
    pdf.table_header(["Worker", "Speed", "Notes"], w3)
    perfs = [
        ("GPU RTX 3080 (1x)", "3,333 MKeys/s", "68 SMs, 278,528 groups/batch, GRP_SIZE=1024"),
        ("CPU core (1x)", "270 KKeys/s", "Ryzen 7 3800X, single thread"),
        ("GPU + 6 CPU", "~3,335 MKeys/s", "CPU contribution: +0.05%"),
        ("Multi-GPU (2x)", "~6,600 MKeys/s", "Near-linear scalability"),
    ]
    for cells in perfs:
        pdf.table_row(list(cells), w3, bold_first=True)

    pdf.ln(3)
    pdf.body_text(
        "Benchmark performed on 24/02/2026 with prefix '1PWo3JeB', RANDOM mode, "
        "range 0x400000000000000000 -> 0x7fffffffffffffffff. "
        "Peak speed: 3,333 MKeys/s. 60-second average: 3,234 MKeys/s. "
        "Keys checked: 196.8 billion in 60 seconds."
    )

    # ── 9. Configuration ──
    pdf.section_title("9", "Configuration (config.txt)")
    pdf.ln(1)
    w4 = [55, 125]
    pdf.table_header(["Parameter", "Description"], w4)
    cfgs = [
        ("ADDRESSES=1PWo3JeB", "Prefix to search (or 'auto' for suffix mode)"),
        ("SUFFIX=auto", "Suffix to search (or 'auto' for prefix mode)"),
        ("RANDOM=1", "0 = sequential, 1 = random start + incremental"),
        ("START_KEY / END_KEY", "Key range in hexadecimal (optional)"),
        ("CPU_THREADS=6", "Additional CPU threads (default: 0 = disabled)"),
    ]
    for cells in cfgs:
        pdf.table_row(list(cells), w4, bold_first=True)
    pdf.ln(3)

    # ── 10. Project Structure ──
    pdf.section_title("10", "Project Structure")
    pdf.ln(1)
    w5 = [65, 115]
    pdf.table_header(["File", "Description"], w5)
    files = [
        ("brucity", "Compiled CUDA binary (main executable, ~10 MB fat binary)"),
        ("config.txt", "Runtime configuration (prefix, mode, range, CPU)"),
        ("Makefile", "Build system — fat binary SM 86/89/100/120, nvcc auto-detect"),
        ("vanity_btc_ultra.cu", "Main CUDA source (~3,300 lines, kernel + host + multi-GPU)"),
        ("modular_arithmetic_64bit.cuh", "256-bit arithmetic with PTX inline (branch-free mod_sub)"),
        ("hash_functions_optimized.cuh", "SHA-256/RIPEMD-160 with LOP3 PTX (lop3.b32)"),
        ("hash_functions_direct_u256_64.cuh", "Direct u256_64 SHA-256 (skips byte conversion)"),
        ("secp256k1_glv.cuh", "GLV endomorphism: beta, beta^2, lambda, lambda^2 constants"),
        ("secp256k1_core.cuh", "EC operations: point add/double in Jacobian coordinates"),
        ("secp256k1_optimized.cuh", "Montgomery ladder + windowed multiply (4-bit window)"),
        ("warp_primitives.cuh", "Warp-level batch inversion with __shfl_sync"),
        ("precomputed_tables.cuh", "16-point table for windowed multiply"),
        ("header/config.h", "Build parameters (batch size, max GPUs, group size)"),
        ("brucity_addresses.csv", "Output: found addresses + private key + WIF"),
        ("brucity_tables.cache", "Precomputed table cache (32 KB, generated at runtime)"),
        ("brucity_checkpoint.dat", "State checkpoint (~1 KB, generated at runtime)"),
    ]
    for cells in files:
        pdf.table_row(list(cells), w5, bold_first=True)


def main():
    pdf = Report()
    pdf.alias_nb_pages()

    build_italian(pdf)
    build_english(pdf)

    out = "/home/dreamsware/Scrivania/brucity_multigpu_v4.5/RELAZIONE_BRUCITY.pdf"
    pdf.output(out)
    print(f"PDF generated: {out}")


if __name__ == "__main__":
    main()
