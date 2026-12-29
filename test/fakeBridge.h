#ifndef CORTOOLS_TEST_FAKE_BRIDGE_H_
#define CORTOOLS_TEST_FAKE_BRIDGE_H_

//
// FILE            fakeBridge.h
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
#include "corBridge/BridgeBroker.h"                   // BridgeBroker
#include "corBridge/BridgeServer.h"                   // BridgeServiceRequestFunc

extern const char*               fakeBridgeMode;      // letters: i, c, p, s, r - that call fails; A, I, C, P, F, S, R - there is no such thing
extern const BridgeBroker*       fakeBridgeBroker;    // what init was given
extern BridgeServiceRequestFunc  fakeBridgeHandler;   // what the services were served with

extern void fakeBridgeSaw(const char* what, const char* detail);

#endif  // CORTOOLS_TEST_FAKE_BRIDGE_H_
