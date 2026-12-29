//
// FILE            corRequestTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// corRequest.c is in this file, its main() renamed. What it talks to: a cor:// server of corRest's, with the services
// below, in the test's process; and, for the http:// load, a scripted server.
//
#define _GNU_SOURCE                                   // strcasestr
#include <stdbool.h>                                  // bool
#include <stdlib.h>                                   // malloc
#include <pthread.h>                                  // pthread_create

#include <errno.h>                                    // EINTR, EPIPE
#include <sys/socket.h>                               // send
#include <unistd.h>                                   // read

#include "corLog/corLogInit.h"                        // corLogInit

static void*   testMalloc(size_t size);
static int     testThread(pthread_t* tidP, const pthread_attr_t* attrP, void* (*func)(void*), void* arg);
static ssize_t testSend(int fd, const void* buf, size_t size, int flags);
static ssize_t testRead(int fd, void* buf, size_t size);
static int     testLogInit(const char* progName, const char* logDir, bool logToScreen, const char* logLevel, const char* traceLevels, bool verbose, bool fixme);

#define main           corRequestMain
#define malloc         testMalloc
#define pthread_create testThread
#define corLogInit     testLogInit
#define send           testSend
#define read           testRead
#include "../corRequest.c"
#undef main
#undef malloc
#undef pthread_create
#undef corLogInit
#undef send
#undef read

#include <sys/mman.h>                                 // mmap
#include <poll.h>                                     // POLLIN
#include <microhttpd.h>                               // MHD_get_reason_phrase_for

#include "corRest/corRest.h"                          // corRestPrepare, corRest
#include "corRest/corRestWait.h"                      // corRestWaitFd
#include "corRest/corRestOutHeader.h"                 // corRestOutHeaderAdd
#include "corTree/corTreeBuilder.h"                   // corTreeObject

#include "run.h"



// -----------------------------------------------------------------------------
//
// What corRequest calls: the real thing, but for the one the test wants to fail. The log goes to the test's directory.
//
static int  mallocFails = 0;                          // the n-th call, from 1; 0: none
static bool threadFails = false;
static bool logFails    = false;

static void* testMalloc(size_t size)
{
  return ((mallocFails > 0) && (--mallocFails == 0)) ? NULL : malloc(size);
}

static int testThread(pthread_t* tidP, const pthread_attr_t* attrP, void* (*func)(void*), void* arg)
{
  return (threadFails == true) ? EAGAIN : pthread_create(tidP, attrP, func, arg);
}

static int sendErrno = 0;                             // the next send, and the next read, fail - with this
static int readErrno = 0;

static bool failsOnce(int* errnoP)
{
  errno   = *errnoP;
  *errnoP = 0;
  return (errno != 0);
}

static ssize_t testSend(int fd, const void* buf, size_t size, int flags)
{
  return (failsOnce(&sendErrno) == true) ? -1 : send(fd, buf, size, flags);
}

static ssize_t testRead(int fd, void* buf, size_t size)
{
  return (failsOnce(&readErrno) == true) ? -1 : read(fd, buf, size);
}

static int testLogInit(const char* progName, const char* logDir, bool logToScreen, const char* logLevel, const char* traceLevels, bool verbose, bool fixme)
{
  COR_CHECK_STR(logDir, "/tmp");
  return (logFails == true) ? -1 : corLogInit(progName, tmpDir, logToScreen, logLevel, NULL, verbose, fixme);
}



// -----------------------------------------------------------------------------
//
// The cor:// server's services: an entity; a text; a status; a slow one; and one that answers what it got
//
static bool getEntity(void)
{
  CorNode* treeP = corTreeObject(corRest.kallocP, NULL);

  corTreeChildAdd(treeP, corTreeString(corRest.kallocP, "id", "urn:Office:1"));
  corTreeChildAdd(treeP, corTreeInteger(corRest.kallocP, "floors", 7));
  corRest.out.responseTree = treeP;
  corRestOutHeaderAdd("X-Test", "one");
  return true;
}

static bool getText(void)
{
  corRest.out.payload     = (char*) "just text";
  corRest.out.payloadSize = 9;
  corRest.out.contentType = (char*) "text/plain";
  return true;
}

static bool getStatus(void)
{
  corRest.out.httpStatusCode = atoi(strrchr(corRest.in.urlPath, '/') + 1);
  return true;
}

static int quietPipe[2];

static bool getSlow(void)
{
  corRestWaitFd(quietPipe[0], POLLIN, 400, NULL);     // as a broker waits: other requests of the connection go on
  return true;
}

static bool mayWait(void)
{
  return true;
}

static bool echo(void)
{
  CorNode* treeP = corTreeObject(corRest.kallocP, NULL);

  corTreeChildAdd(treeP, corTreeString(corRest.kallocP, "verb", corRest.in.verbString));
  for (int ix = 0; ix < corRest.in.httpHeaderCount; ix++)
    corTreeChildAdd(treeP, corTreeString(corRest.kallocP, corRest.in.httpHeaderV[ix].key, corRest.in.httpHeaderV[ix].value));
  if (corRest.in.requestTree != NULL)
  {
    corRest.in.requestTree->name = (char*) "got";
    corTreeChildAdd(treeP, corRest.in.requestTree);
  }
  corRest.out.httpStatusCode = 201;
  corRest.out.responseTree   = treeP;
  return true;
}

static CorRestServiceSimplified services[] =
{
  { CorVerbGet,    "/ngsi-ld/v1/entities", getEntity },
  { CorVerbGet,    "/text",                getText   },
  { CorVerbGet,    "/slow",                getSlow   },
  { CorVerbGet,    "/status/*",            getStatus },
  { CorVerbPost,   "/echo",                echo      },
  { CorVerbPatch,  "/echo",                echo      },
  { CorVerbPut,    "/echo",                echo      },
  { CorVerbDelete, "/echo",                echo      },
};

static char corUrl[64];

static void corServices(void)
{
  COR_CHECK_INT(pipe(quietPipe), 0);
  corRestCorInit(&ldBinCodec, ldBinNamespaceV, ldBinNamespaces, CorTermLast);
  corRestSetCoroutineHook(mayWait);
  COR_CHECK_INT(corRestPrepare(services, sizeof(services) / sizeof(services[0]), 2), 0);
  COR_CHECK(corRestCorListen(0, 1));
  serverPort(portListening());
}

static void corServer(void)
{
  tmpPath("");
  snprintf(corUrl, sizeof(corUrl), "cor://127.0.0.1:%d", serverStart(corServices));
}

static char* nobody(const char* scheme)
{
  static char nobodyUrl[64];
  int         port;

  tmpPath("");
  localListen(&port);
  snprintf(nobodyUrl, sizeof(nobodyUrl), "%s127.0.0.1:%d", scheme, port);
  return nobodyUrl;
}

#define COR(...)      RUN(corRequestMain, (char*) "--url", corUrl, __VA_ARGS__)
#define REQUEST(...)  RUN(corRequestMain, __VA_ARGS__)



// -----------------------------------------------------------------------------
//
// One request
//
COR_TEST(oneGet)
{
  corServer();

  COR_CHECK_INT(COR("--verb", "GET"), 0);               // the path: /ngsi-ld/v1/entities
  HAS(out, "STATUS 200\n");
  HAS(out, "X-Test: one\n");
  HAS(out, "\n\n{\n  \"id\": \"urn:Office:1\",\n  \"floors\": 7\n}\n");
  COR_CHECK_STR(err, "");

  COR_CHECK_INT(COR("--path", "/text"), 0);
  HAS(out, "\n\njust text\n");

  COR_CHECK_INT(COR("--path", "/status/404"), 0);       // a response, whatever its status
  HAS(out, "STATUS 404\n");
}



COR_TEST(theRequestAsGiven)
{
  corServer();

  COR_CHECK_INT(COR("-X", "POST", "--path", "/echo", "--payload", "{\"a\":[1,{\"b\":null}]}", "-H", "Fiware-Service: t1|X-Empty:|no colon|X-Two:   a:b"), 0);
  HAS(out, "STATUS 201\n");
  HAS(flat(out), "\"verb\":\"POST\"");
  HAS(flat(out), "\"Fiware-Service\":\"t1\"");
  HAS(flat(out), "\"X-Empty\":\"\"");
  HAS(flat(out), "\"X-Two\":\"a:b\"");
  HAS_NOT(out, "no colon");
  HAS(flat(out), "\"got\":{\"a\":[1,{\"b\":null}]}");

  COR_CHECK_INT(COR("-X", "PATCH", "--path", "/echo", "--payload", "[]"), 0);
  HAS(flat(out), "\"verb\":\"PATCH\"");
  COR_CHECK_INT(COR("-X", "DELETE", "--path", "/echo"), 0);
  HAS(flat(out), "\"verb\":\"DELETE\"");
  HAS_NOT(flat(out), "\"got\"");
}



//
// --payloadFile: an absolute path, and one from the working directory
//
COR_TEST(aPayloadFile)
{
  corServer();

  char* path = tmpFile("body.json", "{\"from\":\"afile\"}\n");

  COR_CHECK_INT(COR("-X", "PUT", "--path", "/echo", "--payloadFile", path), 0);
  HAS(flat(out), "\"got\":{\"from\":\"afile\"}");

  COR_CHECK_INT(chdir(tmpDir), 0);
  COR_CHECK_INT(COR("-X", "PUT", "--path", "/echo", "--payloadFile", "body.json"), 0);
  HAS(flat(out), "\"got\":{\"from\":\"afile\"}");
  COR_CHECK_INT(chdir("/"), 0);

  COR_CHECK_INT(COR("-X", "PUT", "--path", "/echo", "--payloadFile", "/no/such"), 2);
  HAS(err, "corRequest: cannot read /no/such\n");
}



COR_TEST(noAnswer)
{
  char* url = nobody("cor://");

  COR_CHECK_INT(REQUEST("--url", url), 1);
  COR_CHECK_STR(err, "corRequest: cannot connect to the cor:// endpoint\n");
  COR_CHECK_STR(out, "");
  COR_CHECK_INT(REQUEST("--url", url, "--curl"), 1);
  COR_CHECK_STR(err, "corRequest: cannot connect to the cor:// endpoint\n");

  COR_CHECK_INT(REQUEST("--url", url, "--payload", "{\"a\":"), 3);        // nothing that cor:// can carry
  HAS(err, "corRequest: the request body is not JSON\n");
  COR_CHECK_INT(REQUEST("--url", url, "--curl", "--payload", "{\"a\":"), 3);
}



COR_TEST(aTimeout)
{
  corServer();
  COR_CHECK_INT(COR("--path", "/slow", "--timeout", "50"), 1);
  HAS(err, "corRequest: ");
  COR_CHECK_INT(COR("--path", "/slow"), 0);
}



// -----------------------------------------------------------------------------
//
// --curl: the header block as curl -D has an HTTP server's, the body in a file
//
COR_TEST(asCurl)
{
  corServer();

  char* path = tmpPath("body");
  int   status, day, year, h, m, s, n = 0, length = -1;
  char  wday[4], month[4];

  COR_CHECK_INT(COR("--curl", "--bodyFile", path), 0);
  COR_CHECK_INT(sscanf(out, "HTTP/1.1 %d OK\nDate: %3s, %d %3s %d %d:%d:%d GMT\n%n", &status, wday, &day, month, &year, &h, &m, &s, &n), 8);
  COR_CHECK_INT(status, 200);
  COR_CHECK((n > 0) && (year >= 2026));
  HAS(out, "\nX-Test: one\n");
  COR_CHECK_STR(slurp(path), "{\"id\":\"urn:Office:1\",\"floors\":7}");
  sscanf(strstr(out, "Content-Length: "), "Content-Length: %d\n", &length);
  COR_CHECK_INT(length, 32);
  COR_CHECK_STR(strstr(out, "Content-Length: "), "Content-Length: 32\n");  // the last

  COR_CHECK_INT(COR("--curl", "--bodyFile", path, "--pretty", "2"), 0);
  COR_CHECK_STR(slurp(path), "{\n  \"id\": \"urn:Office:1\",\n  \"floors\": 7\n}\n");
  char contentLength[64];
  snprintf(contentLength, sizeof(contentLength), "Content-Length: %d\n", (int) strlen(slurp(path)));
  COR_CHECK_STR(strstr(out, "Content-Length: "), contentLength);

  COR_CHECK_INT(COR("--curl", "--bodyFile", path, "--path", "/text"), 0);
  COR_CHECK_STR(slurp(path), "just text");

  COR_CHECK_INT(COR("--curl", "--bodyFile", path, "--path", "/status/204"), 0);
  HAS(out, "HTTP/1.1 204 No Content\n");
  HAS_NOT(out, "Content-Length");
  COR_CHECK_STR(slurp(path), "");                       // what was there is gone

  COR_CHECK_INT(COR("--curl", "--path", "/text"), 0);   // no --bodyFile: the headers alone
  HAS_NOT(out, "just text");
}



COR_TEST(aBodyFileThatCannotBeWritten)
{
  corServer();
  COR_CHECK_INT(COR("--curl", "--bodyFile", "/no/such/dir"), 2);
  COR_CHECK_STR(err, "corRequest: cannot write /no/such/dir\n");
  COR_CHECK_INT(COR("--curl", "--bodyFile", "/dev/full"), 2);
  COR_CHECK_STR(err, "corRequest: cannot write /dev/full\n");
}



//
// The reason phrases are libmicrohttpd's: a test's expected output is the same over both transports
//
COR_TEST(reasonPhrases)
{
  int known = 0;

  for (int status = 100; status < 600; status++)
  {
    if (strcmp(reasonPhrase(status), "Unknown") == 0)
      continue;
    COR_CHECK_STR(reasonPhrase(status), MHD_get_reason_phrase_for(status));
    ++known;
  }
  COR_CHECK_INT(known, 42);
  COR_CHECK_STR(reasonPhrase(299), "Unknown");
}



// -----------------------------------------------------------------------------
//
// --paths: all at once, the answers in the order they came
//
COR_TEST(severalPaths)
{
  corServer();

  COR_CHECK_INT(COR("--paths", "/slow|/status/404|/text"), 0);
  COR_CHECK_STR(out, "404 /status/404\n200 /text\n200 /slow\n");

  COR_CHECK_INT(COR("--sockets", "1", "--paths", "/slow|/status/404|/text"), 0);
  COR_CHECK_STR(out, "404 /status/404\n200 /text\n200 /slow\n");
}



COR_TEST(severalPathsNoAnswer)
{
  char* url = nobody("cor://");

  COR_CHECK_INT(REQUEST("--url", url, "--paths", "/a|/b"), 1);
  COR_CHECK_STR(out, "ERROR /a: cannot connect to the cor:// endpoint\nERROR /b: cannot connect to the cor:// endpoint\n");
  COR_CHECK_INT(REQUEST("--url", url, "--sockets", "1", "--paths", "/a|/b"), 1);
  COR_CHECK_STR(out, "ERROR /a: cannot connect to the cor:// endpoint\nERROR /b: cannot connect to the cor:// endpoint\n");
}



COR_TEST(onePathTimesOut)
{
  corServer();
  COR_CHECK_INT(COR("--sockets", "1", "--timeout", "250", "--paths", "/slow|/text"), 0);
  HAS(out, "200 /text\nERROR /slow: ");                 // the failures last
}



COR_TEST(asManyPathsAsThereIsRoomFor)
{
  char paths[33 * 6 + 1] = "/text";

  corServer();
  for (int ix = 1; ix < 33; ix++)
    strcat(paths, "|/text");
  COR_CHECK_INT(COR("--sockets", "1", "--paths", paths), 2);
  COR_CHECK_STR(err, "corRequest: more than 32 paths\n");
  COR_CHECK_STR(out, "");

  paths[32 * 6 - 1] = 0;
  COR_CHECK_INT(COR("--paths", paths), 0);
  COR_CHECK_INT(strlen(out), 32 * strlen("200 /text\n"));
}



// -----------------------------------------------------------------------------
//
// The http:// server: each connection is answered with 'answer', whole, until the client goes or 'perConnection' answers
//
static const char*   answer        = "";
static int           answerSize    = 0;               // 0: a string
static int           perConnection = 1 << 30;
static int           answerUs      = 0;               // microseconds before each
static char          httpServerUrl[64];

static struct HttpSaw                                 // what the server saw - in memory that it shares with the test
{
  int   accepted;
  int   requests;
  char  first[4096];                                  // the first request, whole
} *httpSaw;

static void* httpConnection(void* arg)
{
  int  fd = (int) (intptr_t) arg;
  char buf[4096];
  int  got = 0;

  for (int ix = 0; ix < perConnection; ix++)
  {
    ssize_t n;

    got = 0;
    do
    {
      if ((n = read(fd, buf + got, sizeof(buf) - 1 - got)) <= 0)
        goto done;
      got     += n;
      buf[got] = 0;
    } while (strstr(buf, "\r\n\r\n") == NULL);

    if (__atomic_fetch_add(&httpSaw->requests, 1, __ATOMIC_SEQ_CST) == 0)
      strcpy(httpSaw->first, buf);
    usleep(answerUs);

    int size = (answerSize > 0) ? answerSize : (int) strlen(answer);
    for (int sent = 0; sent < size; sent += n)
    {
      if ((n = send(fd, answer + sent, size - sent, MSG_NOSIGNAL)) <= 0)
        goto done;
    }
  }

done:
  close(fd);
  return NULL;
}

static void httpServer(void)
{
  int port;
  int listenFd = localListen(&port);
  int fd;

  listen(listenFd, 16);
  serverPort(port);
  while ((fd = accept(listenFd, NULL, NULL)) >= 0)
  {
    pthread_t tid;

    __atomic_fetch_add(&httpSaw->accepted, 1, __ATOMIC_SEQ_CST);
    pthread_create(&tid, NULL, httpConnection, (void*) (intptr_t) fd);
    pthread_detach(tid);
  }
}

static void httpStart(void)
{
  tmpPath("");
  if (httpSaw == NULL)
    httpSaw = mmap(NULL, sizeof(*httpSaw), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  memset(httpSaw, 0, sizeof(*httpSaw));
  snprintf(httpServerUrl, sizeof(httpServerUrl), "http://127.0.0.1:%d", serverStart(httpServer));
}

typedef struct Load
{
  int    connections;
  int    seconds;
  long   requests;
  long   errors;
  double perSecond;
  double p50;
  double p90;
  double p99;
  double max;
} Load;

static Load loadParse(void)
{
  Load l;

  COR_CHECK_INT(sscanf(out, "%d connections, %d s: %ld requests, %ld errors, %lf req/s  |  p50 %lf us  p90 %lf us  p99 %lf us  max %lf us\n",
                       &l.connections, &l.seconds, &l.requests, &l.errors, &l.perSecond, &l.p50, &l.p90, &l.p99, &l.max), 9);
  COR_CHECK((l.p50 <= l.p90) && (l.p90 <= l.p99) && (l.p99 <= l.max));
  return l;
}

#define HTTP(...)  RUN(corRequestMain, (char*) "--url", httpServerUrl, (char*) "--duration", (char*) "1", __VA_ARGS__)
#define OK_ANSWER  "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n[]"



// -----------------------------------------------------------------------------
//
// Load over HTTP: one connection each, kept
//
COR_TEST(httpLoad)
{
  answer = OK_ANSWER;
  httpStart();
  strcat(httpServerUrl, "/a:b");                      // nothing after the port is used: the path is --path

  COR_CHECK_INT(HTTP("-c", "3", "--path", "/entities?type=Office", "-H", "Accept: application/json|X-A: b"), 0);
  Load l = loadParse();
  COR_CHECK_INT(l.connections, 3);
  COR_CHECK_INT(l.seconds, 1);
  COR_CHECK_INT(l.errors, 0);
  COR_CHECK_INT(l.requests, httpSaw->requests);
  COR_CHECK((l.requests > 10) && (l.perSecond > 0) && (l.max > 0));
  COR_CHECK_INT(httpSaw->accepted, 3);

  char expected[256];
  snprintf(expected, sizeof(expected), "GET /entities?type=Office HTTP/1.1\r\nHost: %.*s\r\nAccept: application/json\r\nX-A: b\r\n\r\n", (int) strcspn(httpServerUrl + 7, "/"), httpServerUrl + 7);
  COR_CHECK_STR(httpSaw->first, expected);
}



//
// Neither an answer larger than the buffer (1 MB), nor one with a header block in its body, is an error
//
COR_TEST(httpLargeAnswer)
{
  int   size = 3 * 1024 * 1024;
  char* big  = calloc(1, size + 100);
  int   n    = sprintf(big, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n", size);

  memset(big + n, 'x', size);
  strncpy(big + n + 1000, "\r\n\r\nHTTP/1.1 500\r\nContent-Length: 7\r\n\r\n", 40);
  answer     = big;
  answerSize = n + size;
  httpStart();

  COR_CHECK_INT(HTTP("-c", "1"), 0);
  Load l = loadParse();
  COR_CHECK_INT(l.requests, httpSaw->requests);
  COR_CHECK(l.requests > 1);
  COR_CHECK_INT(l.errors, 0);
}



//
// A server that closes after each answer, and says so: another connection for the next one, and no error
//
COR_TEST(httpConnectionClose)
{
  answer        = "HTTP/1.1 200 OK\r\nConnection: close\r\ncontent-length: 2\r\n\r\n[]";
  perConnection = 1;
  answerUs      = 2000;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "1"), 0);
  COR_CHECK_INT(loadParse().errors, 0);
  COR_CHECK_INT(httpSaw->accepted, httpSaw->requests);
}



//
// ... and one that says nothing: the request is lost, an error - not the end of the program
//
COR_TEST(httpConnectionLost)
{
  answer        = OK_ANSWER;
  perConnection = 2;
  answerUs      = 1000;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "2"), 1);
  Load l = loadParse();
  COR_CHECK((l.requests > 1) && (l.errors > 0));
}



//
// A signal in the middle of a request is no error; a connection that is gone is one, and the next request has another
//
COR_TEST(httpSocketErrors)
{
  answer = OK_ANSWER;
  httpStart();

  sendErrno = EINTR;
  readErrno = EINTR;
  COR_CHECK_INT(HTTP("-c", "1"), 0);
  COR_CHECK_INT(loadParse().errors, 0);

  sendErrno = EPIPE;
  readErrno = 0;
  COR_CHECK_INT(HTTP("-c", "1"), 1);
  Load l = loadParse();
  COR_CHECK_INT(l.errors, 1);
  COR_CHECK(l.requests > 10);
  COR_CHECK_INT(httpSaw->accepted, 3);
}



COR_TEST(httpBadAnswers)
{
  const char* bad[] =
  {
    "SMTP ready, more or less\r\n\r\n",
    "HTTP/1.1\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Length: -5\r\n\r\n",
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n[]\r\n0\r\n\r\n",
    "HTTP/1.1 200 OK\r\n\r\nContent-Length: 0\r\n",       // in the body: not its length
    "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\ncut",
    "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n",
  };

  perConnection = 1;
  answerUs      = 20000;
  for (int ix = 0; ix < (int) (sizeof(bad) / sizeof(bad[0])); ix++)
  {
    answer = bad[ix];
    httpStart();
    COR_CHECK_INT(HTTP("-c", "1"), 1);
    Load l = loadParse();
    COR_CHECK_INT(l.requests, 0);
    COR_CHECK(l.errors > 0);
    COR_CHECK_INT((long long) l.max, 0);
  }

  answer = "HTTP/1.1 204 No Content\r\n\r\n";             // no length, and none needed
  perConnection = 1 << 30;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "1"), 0);
}



COR_TEST(httpHeaderWithNoEnd)
{
  char* endless = malloc(1200 * 1024 + 1);

  memset(endless, 'x', 1200 * 1024);
  memcpy(endless, "HTTP/1.1 200 OK\r\n", 17);
  endless[1200 * 1024] = 0;
  answer = endless;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "1"), 1);
  COR_CHECK_INT(loadParse().requests, 0);
}



//
// --timeout: a server that takes the request and never answers
//
COR_TEST(httpNoAnswer)
{
  answer   = "";
  answerUs = 0;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "1", "--timeout", "300"), 1);
  Load l = loadParse();
  COR_CHECK_INT(l.requests, 0);
  COR_CHECK((l.errors >= 3) && (l.errors <= 5));
}



COR_TEST(httpNobody)
{
  char* url  = nobody("http://");
  char  longHost[600];

  COR_CHECK_INT(REQUEST("--url", url, "-c", "1", "--duration", "1"), 1);
  COR_CHECK_INT(loadParse().requests, 0);

  COR_CHECK_INT(REQUEST("--url", "http://127.0.0.1:80x", "-c", "1", "--duration", "1"), 1);     // no port 80
  COR_CHECK_INT(loadParse().requests, 0);

  strcpy(longHost, "http://");
  memset(longHost + 7, 'h', 500);
  strcpy(longHost + 507, ":12345678901234567890");
  COR_CHECK_INT(REQUEST("--url", longHost, "-c", "1", "--duration", "1"), 1);
  COR_CHECK_INT(loadParse().requests, 0);
}



COR_TEST(theHttpUrl)
{
  struct { const char* url; const char* host; const char* port; } urlV[] =
  {
    { "http://a",                "a",         "80"   },
    { "http://a/x:y",            "a",         "80"   },
    { "http://a:1026",           "a",         "1026" },
    { "http://a:1026/x",         "a",         "1026" },
    { "http://a:/x",             "a",         "80"   },
    { "http://a?b:3",            "a",         "80"   },
  };

  for (int ix = 0; ix < 6; ix++)
  {
    url = (char*) urlV[ix].url;
    COR_CHECK(httpUrl());
    COR_CHECK_STR(httpHost, urlV[ix].host);
    COR_CHECK_STR(httpPort, urlV[ix].port);
    free(httpRequest);
  }
  url = (char*) "cor://a:1";
  COR_CHECK_INT(httpUrl(), false);
}



// -----------------------------------------------------------------------------
//
// --rate: the requests go out on a schedule, and a latency counts from when the request was due
//
COR_TEST(atARate)
{
  answer = OK_ANSWER;
  httpStart();
  COR_CHECK_INT(HTTP("-c", "2", "--rate", "100"), 0);
  Load l = loadParse();
  COR_CHECK((l.requests >= 60) && (l.requests <= 102));

  answerUs = 50000;                                   // 20 a second is all it can: a queue, the last one's wait almost a second
  httpStart();
  COR_CHECK_INT(HTTP("-c", "1", "--rate", "200"), 0);
  l = loadParse();
  COR_CHECK((l.requests >= 5) && (l.requests <= 21));
  COR_CHECK(l.max > 300000);
}



COR_TEST(corLoad)
{
  corServer();
  COR_CHECK_INT(COR("-c", "2", "--duration", "1"), 0);
  Load l = loadParse();
  COR_CHECK_INT(l.errors, 0);
  COR_CHECK(l.requests > 10);

  COR_CHECK_INT(COR("-c", "1", "--duration", "1", "--path", "/status/500"), 1);
  l = loadParse();
  COR_CHECK_INT(l.requests, 0);
  COR_CHECK(l.errors > 10);
}



COR_TEST(whatNoModeCanDoWithout)
{
  answer       = OK_ANSWER;
  endsAbruptly = true;
  httpStart();

  for (int ix = 1; ix <= 6; ix++)                     // the request, the workers, their latencies, buffers, and all latencies
  {
    mallocFails = ix;
    COR_CHECK_INT(HTTP("-c", "1"), 1);
    HAS(err, "corRequest: out of memory (");
    COR_CHECK_STR(out, "");
  }
  mallocFails = 7;
  COR_CHECK_INT(HTTP("-c", "1"), 0);

  mallocFails = 0;
  threadFails = true;
  COR_CHECK_INT(HTTP("-c", "1"), 1);
  COR_CHECK_STR(err, "corRequest: cannot start a thread: Resource temporarily unavailable\n");
}



// -----------------------------------------------------------------------------
//
// The command line
//
COR_TEST(theCommandLine)
{
  char* url         = nobody("cor://");
  char  headers[200] = "";

  COR_CHECK_INT(REQUEST("--path", "/a"), 1);          // corArgs' own: it ends the program
  HAS(out, "corRequest: missing required option: --url\n");
  setenv("CORREQUEST_PRETTY", "wide", 1);
  COR_CHECK(REQUEST("--url", url) > 0);
  unsetenv("CORREQUEST_PRETTY");

  COR_CHECK_INT(REQUEST("--url", url, "-X", "FETCH"), 2);
  COR_CHECK_STR(err, "corRequest: no such verb: FETCH\n");
  COR_CHECK_INT(REQUEST("--url", url, "-X", "get"), 2);

  COR_CHECK_INT(REQUEST("--url", "http://127.0.0.1:1"), 2);
  COR_CHECK_STR(err, "corRequest: an http:// URL is for load mode (-c), GET only\n");
  COR_CHECK_INT(REQUEST("--url", "http://127.0.0.1:1", "-c", "1", "-X", "POST"), 2);

  for (int ix = 0; ix < 33; ix++)
    strcat(headers, "a: b|");
  COR_CHECK_INT(REQUEST("--url", url, "-H", headers), 2);
  COR_CHECK_STR(err, "corRequest: more than 32 headers\n");
  headers[32 * 5] = 0;
  COR_CHECK_INT(REQUEST("--url", url, "-H", headers), 1);     // enough room: nobody there

  logFails = true;
  COR_CHECK_INT(REQUEST("--url", url), 2);
}
