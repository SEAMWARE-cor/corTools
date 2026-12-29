#ifndef CORTOOLS_TEST_FAKE_MONGOC_H_
#define CORTOOLS_TEST_FAKE_MONGOC_H_

//
// FILE            mongoc/mongoc.h
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// What corMongoDrop uses of libmongoc, declared as libmongoc does. The unit tests are compiled against this header and
// linked with the fake functions in corMongoDropTest.c - never with libmongoc: no test can reach a MongoDB, let alone
// drop anything there. (The tool itself is built against the real one: a declaration that differs would not compile.)
//
#include <stdbool.h>                                  // bool
#include <stdint.h>                                   // uint32_t

typedef struct FakeClient      mongoc_client_t;
typedef struct FakeDatabase    mongoc_database_t;
typedef struct FakeCollection  mongoc_collection_t;
typedef struct FakeBson        bson_t;

typedef struct FakeError
{
  uint32_t  domain;
  uint32_t  code;
  char      message[504];
} bson_error_t;

extern void                 mongoc_init(void);
extern void                 mongoc_cleanup(void);
extern mongoc_client_t*     mongoc_client_new(const char* uri);
extern void                 mongoc_client_destroy(mongoc_client_t* clientP);
extern char**               mongoc_client_get_database_names_with_opts(mongoc_client_t* clientP, const bson_t* optsP, bson_error_t* errorP);
extern mongoc_database_t*   mongoc_client_get_database(mongoc_client_t* clientP, const char* name);
extern bool                 mongoc_database_drop(mongoc_database_t* dbP, bson_error_t* errorP);
extern void                 mongoc_database_destroy(mongoc_database_t* dbP);
extern mongoc_collection_t* mongoc_database_get_collection(mongoc_database_t* dbP, const char* name);
extern bool                 mongoc_collection_drop(mongoc_collection_t* collP, bson_error_t* errorP);
extern void                 mongoc_collection_destroy(mongoc_collection_t* collP);
extern void                 bson_strfreev(char** strV);

#endif  // CORTOOLS_TEST_FAKE_MONGOC_H_
