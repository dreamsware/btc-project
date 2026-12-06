---
name: k-coda-pesante-cicli-sterili
description: RISOLTA — la coda pesante di K non erano i cicli sterili ma la tabella hash che traboccava
metadata:
  type: project
---

Misurato il 31 agosto 2026, 60 chiavi casuali per configurazione, self-test 48
bit:

    786.432 canguri, DP=4:  media 3,503  mediana 3,181  max  9,83  CV 0,58
    393.216 canguri, DP=2:  media 4,149  mediana 2,822  max 18,51  CV 0,99
    differenza fra le due: t di Welch 1,09 -> indistinguibili

**Why:** le medie stanno molto sopra le mediane. Non e' la dispersione normale
del metodo: e' una coda destra: alcuni run costano sei volte la mediana. La
negation map (che nel kernel vivo `kernelA_rcstyle_core` c'e' — `Linv[k]`,
2-cycle prevention, 2-cycle escape) introduce cicli sterili, e RetiredCoder
scrive che gestirli costa il 5-15%. Se la fuga non e' completa alcuni canguri
girano a vuoto fino a fine round, ed e' esattamente quella coda.

**How to apply:** prima di cambiare metodo, contare quante volte scatta la fuga
dal ciclo e quanto lavoro ci finisce, correlandolo col K del singolo run. Se la
coda viene da li', si vede subito. Nota anche che il sovraccarico DP NON e' il
motore: 0,265 contro 0,066 non produce differenza misurabile.
Riferimenti: SOTA v2 = 1,15 (negation map + equivalence classes), classic 3 vie
= 2,10. Vedi [[herd-size-was-the-K-bug]] e [[k-measurement-needs-random-keys]].


**Risolta il 31 agosto 2026.** Non erano i cicli sterili. Due prove:
1. A/B della negation map (`DISABLE_NEGMAP_AB_TEST`, 60 chiavi per lato):
   accesa K=3,503, spenta K=4,702 — differenza non significativa (t=1,93), la
   simmetria rende 1,34x invece dell'1,8x promesso, ma non e' lei a creare la
   coda.
2. La causa vera: con 786.432 canguri e DP=4 la tabella hash trabocca sopra
   K≈2,8 e viene azzerata. Passando a 393.216 canguri con DP=8 il K medio scende
   a 2,221 con t=3,81. Vedi [[config-ottima-393k-dp8]].

Resta valido il metodo: guardare media contro mediana per scovare le code, e non
fidarsi delle medie con meno di ~50 campioni.
