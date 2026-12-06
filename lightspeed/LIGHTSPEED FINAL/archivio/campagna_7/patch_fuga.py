#!/usr/bin/env python3
# Sostituisce le due righe della fuga SOLO dentro kernelA_rcstyle_core.
# Le stesse righe esistono anche in kernelA_local, che non viene mai lanciato:
# modificarle li' non farebbe nulla e falserebbe l'esperimento.
import io, sys
nuova_a, nuova_b = sys.argv[1], sys.argv[2]
p = "kernels/kangaroo_kernels.cu"
righe = io.open(p, encoding='utf-8', errors='surrogateescape').read().split("\n")
i0 = next(i for i,l in enumerate(righe) if "void kernelA_rcstyle_core(" in l)
i1 = next(i for i,l in enumerate(righe) if i>i0 and "void kernelA_rcstyle8(" in l)
a = "        if (j == kprev_arr[k]) j = (j + 1) & jts_mask;"
b = "                if (j_next == kprev_arr[k]) j_next = (j_next + 1) & jts_mask;"
corpo = "\n".join(righe[i0:i1])
assert corpo.count(a) == 1, f"ancora A: {corpo.count(a)} occorrenze"
assert corpo.count(b) == 1, f"ancora B: {corpo.count(b)} occorrenze"
corpo = corpo.replace(a, nuova_a).replace(b, nuova_b)
io.open(p,"w",encoding='utf-8',errors='surrogateescape').write(
    "\n".join(righe[:i0]) + "\n" + corpo + "\n" + "\n".join(righe[i1:]))
print(f"  patch applicata dentro rcstyle_core (righe {i0+1}-{i1})")
