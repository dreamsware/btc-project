---
name: btcsave-referti-puliti-per-costruzione
description: I risultati btcsave anteriori all'8/9/2026 sono nulli: la batteria dava referti senza eseguire i test, o li riempiva di rumore
metadata:
  type: project
---

Fino all'8 settembre 2026 la batteria dei 52 test di btcsave produceva referti
inattendibili in cinque modi indipendenti:

1. dalla GUI in "fast" TUTTI e 52 i test fallivano con `signal only works in
   main thread` (setitimer chiamato dal thread di lavoro di server.py) e
   l'errore veniva registrato come `trovato: False` -> "0 anomalie" senza aver
   eseguito nulla;
2. dalla GUI in "deep" il budget era 0 = illimitato, e il test #26 K_FROM_MT
   (2^32 semi MT19937 in python puro) non terminava mai: quattro analisi
   restarono appese 12 ore prendendosi il 70% di una macchina a 2 core;
3. nel batch un cap a 300 firme scartava l'81% del dataset;
4. il #47 WHITEBOX segnalava il 99% degli indirizzi con 3-5 firme;
5. il #43 (allora PADDING_ORACLE) cercava pattern PKCS7 in r,s ri-serializzati
   invece che nei byte DER: scattava allo 0,40% contro lo 0,39% del puro caso.

**Perche':** i difetti si sommavano nella stessa direzione. Lo "0 chiavi su 304"
e i file dati/analisi_*.json non erano negativi dimostrati ma misure mai fatte,
e le 118 "anomalie" erano rumore per 116/118. Stesso genere di errore di
[[false-positive-diagnosis-state]] su lightspeed.

**Come si applica:** ogni conclusione btcsave anteriore all'8/9/2026 va rifatta
prima di essere citata. Il riferimento buono e' log/batteria_304_finale.log.
Regola generale che ne esce: un test statistico senza campione minimo, e un test
che guarda una ri-serializzazione invece del dato originale, producono rumore
che sembra un reperto.
