#ifndef CORTOOLS_TEST_RUN_H_
#define CORTOOLS_TEST_RUN_H_

//
// FILE            run.h
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// What the tests of the tools share. A test file has the tool's source in it, main() renamed: run() is the tool with a
// command line, in a process of its own - its exit status, its stdout and its stderr.
//
#include <arpa/inet.h>                                // htonl, ntohs
#include <fcntl.h>                                    // open
#include <netinet/in.h>                               // sockaddr_in
#include <signal.h>                                   // kill
#include <stdarg.h>                                   // va_list
#include <stdbool.h>                                  // bool
#include <stdio.h>                                    // tmpfile
#include <stdlib.h>                                   // mkdtemp
#include <string.h>                                   // memset
#include <sys/prctl.h>                                // prctl
#include <sys/socket.h>                               // socket
#include <sys/wait.h>                                 // waitpid
#include <unistd.h>                                   // fork

#include "corBase/corUnitTest.h"                      // COR_TEST, COR_CHECK



// -----------------------------------------------------------------------------
//
// HAS - the text has the part in it; HAS_NOT
//
#define HAS(text, part)      COR_CHECK_STR((strstr((text), (part)) != NULL) ? (part) : (text), (part))
#define HAS_NOT(text, part)  COR_CHECK_STR((strstr((text), (part)) == NULL) ? "" : (text), "")



// -----------------------------------------------------------------------------
//
// flat - the text without its white space
//
__attribute__((unused)) static const char* flat(const char* text)
{
  static char buf[64 * 1024];
  int         n = 0;

  for (; (*text != 0) && (n < (int) sizeof(buf) - 1); ++text)
    if (strchr(" \n", *text) == NULL)
      buf[n++] = *text;
  buf[n] = 0;
  return buf;
}



// -----------------------------------------------------------------------------
//
// tmpPath - a file of this test's: the directory is made for it, and removed with the test
//
static char  tmpDir[64]   = "";
static pid_t tmpDirOwner  = 0;

__attribute__((unused)) static void tmpDirRemove(void)
{
  char cmd[128];

  if (getpid() != tmpDirOwner)
    return;
  snprintf(cmd, sizeof(cmd), "exec rm -r %s", tmpDir);
  if (system(cmd) != 0)
    fprintf(stderr, "cannot remove %s\n", tmpDir);
}

__attribute__((unused)) static char* tmpPath(const char* name)
{
  static char path[8][128];
  static int  slot = 0;

  if (tmpDir[0] == 0)
  {
    strcpy(tmpDir, "/tmp/corToolsTest.XXXXXX");
    COR_CHECK(mkdtemp(tmpDir) != NULL);
    tmpDirOwner = getpid();
    atexit(tmpDirRemove);
  }

  slot = (slot + 1) % 8;
  snprintf(path[slot], sizeof(path[slot]), "%s/%s", tmpDir, name);
  return path[slot];
}

__attribute__((unused)) static char* tmpFile(const char* name, const char* content)
{
  char* path = tmpPath(name);
  FILE* fP   = fopen(path, "w");

  fputs(content, fP);
  fclose(fP);
  return path;
}

__attribute__((unused)) static char* slurp(const char* path)
{
  static char buf[256 * 1024];
  FILE*       fP = fopen(path, "r");

  if ((fP != NULL) && (fseek(fP, -(long) sizeof(buf) + 1, SEEK_END) != 0))         // a large file: the end of it
    rewind(fP);

  int         n  = (fP != NULL) ? (int) fread(buf, 1, sizeof(buf) - 1, fP) : 0;

  for (int ix = 0; ix < n; ix++)                      // text to its end, also if there is a zero in it
    if (buf[ix] == 0)
      buf[ix] = ' ';
  buf[n] = 0;
  if (fP != NULL)
    fclose(fP);
  return (fP != NULL) ? buf : NULL;
}



// -----------------------------------------------------------------------------
//
// run - RUN(main, "--option", "value", ...): the exit status (-<signal> if one ended it); 'out' and 'err'
//
static char out[512 * 1024];
static char err[64 * 1024];
static char* argCopyV[64];

static pid_t serverPid = 0;                           // serverStart's
static bool endsAbruptly = false;                     // the tool is to end in the middle of something: no leaks are looked for
extern void __lsan_disable(void) __attribute__((weak));

#define RUN(mainFunc, ...)  run(mainFunc, (char*[]) { (char*) "/bin/tool", ##__VA_ARGS__, NULL })

__attribute__((unused)) static void fdSlurp(FILE* fP, char* buf, int size)
{
  int n = pread(fileno(fP), buf, size - 1, 0);

  buf[(n > 0) ? n : 0] = 0;
  fclose(fP);
}

__attribute__((unused)) static int run(int (*mainFunc)(int argC, char* argV[]), char* argV[])
{
  int   argC   = 0;
  int   status = 0;
  FILE* outP   = tmpfile();
  FILE* errP   = tmpfile();

  while (argV[argC] != NULL)                          // copies: a command line can be written to, a literal cannot
  {
    argCopyV[argC] = strdup(argV[argC]);
    ++argC;
  }
  argCopyV[argC] = NULL;
  fflush(stdout);
  fflush(stderr);

  pid_t pid = fork();

  if (pid == 0)
  {
    serverPid = 0;                                    // the test's, not the tool's
    dup2(fileno(outP), 1);
    dup2(fileno(errP), 2);
    if ((endsAbruptly == true) && (__lsan_disable != NULL))
      __lsan_disable();
    exit(mainFunc(argC, argCopyV));
  }

  waitpid(pid, &status, 0);
  while (argC > 0)
    free(argCopyV[--argC]);
  fdSlurp(outP, out, sizeof(out));
  fdSlurp(errP, err, sizeof(err));

  return (WIFEXITED(status)) ? WEXITSTATUS(status) : -WTERMSIG(status);
}



// -----------------------------------------------------------------------------
//
// serverStart - func in a process of its own; the port it says, with serverPort(): run()'s process has one thread, always
//
// It ends with the test, or when the next one starts.
//
static int serverPipe[2];

__attribute__((unused)) static void serverStop(void)
{
  if (serverPid <= 0)                                 // a child of the test's: not its server
    return;
  kill(serverPid, SIGKILL);
  waitpid(serverPid, NULL, 0);
  serverPid = 0;
}

__attribute__((unused)) static void serverPort(int port)
{
  COR_CHECK_INT(write(serverPipe[1], &port, sizeof(port)), sizeof(port));
}

__attribute__((unused)) static int serverStart(void (*func)(void))
{
  static bool first = true;
  int         port  = -1;

  if (first == true)
    atexit(serverStop);
  first = false;
  serverStop();

  COR_CHECK_INT(pipe(serverPipe), 0);
  fflush(stdout);
  serverPid = fork();
  if (serverPid == 0)
  {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    func();
    while (true)
      pause();
  }

  COR_CHECK_INT(read(serverPipe[0], &port, sizeof(port)), sizeof(port));
  close(serverPipe[0]);
  close(serverPipe[1]);
  return port;
}



// -----------------------------------------------------------------------------
//
// portListening - the port of the last socket that this process listens on: a server started on port 0
// localListen - a listening socket on 127.0.0.1, its port given by the system
//
__attribute__((unused)) static int portListening(void)
{
  int port = -1;

  for (int fd = 3; fd < 256; fd++)
  {
    struct sockaddr_storage addr;
    socklen_t               len       = sizeof(addr);
    int                     listening = 0;
    socklen_t               lLen      = sizeof(listening);

    if ((getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &lLen) != 0) || (listening == 0))
      continue;
    if (getsockname(fd, (struct sockaddr*) &addr, &len) != 0)
      continue;
    if (addr.ss_family == AF_INET6)
      port = ntohs(((struct sockaddr_in6*) &addr)->sin6_port);
    else if (addr.ss_family == AF_INET)
      port = ntohs(((struct sockaddr_in*) &addr)->sin_port);
  }

  return port;
}

__attribute__((unused)) static int localListen(int* portP)
{
  struct sockaddr_in addr;
  socklen_t          len = sizeof(addr);
  int                fd  = socket(AF_INET, SOCK_STREAM, 0);

  memset(&addr, 0, sizeof(addr));
  addr.sin_family      = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  COR_CHECK_INT(bind(fd, (struct sockaddr*) &addr, sizeof(addr)), 0);
  getsockname(fd, (struct sockaddr*) &addr, &len);
  *portP = ntohs(addr.sin_port);

  return fd;                                          // not listening yet: a connection is refused
}

#endif  // CORTOOLS_TEST_RUN_H_
