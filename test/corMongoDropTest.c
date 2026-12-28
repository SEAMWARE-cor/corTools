//
// FILE            corMongoDropTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// corMongoDrop.c is in this file, its main() renamed. libmongoc is not in the test program: the functions below are what it
// calls. They print each call, and answer what the test tells them to - no MongoDB is contacted, whatever the options.
//
#define main corMongoDropMain
#include "../corMongoDrop.c"
#undef main

#include "run.h"



// -----------------------------------------------------------------------------
//
// The fake libmongoc: what it has, and what goes wrong
//
struct FakeClient      { int dummy; };
struct FakeDatabase    { char name[128]; };
struct FakeCollection  { char name[256]; };

static const char*  databases     = "admin config ftest ftest- ftest-1 ftest-x-2 ftest2 other-ftest";
static const char*  notDropped    = NULL;             // dropping what has this name fails
static int          notDroppedErr = 0;                // ... with this code
static bool         noServer      = false;            // listing the databases fails
static bool         badAddress    = false;
static int          alive         = 0;                // what has been made and not destroyed

static void* fakeNew(size_t size) { ++alive; return calloc(1, size); }
static void  fakeEnd(void* p)     { --alive; free(p); }

static bool fakeDrop(const char* what, const char* name, bson_error_t* errorP)
{
  printf("drop %s '%s'\n", what, name);
  if ((notDropped == NULL) || (strcmp(notDropped, name) != 0))
    return true;
  errorP->code = notDroppedErr;
  strcpy(errorP->message, "the reason");
  return false;
}

void mongoc_init(void)                                                         { ++alive; }
void mongoc_cleanup(void)                                                      { --alive; if (alive != 0) printf("%d left behind\n", alive); }
void mongoc_client_destroy(mongoc_client_t* clientP)                           { fakeEnd(clientP); }
void mongoc_database_destroy(mongoc_database_t* dbP)                           { fakeEnd(dbP); }
void mongoc_collection_destroy(mongoc_collection_t* collP)                     { fakeEnd(collP); }
bool mongoc_database_drop(mongoc_database_t* dbP, bson_error_t* errorP)        { return fakeDrop("database", dbP->name, errorP); }
bool mongoc_collection_drop(mongoc_collection_t* collP, bson_error_t* errorP)  { return fakeDrop("collection", collP->name, errorP); }

mongoc_client_t* mongoc_client_new(const char* uri)
{
  printf("%s\n", uri);
  return (badAddress == true) ? NULL : fakeNew(sizeof(mongoc_client_t));
}

mongoc_database_t* mongoc_client_get_database(mongoc_client_t* clientP, const char* name)
{
  mongoc_database_t* dbP = fakeNew(sizeof(mongoc_database_t));

  strcpy(dbP->name, name);
  return dbP;
}

mongoc_collection_t* mongoc_database_get_collection(mongoc_database_t* dbP, const char* name)
{
  mongoc_collection_t* collP = fakeNew(sizeof(mongoc_collection_t));

  snprintf(collP->name, sizeof(collP->name), "%.100s.%.100s", dbP->name, name);
  return collP;
}

char** mongoc_client_get_database_names_with_opts(mongoc_client_t* clientP, const bson_t* optsP, bson_error_t* errorP)
{
  if (noServer == true)
  {
    strcpy(errorP->message, "No suitable servers found");
    return NULL;
  }

  char** nameV = fakeNew(32 * sizeof(char*));
  char*  copy  = strdup(databases);
  char*  save  = NULL;
  int    ix    = 0;

  for (char* name = strtok_r(copy, " ", &save); name != NULL; name = strtok_r(NULL, " ", &save))
    nameV[ix++] = strdup(name);
  free(copy);
  return nameV;
}

void bson_strfreev(char** strV)
{
  for (int ix = 0; strV[ix] != NULL; ix++)
    free(strV[ix]);
  fakeEnd(strV);
}

#define LOCAL "mongodb://localhost:27017/?appname=corMongoDrop&serverSelectionTimeoutMS=5000\n"
#define DROP(...) RUN(corMongoDropMain, __VA_ARGS__)



COR_TEST(aDatabase)
{
  COR_CHECK_INT(DROP("--db", "ftest"), 0);
  COR_CHECK_STR(out, LOCAL "drop database 'ftest'\n");
  COR_CHECK_STR(err, "");

  COR_CHECK_INT(DROP("--port", "27999", "--host", "db.example.com", "--db", "ftest"), 0);
  COR_CHECK_STR(out, "mongodb://db.example.com:27999/?appname=corMongoDrop&serverSelectionTimeoutMS=5000\ndrop database 'ftest'\n");
}



COR_TEST(collections)
{
  COR_CHECK_INT(DROP("--db", "ftest", "--collections", "entities,,registrations,csubs"), 0);
  COR_CHECK_STR(out, LOCAL "drop collection 'ftest.entities'\ndrop collection 'ftest.registrations'\ndrop collection 'ftest.csubs'\n");

  // no collections named: none dropped - and not the database either
  COR_CHECK_INT(DROP("--db", "ftest", "--collections", ""), 0);
  COR_CHECK_STR(out, LOCAL);
}



//
// P itself and P-...: no other database whose name starts with P, or has it in the middle
//
COR_TEST(aPrefix)
{
  COR_CHECK_INT(DROP("--prefix", "ftest"), 0);
  COR_CHECK_STR(out, LOCAL "drop database 'ftest'\ndrop database 'ftest-'\ndrop database 'ftest-1'\ndrop database 'ftest-x-2'\n");

  COR_CHECK_INT(DROP("--prefix", "ftest", "--contains", "x"), 0);
  COR_CHECK_STR(out, LOCAL "drop database 'ftest-x-2'\n");

  COR_CHECK_INT(DROP("--prefix", "nothing"), 0);
  COR_CHECK_STR(out, LOCAL);

  COR_CHECK_INT(DROP("--prefix", ""), 0);               // not "every database"
  COR_CHECK_STR(out, LOCAL);

  databases = "";
  COR_CHECK_INT(DROP("--prefix", "ftest"), 0);
  COR_CHECK_STR(out, LOCAL);
}



//
// One that cannot be dropped: said, exit 1 - and the others are dropped all the same
//
COR_TEST(notDroppedIsSaid)
{
  notDropped = "ftest";
  COR_CHECK_INT(DROP("--db", "ftest"), 1);
  COR_CHECK_STR(err, "corMongoDrop: dropping 'ftest': the reason\n");

  notDropped = "ftest-1";
  COR_CHECK_INT(DROP("--prefix", "ftest"), 1);
  HAS(out, "drop database 'ftest-x-2'\n");
  HAS_NOT(out, "left behind");
  COR_CHECK_STR(err, "corMongoDrop: dropping 'ftest-1': the reason\n");

  notDropped = "ftest.a";
  COR_CHECK_INT(DROP("--db", "ftest", "--collections", "a,b"), 1);
  HAS(out, "drop collection 'ftest.b'\n");
  HAS_NOT(out, "left behind");
  COR_CHECK_STR(err, "corMongoDrop: dropping 'ftest.a': the reason\n");

  notDroppedErr = 26;                                   // ns not found: there was nothing to drop
  COR_CHECK_INT(DROP("--db", "ftest", "--collections", "a,b"), 0);
  COR_CHECK_STR(err, "");
}



COR_TEST(theServer)
{
  noServer = true;
  COR_CHECK_INT(DROP("--prefix", "ftest"), 1);
  COR_CHECK_STR(err, "corMongoDrop: listing the databases: No suitable servers found\n");
  HAS_NOT(out, "left behind");

  badAddress = true;
  COR_CHECK_INT(DROP("--host", "a b", "--db", "ftest"), 2);
  HAS(err, "corMongoDrop: bad server address 'mongodb://a b:27017/");
  HAS_NOT(out, "left behind");
}



//
// The command line: nothing is contacted, nothing dropped, if there is anything wrong with it
//
COR_TEST(theCommandLine)
{
  char        host[600];
  const char* line[][5] =
  {
    { "one of --db and --prefix",        NULL },
    { "one of --db and --prefix",        "--db",     "a",  "--prefix",      "b" },
    { "an option without its value",     "--db" },
    { "an option without its value",     "--db",     "a",  "--host" },
    { "unknown option",                  "--drop",   "a" },
    { "--collections goes with --db",    "--prefix", "a",  "--collections", "b" },
    { "--contains goes with --prefix",   "--db",     "a",  "--contains",    "b" },
    { "--db needs a name",               "--db",     "" },
    { "--port is a number, 1-65535",     "--port",   "x",  "--db",          "a" },
    { "--port is a number, 1-65535",     "--port",   "",   "--db",          "a" },
    { "--port is a number, 1-65535",     "--port",   "0",  "--db",          "a" },
    { "--port is a number, 1-65535",     "--port",   "1k", "--db",          "a" },
    { "--port is a number, 1-65535",     "--port",   "65536", "--db",       "a" },
    { "--host is too long",              "--host",   host, "--db",          "a" },
  };

  memset(host, 'h', sizeof(host) - 1);
  host[sizeof(host) - 1] = 0;

  for (int ix = 0; ix < (int) (sizeof(line) / sizeof(line[0])); ix++)
  {
    char* args[8] = { (char*) "corMongoDrop" };

    for (int a = 1; (a < 5) && (line[ix][a] != NULL); a++)
      args[a] = (char*) line[ix][a];

    COR_CHECK_INT(run(corMongoDropMain, args), 2);
    COR_CHECK_STR(out, "");
    HAS(err, line[ix][0]);
    HAS(err, "\nusage: corMongoDrop [--host H] [--port P] --db NAME");
  }
}
