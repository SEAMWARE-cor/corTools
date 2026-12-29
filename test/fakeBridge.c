//
// FILE            fakeBridge.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// A bridge plugin for the tests of corTestClient. It has no transport: what it is asked to do it tells the test program
// (fakeBridgeSaw, there), which also says how it is to behave (fakeBridgeMode) and gets what the plugin was given.
//
#include <string.h>                                   // strchr

#include "corBridge/BridgeDriver.h"                   // BridgeDriver

#include "fakeBridge.h"                               // fakeBridgeMode, fakeBridgeSaw



static int fakeInit(const char* configFile, const BridgeBroker* brokerP)
{
  fakeBridgeBroker = brokerP;
  fakeBridgeSaw("init", (configFile != NULL) ? "with a file" : "no file");
  return (strchr(fakeBridgeMode, 'i') != NULL) ? BRIDGE_ERR : BRIDGE_OK;
}

static int fakeChannelAdd(const char* endpoint, BridgeChannelKind kind, BridgeDirection direction)
{
  fakeBridgeSaw(((kind == BridgeChannelTopic) && (direction == BridgeDirectionBoth)) ? "topic" : "?", endpoint);
  return (strchr(fakeBridgeMode, 'c') != NULL) ? BRIDGE_ERR : BRIDGE_OK;
}

static int fakePublish(const char* endpoint, const char* json)
{
  fakeBridgeSaw(endpoint, json);
  return (strchr(fakeBridgeMode, 'p') != NULL) ? BRIDGE_ERR : BRIDGE_OK;
}

static int fakeServe(const char* endpoint, BridgeServiceRequestFunc handler)
{
  fakeBridgeHandler = handler;
  fakeBridgeSaw("service", endpoint);
  return (strchr(fakeBridgeMode, 's') != NULL) ? BRIDGE_ERR : BRIDGE_OK;
}

static int fakeReply(const char* endpoint, uint64_t requestId, const char* json)
{
  fakeBridgeSaw((requestId == 42) ? "reply" : "?", json);
  return (strchr(fakeBridgeMode, 'r') != NULL) ? BRIDGE_ERR : BRIDGE_OK;
}

static const BridgeServer* fakeServer(void)
{
  static BridgeServer server = { BRIDGE_ABI_VERSION, fakeServe, NULL, fakeReply };

  server.serviceServe = (strchr(fakeBridgeMode, 'S') != NULL) ? NULL : fakeServe;
  server.serviceReply = (strchr(fakeBridgeMode, 'R') != NULL) ? NULL : fakeReply;
  return &server;
}



// -----------------------------------------------------------------------------
//
// bridgeRegister - what corTestClient looks up. A capital in the mode: the plugin has no such function
//
__attribute__((visibility("default"))) void bridgeRegister(BridgeDriver* driverP)
{
  fakeBridgeSaw("abi", (driverP->abiVersion == BRIDGE_ABI_VERSION) ? "ok" : "?");
  driverP->alias       = (strchr(fakeBridgeMode, 'A') != NULL) ? NULL : (strchr(fakeBridgeMode, 'd') != NULL) ? "dds" : "fake";
  driverP->init        = (strchr(fakeBridgeMode, 'I') != NULL) ? NULL : fakeInit;
  driverP->channelAdd  = (strchr(fakeBridgeMode, 'C') != NULL) ? NULL : fakeChannelAdd;
  driverP->publish     = (strchr(fakeBridgeMode, 'P') != NULL) ? NULL : fakePublish;
  driverP->serverIface = (strchr(fakeBridgeMode, 'F') != NULL) ? NULL : fakeServer;
}
