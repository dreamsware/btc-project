---
name: cicli-sterili-tre-difetti
description: la negation map rende zero perche' la gestione dei cicli e' rotta in tre punti indipendenti — kernel morto, seconda tabella che e' una copia, toppa che rompe le fusioni
metadata:
  type: project
---

Diagnosi completata il 31 agosto 2026. Spiega perche' l'A/B della simmetria diede
esattamente 1,000x ([[negation-map-inerte]]).

1. **Il meccanismo di fuga sta in un kernel che non parte mai.** `kernelA_local<K>`
   (kangaroo_kernels.cu:1025) ha `d_jmp2_points`, `l1s2[]` e la predizione del ciclo
   di lunghezza 2. `grep "kernelA_local<" main.cu` non trova nulla. Il kernel vivo,
   `kernelA_rcstyle_core` (1632), ha zero occorrenze di jmp2/L1S2.
2. **La seconda tabella di salti e' una copia della prima** (main.cu:746,
   `cudaMemcpy(d_jmp2_points, h_jump_table_tmp)`); il codice che ne costruirebbe una
   diversa e' commentato a main.cu:767-796 con la nota "DISABLED to save VRAM".
   Fuggire verso di essa darebbe lo stesso identico salto.
3. **La toppa del kernel vivo rompe la fusione dei cammini:**
   `if (j == kprev_arr[k]) j = (j+1) & jts_mask;` — la scelta del salto dipende
   dalla storia del canguro, non solo dal punto. Due canguri sullo stesso punto con
   storia diversa non si fondono. Scatta con probabilita' 1/jts (~0,4% dei passi):
   difetto di correttezza reale ma piccolo, non la spiegazione da solo.

**Why:** paghiamo il costo della simmetria (i cicli) senza incassarne il beneficio.
Nella tassonomia di RetiredCoder il mirror con simmetria vale K~1,3 contro 1,6 del
3 vie: se funzionasse, K scenderebbe da 1,74 a ~1,3, cioe' 1,34x sul tempo, **senza
toccare una moltiplicazione modulare**. E' il miglior rapporto guadagno/rischio fra
tutti i pezzi identificati.

**How to apply:** piano in tre passi in /srv/condivisa/RICERCA_7_CICLI_STERILI.md.
Passo 1 (ore): costruire una jmp2 davvero diversa (seme diverso E salti piu' grandi
— il codice commentato usa lo stesso step_base, che non basta), portare L1S2+jmp2
dentro rcstyle_core, togliere la toppa kprev_arr; poi K su 60 chiavi casuali.
Riferimento letto sul sorgente: RCKangaroo fa il rilevamento in un kernel separato
(KernelB) con buffer circolare di MD_LEN=10 sulle distanze accumulate, controllando
solo gli scarti pari. Vedi [[rckangaroo-misurato-sulla-nostra-3080]].
