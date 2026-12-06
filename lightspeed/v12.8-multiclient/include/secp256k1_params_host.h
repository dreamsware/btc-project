#pragma once

#include "unified_types.h"

// Parametri secp256k1 lato HOST (CPU).

// Modulo primo P (campo di definizione della curva)
extern uint256_t h_SECP256K1_P;

// Ordine N del generatore G
extern uint256_t h_SECP256K1_N;

// Generatore G in coordinate affine/jacobiane lato host, se ti servirà
// (puoi anche non usarlo subito, ma lo dichiariamo per completezza)
extern Point_Jacobian h_SECP256K1_G;

