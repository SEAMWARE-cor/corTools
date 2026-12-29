//
// FILE            corTestClientTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// corTestClient.c is in this file, its main() renamed. It runs as a thread of the test's process, on a port that the system
// gives, and the test talks to it as a broker does: over HTTP and HTTPS, over MQTT (a scripted MQTT broker, below), and as
// a bridge's transport (fakeBridge.c, a plugin that corTestClient loads).
//
#include <stdbool.h>                                  // bool
#include <stdint.h>                                   // uint64_t
#include <stdlib.h>                                   // malloc
#include <string.h>                                   // strndup
#include <pthread.h>                                  // pthread_create
#include <sys/stat.h>                                 // mkdir
#include <unistd.h>                                   // _exit
#include <mosquitto.h>                                // mosquitto_new

#include "corArgs/corArgs.h"                          // corArgsInit
#include "corLog/corLogInit.h"                        // corLogInit
#include "corRest/corRest.h"                          // corRestInit

static int               testRestInit(CorRestServiceSimplified* serviceV, int services, unsigned short port, int poolSize);
static int               testLogInit(const char* progName, const char* logDir, bool logToScreen, const char* logLevel, const char* traceLevels, bool verbose, bool fixme);
static int               testThread(pthread_t* tidP, const pthread_attr_t* attrP, void* (*func)(void*), void* arg);
static void*             testMalloc(size_t size);
static CorArgsStatus     testArgsInit(const char* progName, CorArg argV[], const char* envVarPrefix);
static struct mosquitto* testMosquittoNew(const char* id, bool clean, void* arg);

#define main           corTestClientMain
#define _exit          exit                           // the coverage is written at exit
#define corRestInit    testRestInit
#define corLogInit     testLogInit
#define pthread_create testThread
#define malloc         testMalloc
#define corArgsInit    testArgsInit
#define mosquitto_new  testMosquittoNew
#include "../corTestClient.c"
#undef main
#undef _exit
#undef corRestInit
#undef corLogInit
#undef pthread_create
#undef malloc
#undef corArgsInit
#undef mosquitto_new

#include <openssl/evp.h>                              // EVP_RSA_gen
#include <openssl/pem.h>                              // PEM_write_PrivateKey
#include <openssl/ssl.h>                              // SSL_connect
#include <openssl/x509.h>                             // X509_new

#include "fakeBridge.h"
#include "run.h"



// -----------------------------------------------------------------------------
//
// What corTestClient calls: the real thing, but for what the test wants to fail - and port 0, whatever --port is
//
static int   clientPort    = 0;                       // where corTestClient listens; 0: not yet
static int   portAsked     = 0;
static int   portPipe      = -1;                      // a corTestClient in a process of its own: its port is written here
static bool  restFails     = false;
static bool  logFails      = false;
static bool  argsFail      = false;
static bool  threadFails   = false;
static bool  mallocFails   = false;
static bool  mosqFails     = false;
static bool  traceOff      = false;

static int testRestInit(CorRestServiceSimplified* serviceV, int services, unsigned short port, int poolSize)
{
  if (restFails == true)
    return -1;
  if (corRestInit(serviceV, services, 0, poolSize) != 0)
    return -1;

  portAsked = port;
  int listening = portListening();
  if (portPipe != -1)
    COR_CHECK_INT(write(portPipe, &listening, sizeof(listening)), sizeof(listening));
  __atomic_store_n(&clientPort, listening, __ATOMIC_SEQ_CST);
  return 0;
}

static int testLogInit(const char* progName, const char* logDir, bool logToScreen, const char* logLevel, const char* traceLevels, bool verbose, bool fixme)
{
  COR_CHECK_STR(progName, "corTestClient");
  COR_CHECK_STR(logDir, "/tmp");
  traceOff = (traceLevels[0] == 0);
  return (logFails == true) ? -1 : corLogInit(progName, tmpDir, logToScreen, logLevel, traceLevels, verbose, fixme);
}

static int testThread(pthread_t* tidP, const pthread_attr_t* attrP, void* (*func)(void*), void* arg)
{
  return (threadFails == true) ? EAGAIN : pthread_create(tidP, attrP, func, arg);
}

static void* testMalloc(size_t size)
{
  return (mallocFails == true) ? NULL : malloc(size);
}

static CorArgsStatus testArgsInit(const char* progName, CorArg argV[], const char* envVarPrefix)
{
  COR_CHECK_STR(progName, (strcmp(progName, "tool") == 0) ? "tool" : "corTestClient");       // no path
  return (argsFail == true) ? CorArgsInvalidConfigItem : corArgsInit(progName, argV, envVarPrefix);
}

static struct mosquitto* testMosquittoNew(const char* id, bool clean, void* arg)
{
  return (mosqFails == true) ? NULL : mosquitto_new(id, clean, arg);
}

static const char* logText(void)
{
  return slurp(tmpPath("corTestClient.log"));
}

#define LOGGED(part)  COR_CHECK_STR((strstr(logText(), (part)) != NULL) ? (part) : "not in the log", (part))



// -----------------------------------------------------------------------------
//
// START("--option", ...) - corTestClient running, as a thread
//
static char* clientArgV[32];

static void* clientThread(void* arg)
{
  int argC = 0;

  while (clientArgV[argC] != NULL)
    ++argC;
  corTestClientMain(argC, clientArgV);
  return arg;
}

static void start(const char* argV[])
{
  pthread_t tid;

  for (int ix = 0; argV[ix] != NULL; ix++)
    clientArgV[ix] = strdup(argV[ix]);
  tmpPath("");
  pthread_create(&tid, NULL, clientThread, NULL);
  pthread_detach(tid);
  while (__atomic_load_n(&clientPort, __ATOMIC_SEQ_CST) == 0)       // the test's alarm ends it, if never
    usleep(1000);
}

#define START(...)  start((const char*[]) { "/bin/corTestClient", ##__VA_ARGS__, NULL })



// -----------------------------------------------------------------------------
//
// http - one request to corTestClient: the answer's status, its body in 'body'; -1: the connection was closed instead
//
static char body[256 * 1024];

static int clientConnect(void)
{
  struct sockaddr_in addr;
  int                fd = socket(AF_INET, SOCK_STREAM, 0);

  memset(&addr, 0, sizeof(addr));
  addr.sin_family      = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port        = htons(clientPort);
  COR_CHECK_INT(connect(fd, (struct sockaddr*) &addr, sizeof(addr)), 0);
  return fd;
}

static int answerParse(char* buf)
{
  char* end    = strstr(buf, "\r\n\r\n");
  int   status = -1;

  body[0] = 0;
  if (end == NULL)
    return -1;
  sscanf(buf, "HTTP/1.1 %d", &status);
  strcpy(body, end + 4);
  return status;
}

static int httpAs(const char* contentType, const char* verb, const char* path, const char* payload)
{
  int   size = strlen(path) + strlen(payload) + 512;
  char* buf  = malloc(sizeof(body) + size);
  int   fd   = clientConnect();
  int   len  = snprintf(buf, size, "%s %s HTTP/1.1\r\nHost: test\r\nConnection: close\r\nX-Test: a b\r\n", verb, path);
  int   got  = 0;

  if (payload[0] != 0)
    len += snprintf(buf + len, size - len, "Content-Type: %s\r\nContent-Length: %d\r\n", contentType, (int) strlen(payload));
  len += snprintf(buf + len, size - len, "\r\n%s", payload);
  COR_CHECK_INT(send(fd, buf, len, MSG_NOSIGNAL), len);

  for (ssize_t n; (n = read(fd, buf + got, sizeof(body) - 1 - got)) > 0; )
    got += n;
  buf[got] = 0;
  close(fd);

  int status = answerParse(buf);
  free(buf);
  return status;
}

static int http(const char* verb, const char* path, const char* payload)
{
  return httpAs("application/json", verb, path, payload);
}

#define GET(path)            http("GET", path, "")
#define POST(path, payload)  http("POST", path, payload)

static const char* dump(void)
{
  COR_CHECK_INT(GET("/dump"), 200);
  return body;
}

static long long msNow(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}



// -----------------------------------------------------------------------------
//
// The accumulator
//
COR_TEST(aDump)
{
  START("--port", "7999");
  COR_CHECK_INT(portAsked, 7999);
  COR_CHECK_STR(dump(), "[]");

  COR_CHECK_INT(POST("/notify?a=1&b", "{\"id\":\"urn:N:1\",\"data\":[{\"temp\":21.5},null,true]}"), 200);
  COR_CHECK_STR(body, "");
  HAS(dump(), "[{\"verb\":\"POST\",\"url\":\"/notify\",\"headers\":{");
  HAS(body, "\"X-Test\":\"a b\"");
  HAS(body, "\"params\":{\"a\":\"1\",\"b\":\"");
  HAS(body, "\"body\":{\"id\":\"urn:N:1\",\"data\":[{\"temp\":21.5},null,true]}}]");

  COR_CHECK_STR(dump(), "[]");                        // read is gone

  COR_CHECK_INT(http("PATCH",  "/x", "[1]"), 200);
  COR_CHECK_INT(http("PUT",    "/x", "{}"),  200);
  COR_CHECK_INT(http("DELETE", "/x", ""),    200);
  COR_CHECK_INT(GET("/entities?type=Office"), 200);
  COR_CHECK_STR(body, "[]");
  COR_CHECK_INT(GET("/count"), 200);
  COR_CHECK_STR(body, "4");
  HAS(dump(), "{\"verb\":\"PATCH\",");
  HAS(body, "{\"verb\":\"PUT\",");
  HAS(body, "{\"verb\":\"DELETE\",");
  HAS(body, "\"url\":\"/entities\",");
  HAS(body, "\"params\":{\"type\":\"Office\"}}]");
  GET("/count");
  COR_CHECK_STR(body, "0");
}



//
// A body of any media type, as a string: the notifications of other APIs
//
COR_TEST(aBodyThatIsNoJson)
{
  START();
  COR_CHECK_INT(httpAs("text/plain", "POST", "/n", "temp is \"21\""), 200);
  HAS(dump(), "\"body\":\"temp is \\\"21\\\"\"}]");
  COR_CHECK_INT(httpAs("application/geo+json", "POST", "/n", "{\"type\":\"FeatureCollection\"}"), 200);
  HAS(dump(), "\"body\":{\"type\":\"FeatureCollection\"}}]");
}



//
// The broker's question for the alias is counted apart, and is in no dump
//
COR_TEST(theAliasProbe)
{
  START();
  COR_CHECK_INT(GET("/ngsi-ld/v1/info/sourceIdentity"), 200);
  COR_CHECK_INT(GET("/info/sourceIdentity"), 200);
  COR_CHECK_INT(GET("/info/sourceIdentity/x"), 200);
  COR_CHECK_INT(GET("/x"), 200);
  GET("/probeCount");
  COR_CHECK_STR(body, "2");
  GET("/count");
  COR_CHECK_STR(body, "2");
  dump();
  GET("/probeCount");
  COR_CHECK_STR(body, "2");
}



static void* notifier(void* arg)
{
  for (int ix = 0; ix < 50; ix++)
  {
    http("POST", "/n", "{\"a\":1}");
    ftBridgeSampleIn("b", "e", "{}", 1);
  }
  return arg;
}

COR_TEST(notificationsAtOnce)
{
  pthread_t tidV[4];
  int       dumped = 0;

  START("--threads", "4");
  for (int ix = 0; ix < 4; ix++)
    pthread_create(&tidV[ix], NULL, notifier, NULL);
  for (int ix = 0; ix < 4; ix++)
    pthread_join(tidV[ix], NULL);
  GET("/count");
  COR_CHECK_STR(body, "400");
  for (const char* p = dump(); (p = strstr(p, "\"X-Test\"")) != NULL; ++p)
    ++dumped;
  COR_CHECK_INT(dumped, 200);
}



// -----------------------------------------------------------------------------
//
// --status, --delay, --discard, --traceLevels
//
COR_TEST(aStatus)
{
  START("--status", "503", "--traceLevels", "");
  COR_CHECK(traceOff);
  const char* expected = "{\"type\":\"https://uri.etsi.org/ngsi-ld/errors/InternalError\",\"title\":\"Mock Error\",\"detail\":\"corTestClient configured with --status 503\"}";
  COR_CHECK_INT(POST("/n", "{}"), 503);
  COR_CHECK_STR(body, expected);
  COR_CHECK_INT(GET("/x"), 503);
  COR_CHECK_STR(body, expected);
  COR_CHECK_INT(GET("/count"), 200);
  COR_CHECK_STR(body, "2");
}



COR_TEST(created)
{
  START("--status", "201");
  COR_CHECK_INT(POST("/entities", "{}"), 201);
  COR_CHECK_INT(GET("/entities"), 200);               // no GET creates anything
}



COR_TEST(aDelay)
{
  START("--delay", "150");
  long long t0 = msNow();
  COR_CHECK_INT(POST("/n", "{}"), 200);
  COR_CHECK(msNow() - t0 >= 150);
  t0 = msNow();
  COR_CHECK_INT(GET("/x"), 200);
  COR_CHECK(msNow() - t0 >= 150);
}



COR_TEST(discard)
{
  START("--discard", "--status", "204", "--delay", "100");
  long long t0 = msNow();
  COR_CHECK_INT(POST("/n", "{\"a\":1}"), 204);
  COR_CHECK(msNow() - t0 >= 100);
  GET("/count");
  COR_CHECK_STR(body, "1");
}



// -----------------------------------------------------------------------------
//
// Programmed replies
//
COR_TEST(aMockReply)
{
  START();
  COR_CHECK_INT(POST("/mock/reply", "{\"verb\":\"POST\",\"path\":\"/attrs/\",\"body\":{\"notUpdated\":[1,\"x\"]},\"status\":207}"), 201);
  COR_CHECK_INT(POST("/entities/urn:Office:1/attrs/temp", "{}"), 207);
  COR_CHECK_STR(body, "{\"notUpdated\":[1,\"x\"]}");
  COR_CHECK_INT(POST("/entities", "{}"), 200);
  COR_CHECK_INT(http("PATCH", "/entities/urn:Office:1/attrs/temp", "{}"), 200);

  COR_CHECK_INT(POST("/mock/reply", "{\"verb\":\"GET\",\"path\":\"/e\",\"status\":502,\"raw\":\"{ not JSON\"}"), 201);
  COR_CHECK_INT(GET("/entities"), 502);
  COR_CHECK_STR(body, "{ not JSON");

  COR_CHECK_INT(POST("/mock/reply", "{\"verb\":\"GET\",\"path\":\"/e\",\"status\":204}"), 201);         // the last one first
  COR_CHECK_INT(GET("/entities"), 204);
  COR_CHECK_STR(body, "");

  COR_CHECK(ftStubMatch(NULL, "/entities") == NULL);
  COR_CHECK(ftStubMatch("GET", NULL) == NULL);

  COR_CHECK_INT(http("DELETE", "/mock/reply", ""), 204);
  COR_CHECK_INT(GET("/entities"), 200);
  COR_CHECK_INT(http("DELETE", "/mock/reply", ""), 204);
}



//
// What is left out: POST, any path, 200, no body. What is no reply at all: a 400
//
COR_TEST(mockReplyDefaults)
{
  START("--status", "500");
  COR_CHECK_INT(POST("/mock/reply", "{}"), 201);
  COR_CHECK_INT(POST("/n", "{}"), 200);
  COR_CHECK_INT(GET("/n"), 500);
  http("DELETE", "/mock/reply", "");

  COR_CHECK_INT(POST("/mock/reply", "{\"verb\":1,\"path\":2,\"status\":\"x\",\"raw\":3,\"delayMs\":\"x\"}"), 201);
  COR_CHECK_INT(POST("/n", "{}"), 200);
  http("DELETE", "/mock/reply", "");

  COR_CHECK_INT(httpAs("text/plain", "POST", "/mock/reply", "verb=GET"), 400);
  COR_CHECK_INT(POST("/mock/reply", "{\"status\":0}"), 400);
  COR_CHECK_INT(POST("/mock/reply", "{\"status\":100}"), 400);
  COR_CHECK_INT(POST("/mock/reply", "{\"status\":4294967496}"), 400);
  COR_CHECK_INT(POST("/n", "{}"), 500);
}



//
// The delay is of the one path, and the replies can change while it lasts
//
static void* delayed(void* arg)
{
  char* answer = malloc(1024);

  int   fd  = clientConnect();
  int   got = 0;
  dprintf(fd, "GET /slow HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
  for (ssize_t n; (n = read(fd, answer + got, 1023 - got)) > 0; )
    got += n;
  answer[got] = 0;
  close(fd);
  return answer;
}

COR_TEST(aMockReplyWithADelay)
{
  pthread_t tid;
  char*     answer;

  START();
  COR_CHECK_INT(POST("/mock/reply", "{\"verb\":\"GET\",\"path\":\"/slow\",\"status\":504,\"delayMs\":300,\"body\":\"late\"}"), 201);

  long long t0 = msNow();
  pthread_create(&tid, NULL, delayed, NULL);
  usleep(100000);
  COR_CHECK_INT(GET("/fast"), 200);
  COR_CHECK_INT(http("DELETE", "/mock/reply", ""), 204);
  COR_CHECK(msNow() - t0 < 300);
  pthread_join(tid, (void**) &answer);
  COR_CHECK(msNow() - t0 >= 300);
  HAS(answer, "HTTP/1.1 504 ");
  HAS(answer, "\r\n\r\n\"late\"");
  free(answer);

  COR_CHECK_INT(POST("/mock/reply", "{\"delayMs\":-1}"), 201);
  COR_CHECK_INT(POST("/n", "{}"), 200);
}



//
// /die: no answer, the program ends - and its port is free
//
COR_TEST(die)
{
  int fdV[2];
  int status = -1;

  COR_CHECK_INT(pipe(fdV), 0);
  tmpPath("");
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0)
  {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    portPipe = fdV[1];
    corTestClientMain(1, (char*[]) { (char*) "corTestClient", NULL });
  }
  COR_CHECK_INT(read(fdV[0], &clientPort, sizeof(clientPort)), sizeof(clientPort));
  COR_CHECK_INT(GET("/die"), -1);
  waitpid(pid, &status, 0);
  COR_CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0));
}



// -----------------------------------------------------------------------------
//
// HTTPS
//
static char* certificate(const char* name, bool key)
{
  static EVP_PKEY* pkeyP = NULL;
  char*            path  = tmpPath(name);
  FILE*            fP    = fopen(path, "w");

  if (pkeyP == NULL)
    pkeyP = EVP_RSA_gen(2048);

  if (key == true)
    PEM_write_PrivateKey(fP, pkeyP, NULL, NULL, 0, NULL, NULL);
  else
  {
    X509* xP = X509_new();

    ASN1_INTEGER_set(X509_get_serialNumber(xP), 1);
    X509_gmtime_adj(X509_getm_notBefore(xP), 0);
    X509_gmtime_adj(X509_getm_notAfter(xP), 3600);
    X509_set_pubkey(xP, pkeyP);
    X509_NAME_add_entry_by_txt(X509_get_subject_name(xP), "CN", MBSTRING_ASC, (unsigned char*) "localhost", -1, -1, 0);
    X509_set_issuer_name(xP, X509_get_subject_name(xP));
    X509_sign(xP, pkeyP, EVP_sha256());
    PEM_write_X509(fP, xP);
    X509_free(xP);
    EVP_PKEY_free(pkeyP);
    pkeyP = NULL;
  }
  fclose(fP);
  return path;
}

COR_TEST(https)
{
  char* key  = certificate("key.pem", true);
  char* cert = certificate("cert.pem", false);
  char  buf[2048];
  int   got = 0;

  START("--httpsKey", key, "--httpsCertificate", cert);

  int      fd   = clientConnect();
  SSL_CTX* ctxP = SSL_CTX_new(TLS_client_method());
  SSL*     sslP = SSL_new(ctxP);

  SSL_set_fd(sslP, fd);
  COR_CHECK_INT(SSL_connect(sslP), 1);
  const char* request = "POST /n HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}";
  COR_CHECK_INT(SSL_write(sslP, request, strlen(request)), strlen(request));
  for (int n; (n = SSL_read(sslP, buf + got, sizeof(buf) - 1 - got)) > 0; )
    got += n;
  buf[got] = 0;
  COR_CHECK_INT(answerParse(buf), 200);
  SSL_free(sslP);
  SSL_CTX_free(ctxP);
  close(fd);
  COR_CHECK_INT(dumpCount, 1);
}



// -----------------------------------------------------------------------------
//
// What it does not start with
//
#define REFUSED(message, ...)                                      \
  do                                                               \
  {                                                                \
    COR_CHECK_INT(RUN(corTestClientMain, ##__VA_ARGS__), 1);       \
    COR_CHECK_STR(err, message);                                   \
  } while (0)

COR_TEST(doesNotStart)
{
  char* empty = tmpFile("empty.pem", "");
  char* key   = tmpFile("key.pem", "a key");

  endsAbruptly = true;
  REFUSED("corTestClient: HTTPS needs both --httpsKey and --httpsCertificate\n", "--httpsKey", key);
  REFUSED("corTestClient: HTTPS needs both --httpsKey and --httpsCertificate\n", "--httpsCertificate", key);
  REFUSED("corTestClient: cannot open '/no/such'\n", "--httpsKey", "/no/such", "--httpsCertificate", key);
  REFUSED("corTestClient: cannot open '/no/such'\n", "--httpsKey", key, "--httpsCertificate", "/no/such");

  char expected[256];
  snprintf(expected, sizeof(expected), "corTestClient: '%s' has unreasonable size 0\n", empty);
  REFUSED(expected, "--httpsKey", empty, "--httpsCertificate", key);

  COR_CHECK_INT(truncate(empty, 65537), 0);
  snprintf(expected, sizeof(expected), "corTestClient: '%s' has unreasonable size 65537\n", empty);
  REFUSED(expected, "--httpsKey", empty, "--httpsCertificate", key);

  mallocFails = true;
  snprintf(expected, sizeof(expected), "corTestClient: short read on '%s'\ncorTestClient: short read on '%s'\n", key, key);
  REFUSED(expected, "--httpsKey", key, "--httpsCertificate", key);
  mallocFails = false;

  restFails = true;
  REFUSED("corTestClient: corRestInit failed on port 7702\n", "--port", "7702");
  restFails = false;

  logFails = true;
  REFUSED("corLogInit failed\n");
  logFails = false;

  argsFail = true;
  REFUSED("corArgsInit failed\n");
  argsFail = false;

  threadFails = true;
  REFUSED("corTestClient: failed to start MQTT listener thread\n", "--mqttPort", "1");
  threadFails = false;

  setenv("CORTESTCLIENT_PORT", "http", 1);
  COR_CHECK_INT(RUN(corTestClientMain), 1);
  HAS(err, "failed\n");
  unsetenv("CORTESTCLIENT_PORT");

  COR_CHECK_INT(run(corTestClientMain, (char*[]) { (char*) "corTestClient", (char*) "--port", (char*) "0", NULL }), 1);   // a port is 1-65535
}



// -----------------------------------------------------------------------------
//
// The MQTT broker: CONNECT, SUBSCRIBE and PUBLISH, as much of MQTT 3.1.1 as corTestClient sees
//
static int   mqttPort     = 0;
static int   mqttListenFd = -1;
static int   mqttFd       = -1;                       // the connection, once subscribed
static int   mqttRefuse   = 0;                        // CONNACK's return code
static int   mqttGranted  = 0;                        // SUBACK's
static bool  mqttSilent   = false;                    // no SUBACK
static char  mqttSaw[4096] = "";                      // what it was sent, a line each

static bool readAll(int fd, unsigned char* buf, int size)
{
  for (int got = 0, n; got < size; got += n)
    if ((n = read(fd, buf + got, size - got)) <= 0)
      return false;
  return true;
}

static void* mqttBroker(void* arg)
{
  static unsigned char packet[256 * 1024];
  unsigned char        type;
  unsigned char        b;
  int                  fd;

  while ((fd = accept(mqttListenFd, NULL, NULL)) >= 0)
  {
    while (readAll(fd, &type, 1) == true)
    {
      int size = 0;

      if (type == 0x16)                               // TLS: not what it speaks
      {
        strcpy(mqttSaw, "a TLS handshake\n");
        send(fd, "what is this?", 13, MSG_NOSIGNAL);
        while (read(fd, packet, sizeof(packet)) > 0)
          ;
        break;
      }
      for (int shift = 0; ; shift += 7)
      {
        if (readAll(fd, &b, 1) == false)
          break;
        size |= (b & 0x7f) << shift;
        if (b < 0x80)
          break;
      }
      if (readAll(fd, packet, size) == false)
        break;

      char* saw = mqttSaw + strlen(mqttSaw);

      if (type == 0x10)
      {
        int id = 10, idLen = packet[10] * 256 + packet[11];
        int user = id + 2 + idLen;

        if (packet[7] & 0x80)
        {
          int uLen = packet[user] * 256 + packet[user + 1];
          int pass = user + 2 + uLen;
          sprintf(saw, "connect %.*s/%.*s\n", uLen, packet + user + 2, packet[pass] * 256 + packet[pass + 1], packet + pass + 2);
        }
        else
          strcpy(saw, "connect\n");
        send(fd, (unsigned char[]) { 0x20, 2, 0, mqttRefuse }, 4, MSG_NOSIGNAL);
      }
      else if (type == 0x82)
      {
        sprintf(saw, "subscribe %.*s\n", packet[2] * 256 + packet[3], packet + 4);
        if (mqttSilent == false)
          send(fd, (unsigned char[]) { 0x90, 3, packet[0], packet[1], mqttGranted }, 5, MSG_NOSIGNAL);
        __atomic_store_n(&mqttFd, fd, __ATOMIC_SEQ_CST);
      }
      else if ((type & 0xF6) == 0x32)                 // PUBLISH, QoS 1
      {
        int tLen = packet[0] * 256 + packet[1];
        send(fd, (unsigned char[]) { 0x40, 2, packet[2 + tLen], packet[3 + tLen] }, 4, MSG_NOSIGNAL);
        sprintf(saw, "publish %.*s (%d) %.*s\n", tLen, packet + 2, size - tLen - 4, (size - tLen - 4 < 100) ? size - tLen - 4 : 20, packet + 4 + tLen);
      }
    }
    close(fd);
  }
  return arg;
}

static char* mqttStart(void)
{
  static char port[16];
  pthread_t   tid;

  mqttListenFd = localListen(&mqttPort);
  listen(mqttListenFd, 4);
  pthread_create(&tid, NULL, mqttBroker, NULL);
  pthread_detach(tid);
  snprintf(port, sizeof(port), "%d", mqttPort);
  return port;
}

static void mqttSend(unsigned char type, const char* topic, const char* payload, int payloadLen)
{
  unsigned char packet[256];
  int           tLen = strlen(topic);

  packet[0] = type;
  packet[1] = 2 + tLen + payloadLen;
  packet[2] = 0;
  packet[3] = tLen;
  memcpy(packet + 4, topic, tLen);
  memcpy(packet + 4 + tLen, payload, payloadLen);
  COR_CHECK_INT(send(mqttFd, packet, 4 + tLen + payloadLen, MSG_NOSIGNAL), 4 + tLen + payloadLen);
}

static const char* mqttReady(const char* until)       // as the harness: asked until it is what is waited for
{
  for (int ix = 0; ix < 800; ix++)
  {
    GET("/mqttReady");
    if (strcmp(body, until) == 0)
      break;
    usleep(10000);
  }
  return body;
}

static const char* mqttSawWait(const char* what)
{
  for (int ix = 0; (ix < 500) && (strstr(mqttSaw, what) == NULL); ix++)
    usleep(10000);
  return mqttSaw;
}



COR_TEST(mqttMessages)
{
  START("--mqttPort", mqttStart(), "--mqttTopic", "plant/#", "--mqttUser", "tester", "--mqttPassword", "s3cret");
  COR_CHECK_STR(mqttReady("1"), "1");
  COR_CHECK_STR(mqttSaw, "connect tester/s3cret\nsubscribe plant/#\n");

  mqttSend(0x30, "plant/tank1/level", "{\"v\":42}", 8);
  mqttSend(0x31, "plant/tank1/state", "running", 7);    // retained
  mqttSend(0x30, "plant/tank2/level", "", 0);           // nothing in it: not dumped
  mqttSend(0x30, "plant/last", "x\"y", 3);
  while (dumpCount < 3)
    usleep(1000);
  COR_CHECK_STR(flat(dump()), "[{\"verb\":\"MQTT\",\"url\":\"plant/tank1/level\",\"body\":\"{\\\"v\\\":42}\"},"
                        "{\"verb\":\"MQTT\",\"url\":\"plant/tank1/state\",\"retain\":true,\"body\":\"running\"},"
                        "{\"verb\":\"MQTT\",\"url\":\"plant/last\",\"body\":\"x\\\"y\"}]");
}



COR_TEST(mqttPublish)
{
  char* big = malloc(100 * 1024);

  START("--mqttPort", mqttStart());
  COR_CHECK_STR(mqttReady("1"), "1");
  HAS(mqttSaw, "subscribe #\n");

  COR_CHECK_INT(POST("/mqtt/publish", "{\"payload\":{\"a\":[1,2.5]},\"topic\":\"plant/a\"}"), 204);
  HAS(mqttSawWait("publish plant/a"), "publish plant/a (13) {\"a\":[1,2.5]}\n");
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/b\",\"text\":\"on\"}"), 204);
  HAS(mqttSawWait("publish plant/b"), "publish plant/b (2) on\n");
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/c\",\"payload\":\"on\"}"), 204);
  HAS(mqttSawWait("publish plant/c"), "publish plant/c (4) \"on\"\n");

  int n = sprintf(big, "{\"topic\":\"plant/big\",\"payload\":\"");
  memset(big + n, 'x', 50000);
  strcpy(big + n + 50000, "\"}");
  COR_CHECK_INT(POST("/mqtt/publish", big), 204);
  HAS(mqttSawWait("publish plant/big"), "publish plant/big (50002) \"xxxx");
  free(big);

  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/+\",\"text\":\"x\"}"), 500);        // no topic to publish on
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/a\"}"), 400);
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/a\",\"text\":1}"), 400);
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":1,\"text\":\"x\"}"), 400);
  COR_CHECK_INT(POST("/mqtt/publish", "{\"text\":\"x\"}"), 400);
  COR_CHECK_INT(httpAs("text/plain", "POST", "/mqtt/publish", "x"), 400);
}



COR_TEST(noMqtt)
{
  START();
  GET("/mqttReady");
  COR_CHECK_STR(body, "1");                           // none asked for: nothing to wait for
  COR_CHECK_INT(POST("/mqtt/publish", "{\"topic\":\"plant/a\",\"text\":\"x\"}"), 503);
}



//
// /mqttReady: 0 until the broker has said yes to the subscription, -1 when it never will
//
COR_TEST(mqttNotYet)
{
  mqttSilent = true;
  START("--mqttPort", mqttStart());
  mqttSawWait("subscribe");
  usleep(50000);
  GET("/mqttReady");
  COR_CHECK_STR(body, "0");
}

COR_TEST(mqttRefused)
{
  mqttRefuse = 5;
  START("--mqttPort", mqttStart());
  COR_CHECK_STR(mqttReady("-1"), "-1");
  HAS_NOT(mqttSaw, "subscribe");
}

COR_TEST(mqttSubscriptionRefused)
{
  mqttGranted = 0x80;
  START("--mqttPort", mqttStart());
  COR_CHECK_STR(mqttReady("-1"), "-1");
}

COR_TEST(mqttNoSuchTopic)
{
  START("--mqttPort", mqttStart(), "--mqttTopic", "a/#/b");
  COR_CHECK_STR(mqttReady("-1"), "-1");
  HAS_NOT(mqttSaw, "subscribe");
}

COR_TEST(mqttNoBroker)
{
  char port[16];

  localListen(&mqttPort);
  snprintf(port, sizeof(port), "%d", mqttPort);
  START("--mqttPort", port);
  GET("/mqttReady");
  COR_CHECK_STR(body, "0");
  COR_CHECK_STR(mqttReady("-1"), "-1");               // after 5 seconds
}

COR_TEST(mqttNoClient)
{
  mosqFails = true;
  START("--mqttPort", mqttStart());
  COR_CHECK_STR(mqttReady("-1"), "-1");
}

//
// --mqttTls: what the broker gets first is a TLS handshake (0x16) - and one that does not answer it is given up on
//
COR_TEST(mqttTls)
{
  START("--mqttPort", mqttStart(), "--mqttTls");
  COR_CHECK_STR(mqttReady("-1"), "-1");
  COR_CHECK_STR(mqttSaw, "a TLS handshake\n");
}

COR_TEST(mqttNothing)
{
  mqttOnMessage(NULL, NULL, NULL);
  COR_CHECK_INT(dumpCount, 0);
}



// -----------------------------------------------------------------------------
//
// The bridge plugin's side - fakeBridge.h
//
const char*               fakeBridgeMode    = "";
const BridgeBroker*       fakeBridgeBroker  = NULL;
BridgeServiceRequestFunc  fakeBridgeHandler = NULL;
static char               fakeSaw[200 * 1024] = "";

void fakeBridgeSaw(const char* what, const char* detail)
{
  sprintf(fakeSaw + strlen(fakeSaw), "%s: %s\n", what, detail);
}

#define CONFIG "{\"fake\":{\"ngsild\":{\"topics\":{\"rt/a\":{},\"rt/b\":{}},\"services\":{\"add\":{},\"sub\":{}}}},\"dds\":{\"ngsild\":{\"topics\":{\"dds/a\":1}}}}"



COR_TEST(aBridge)
{
  char* big = malloc(100 * 1024);

  START("--bridges", TEST_PLUGIN, "--bridgeConfig", tmpFile("bridges.json", CONFIG));
  COR_CHECK_STR(fakeSaw, "abi: ok\ninit: with a file\ntopic: rt/a\ntopic: rt/b\nservice: add\nservice: sub\n");
  LOGGED("hosting bridge 'fake'");

  // out: a value on the transport
  fakeSaw[0] = 0;
  COR_CHECK_INT(POST("/bridge/publish", "{\"payload\":{\"x\":1.5},\"endpoint\":\"rt/a\"}"), 204);
  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":\"rt/b\",\"payload\":7,\"more\":1}"), 204);
  COR_CHECK_STR(fakeSaw, "rt/a: {\"x\":1.5}\nrt/b: 7\n");

  fakeSaw[0] = 0;
  int n = sprintf(big, "{\"endpoint\":\"rt/a\",\"payload\":\"");
  memset(big + n, 'x', 50000);
  strcpy(big + n + 50000, "\"}");
  COR_CHECK_INT(POST("/bridge/publish", big), 204);
  COR_CHECK_INT(strlen(fakeSaw), strlen("rt/a: \"\"\n") + 50000);
  free(big);

  fakeBridgeMode = "p";
  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":\"rt/a\",\"payload\":1}"), 502);

  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":\"rt/a\"}"), 400);
  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":1,\"payload\":1}"), 400);
  COR_CHECK_INT(POST("/bridge/publish", "{\"payload\":1}"), 400);
  COR_CHECK_INT(httpAs("text/plain", "POST", "/bridge/publish", "x"), 400);

  // in: what arrives on the transport is dumped
  COR_CHECK_INT(fakeBridgeBroker->abiVersion, BRIDGE_ABI_VERSION);
  COR_CHECK_INT(fakeBridgeBroker->sampleIn("fake", "rt/a", "{\"x\":1}", 17), BRIDGE_OK);
  COR_CHECK_INT(fakeBridgeBroker->sampleIn(NULL, NULL, NULL, 0), BRIDGE_OK);
  COR_CHECK_INT(fakeBridgeBroker->sampleQualifiedIn("fake", "add", "urn:d1", "reply", "3", 18), BRIDGE_OK);
  COR_CHECK_INT(fakeBridgeBroker->sampleQualifiedIn(NULL, NULL, NULL, NULL, NULL, 0), BRIDGE_OK);
  COR_CHECK_STR(flat(dump()), "[{\"bridge\":\"fake\",\"endpoint\":\"rt/a\",\"payload\":\"{\\\"x\\\":1}\",\"publishTime\":17},"
                        "{\"bridge\":\"?\",\"endpoint\":\"?\",\"payload\":\"\"},"
                        "{\"bridge\":\"fake\",\"endpoint\":\"add\",\"payload\":\"3\",\"subAttribute\":\"reply\",\"datasetId\":\"urn:d1\",\"publishTime\":18},"
                        "{\"bridge\":\"?\",\"endpoint\":\"?\",\"payload\":\"\"}]");

  fakeBridgeBroker->logFunction(BRIDGE_LOG_ERROR,   "fake.c", 1, "func", "an error 100%s");
  fakeBridgeBroker->logFunction(BRIDGE_LOG_WARNING, "fake.c", 2, "func", "a warning");
  fakeBridgeBroker->logFunction(BRIDGE_LOG_INFO,    "fake.c", 3, "func", "a line");
  fakeBridgeBroker->logFunction(BRIDGE_LOG_DEBUG,   "fake.c", 4, "func", "a detail");
  LOGGED("an error 100%s");
  LOGGED("a warning");
  LOGGED("a line");
  LOGGED("a detail");
}



//
// A service: asked, it answers what the test told it to
//
COR_TEST(aService)
{
  char* big = malloc(100 * 1024);

  START("--bridges", TEST_PLUGIN, "--bridgeConfig", tmpFile("bridges.json", CONFIG));

  fakeSaw[0] = 0;
  COR_CHECK_INT(fakeBridgeHandler("fake", "add", "{\"a\":1}", 42, 19), BRIDGE_OK);
  COR_CHECK_STR(fakeSaw, "");                         // no answer set
  LOGGED("asked on 'add' with no answer set");
  COR_CHECK_STR(flat(dump()), "[{\"bridge\":\"fake\",\"endpoint\":\"add\",\"kind\":\"serviceRequest\",\"payload\":\"{\\\"a\\\":1}\",\"publishTime\":19}]");
  COR_CHECK_INT(fakeBridgeHandler(NULL, NULL, NULL, 42, 0), BRIDGE_OK);
  COR_CHECK_STR(flat(dump()), "[{\"bridge\":\"?\",\"endpoint\":\"?\",\"kind\":\"serviceRequest\",\"payload\":\"\"}]");

  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"payload\":{\"sum\":3},\"endpoint\":\"add\"}"), 204);
  COR_CHECK_INT(fakeBridgeHandler("fake", "add", "{}", 42, 0), BRIDGE_OK);
  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"endpoint\":\"add\",\"payload\":4}"), 204);        // another answer, from now on
  COR_CHECK_INT(fakeBridgeHandler(NULL, "add", "{}", 42, 0), BRIDGE_OK);
  COR_CHECK_STR(fakeSaw, "reply: {\"sum\":3}\nreply: 4\n");

  fakeSaw[0] = 0;
  int n = sprintf(big, "{\"endpoint\":\"add\",\"payload\":\"");
  memset(big + n, 'x', 50000);
  strcpy(big + n + 50000, "\"}");
  COR_CHECK_INT(POST("/bridge/serviceReply", big), 204);
  COR_CHECK_INT(fakeBridgeHandler("fake", "add", "{}", 42, 0), BRIDGE_OK);
  COR_CHECK_INT(strlen(fakeSaw), strlen("reply: \"\"\n") + 50000);
  free(big);

  fakeBridgeMode = "r";
  COR_CHECK_INT(fakeBridgeHandler("fake", "add", "{}", 42, 0), BRIDGE_OK);
  LOGGED("could not answer on 'add'");

  fakeSaw[0]     = 0;
  fakeBridgeMode = "R";
  COR_CHECK_INT(fakeBridgeHandler("fake", "add", "{}", 42, 0), BRIDGE_OK);
  COR_CHECK_STR(fakeSaw, "");

  // 8 services, at most
  for (int ix = 1; ix < 8; ix++)
  {
    char reply[64];
    snprintf(reply, sizeof(reply), "{\"endpoint\":\"s%d\",\"payload\":%d}", ix, ix);
    COR_CHECK_INT(POST("/bridge/serviceReply", reply), 204);
  }
  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"endpoint\":\"s8\",\"payload\":8}"), 507);
  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"endpoint\":\"s7\",\"payload\":8}"), 204);

  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"endpoint\":\"add\"}"), 400);
  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"endpoint\":null,\"payload\":1}"), 400);
  COR_CHECK_INT(POST("/bridge/serviceReply", "{\"payload\":1}"), 400);
  COR_CHECK_INT(httpAs("text/plain", "POST", "/bridge/serviceReply", "x"), 400);
}



//
// A plugin by its name, from SEAMWARE_PLUGIN_DIR/bridge; one that has nothing but its name; and one without that
//
COR_TEST(aBridgeWithLittle)
{
  char dir[128];
  char link[256];

  snprintf(dir, sizeof(dir), "%s", tmpPath("bridge"));
  mkdir(dir, 0755);
  snprintf(link, sizeof(link), "%s/little.so", dir);
  COR_CHECK_INT(symlink(TEST_PLUGIN, link), 0);
  setenv("SEAMWARE_PLUGIN_DIR", tmpDir, 1);

  fakeBridgeMode = "AICPF";
  START("--bridges", "little", "--bridgeConfig", tmpFile("bridges.json", CONFIG));
  COR_CHECK_STR(fakeSaw, "abi: ok\n");
  LOGGED("hosting bridge 'little'");
  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":\"rt/a\",\"payload\":1}"), 501);
}



COR_TEST(noBridge)
{
  START();
  COR_CHECK_INT(POST("/bridge/publish", "{\"endpoint\":\"rt/a\",\"payload\":1}"), 400);
}



//
// The configuration file: a bridge without one, and what in it is not carried - said in the log, never the end
//
static void bridgeAlone(const char* mode, const char* config)
{
  BridgeDriver driver;

  tmpPath("");
  corLogInit("corTestClient", tmpDir, false, NULL, "0-255", false, false);
  memset(&driver, 0, sizeof(driver));
  fakeBridgeMode = mode;
  fakeSaw[0]     = 0;

  void (*registerFunc)(BridgeDriver*) = (void (*)(BridgeDriver*)) corPluginOpen(TEST_PLUGIN, "bridgeRegister", NULL, 0);
  registerFunc(&driver);
  fakeSaw[0] = 0;
  ftBridgeTopicsCarry(&driver, config);
}

COR_TEST(theConfigurationFile)
{
  bridgeAlone("", NULL);
  COR_CHECK_STR(fakeSaw, "");

  bridgeAlone("", "/no/such");
  LOGGED("cannot read the bridge configuration file '/no/such'");

  bridgeAlone("", tmpFile("c.json", "{ \"fake\": "));
  LOGGED("is not JSON - no endpoints carried");

  const char* nothing[] = { "[]", "7", "{}", "{\"fake\":1}", "{\"fake\":{\"ngsild\":[]}}", "{\"fake\":{\"ngsild\":{}}}", "{\"fake\":{\"ngsild\":{\"topics\":{},\"services\":{}}}}" };
  for (int ix = 0; ix < 7; ix++)
  {
    bridgeAlone("", tmpFile("c.json", nothing[ix]));
    COR_CHECK_STR(fakeSaw, "");
  }

  bridgeAlone("", tmpFile("c.json", "{\"fake\":{\"ngsild\":{\"topics\":\"rt/a\",\"services\":[\"add\"]}}}"));
  COR_CHECK_STR(fakeSaw, "");
  LOGGED("\"topics\" of bridge 'fake' is not an object - no topics carried");
  LOGGED("\"services\" of bridge 'fake' is not an object - no services served");

  bridgeAlone("c", tmpFile("c.json", CONFIG));
  LOGGED("bridge 'fake' would not carry 'rt/a'");
  bridgeAlone("s", tmpFile("c.json", CONFIG));
  LOGGED("bridge 'fake' would not serve 'add'");
  bridgeAlone("S", tmpFile("c.json", CONFIG));
  LOGGED("bridge 'fake' has services configured but cannot serve them");
  bridgeAlone("F", tmpFile("c.json", CONFIG));
  LOGGED("bridge 'fake' has services configured but cannot serve them");

  bridgeAlone("A", tmpFile("c.json", CONFIG));        // no alias: "dds"
  COR_CHECK_STR(fakeSaw, "topic: dds/a\n");

  // from the working directory
  COR_CHECK_INT(chdir(tmpDir), 0);
  bridgeAlone("d", "c.json");
  COR_CHECK_STR(fakeSaw, "topic: dds/a\n");
  COR_CHECK_INT(chdir("/"), 0);

  // more than the parser's first buffer
  char* large = malloc(64 * 1024);
  int   n     = sprintf(large, "{\"fake\":{\"ngsild\":{\"topics\":{");
  for (int ix = 0; ix < 1000; ix++)
    n += sprintf(large + n, "%s\"rt/%d\":{}", (ix == 0) ? "" : ",", ix);
  strcpy(large + n, "}}}}");
  bridgeAlone("", tmpFile("c.json", large));
  HAS(fakeSaw, "topic: rt/0\n");
  HAS(fakeSaw, "topic: rt/999\n");
  free(large);
}



COR_TEST(bridgesThatDoNotLoad)
{
  char  nine[9 * 256] = "";
  char* log;

  tmpPath("");
  COR_CHECK_INT(RUN(corTestClientMain, "--bridges", "/no/such.so"), 1);
  LOGGED("bridge plugin '/no/such.so' (/no/such.so): not found");

  fakeBridgeMode = "i";
  COR_CHECK_INT(RUN(corTestClientMain, "--bridges", TEST_PLUGIN), 1);
  LOGGED("init failed for bridge '");

  fakeBridgeMode = "";
  for (int ix = 0; ix < 9; ix++)
  {
    strcat(nine, (ix == 0) ? "" : ",");
    strcat(nine, TEST_PLUGIN);
  }
  COR_CHECK_INT(RUN(corTestClientMain, "--bridges", nine), 1);
  log = (char*) logText();
  LOGGED("more than 8 bridges");
  for (int ix = 0; ix < 8; ix++)
    COR_CHECK((log = strstr(log + 1, "hosting bridge 'fake'")) != NULL);
}
