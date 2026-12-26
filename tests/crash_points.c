// Loaded into cdb by test_crash.py (macOS). Ends the program just before its Nth
// change to a file, and lists the changes, so that every crash can be tried.
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define INTERPOSE(mine, real)                                                         \
    __attribute__((used, section("__DATA,__interpose"))) static const struct {        \
        const void* a;                                                                \
        const void* b;                                                                \
    } interpose_##real = {(const void*)(unsigned long)&mine, (const void*)(unsigned long)&real}

static void step(const char* what, const char* path) {
    static int count = 0;
    const char* stop = getenv("CRASH_AT");
    const char* trace = getenv("CRASH_TRACE");
    if (stop && ++count == atoi(stop)) _exit(99);
    if (trace) {
        const int fd = open(trace, O_CREAT | O_WRONLY | O_APPEND, 0644);
        char line[2 * PATH_MAX];
        const int length = snprintf(line, sizeof line, "%s\t%s\n", what, path);
        if (write(fd, line, (size_t)length) != length) abort();
        close(fd);
    }
}

static const char* pathOf(int fd) {
    static char path[PATH_MAX];
    if (fcntl(fd, F_GETPATH, path) != 0) strcpy(path, "?");
    return path;
}

static int myFflush(FILE* file) {
    if (file && file != stdout && file != stderr) step("write", pathOf(fileno(file)));
    return fflush(file);
}
static int myFsync(int fd) {
    step("sync", pathOf(fd));
    return fsync(fd);
}
static int myFcntl(int fd, int command, ...) {
    va_list rest;
    va_start(rest, command);
    void* argument = va_arg(rest, void*);
    va_end(rest);
    if (command == F_FULLFSYNC || command == F_BARRIERFSYNC) step("sync", pathOf(fd));
    return fcntl(fd, command, argument);
}
static int myRename(const char* from, const char* to) {
    step("rename", to);
    return rename(from, to);
}
static int myRemove(const char* path) {
    step("remove", path);
    return remove(path);
}
static int myUnlink(const char* path) {
    step("remove", path);
    return unlink(path);
}
static int myMkdir(const char* path, mode_t mode) {
    step("mkdir", path);
    return mkdir(path, mode);
}
INTERPOSE(myFflush, fflush);
INTERPOSE(myFsync, fsync);
INTERPOSE(myFcntl, fcntl);
INTERPOSE(myRename, rename);
INTERPOSE(myRemove, remove);
INTERPOSE(myUnlink, unlink);
INTERPOSE(myMkdir, mkdir);
