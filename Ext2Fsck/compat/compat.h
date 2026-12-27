/*
 * compat.h: what the sources of e2fsck need and mingw-w64 does not have.
 *
 * It is included before every source file of e2fsck, so the sources from
 * e2fsprogs can be used without any changes.
 */

#ifndef _COMPAT_H_
#define _COMPAT_H_

#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* the keyboard is read with getch() */
#define HAVE_CONIO_H 1
#include <conio.h>
int compat_getch(void);
#define getch compat_getch

#ifndef NAME_MAX
#define NAME_MAX 255
#endif

/* Ctrl-C makes e2fsck stop at the next safe point, SIGUSR1 and SIGUSR2
   would switch the progress bar on and off */
#define SIGUSR1 (-1)
#define SIGUSR2 (-2)

struct sigaction {
    void (*sa_handler)(int);
    int    sa_flags;
};

static inline int sigaction(int sig, const struct sigaction *sa, void *old)
{
    (void)old;
    if (sig > 0) {
        signal(sig, sa->sa_handler);
    }
    return 0;
}

static inline struct tm *compat_time(const struct tm *from, struct tm *to)
{
    if (from == NULL) {
        return NULL;
    }
    *to = *from;
    return to;
}

#undef localtime_r
#undef gmtime_r
#define localtime_r(t, tm) compat_time(localtime(t), tm)
#define gmtime_r(t, tm) compat_time(gmtime(t), tm)

/* only used for log files, that need /etc/e2fsck.conf */
__declspec(dllimport) int __stdcall gethostname(char *name, int len);
static inline int pipe(int *fds) { (void)fds; return -1; }
static inline int fork(void) { return -1; }
static inline int daemon(int a, int b) { (void)a; (void)b; return -1; }

/* only used to print the amount of memory */
static inline void *sbrk(int size) { (void)size; return NULL; }

/* the access to the volume, in volume_io.c */
extern struct struct_io_manager *unix_io_manager;

#endif /* _COMPAT_H_ */
