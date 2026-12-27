/* sys/resource.h: only used by e2fsck to print the time a pass took */

#ifndef _COMPAT_RESOURCE_H_
#define _COMPAT_RESOURCE_H_

#include <time.h>
#include <sys/time.h>

struct rusage {
    struct timeval ru_utime;
    struct timeval ru_stime;
};

#define RUSAGE_SELF 0

static inline int getrusage(int who, struct rusage *r)
{
    clock_t c = clock();

    (void)who;
    r->ru_utime.tv_sec = c / CLOCKS_PER_SEC;
    r->ru_utime.tv_usec = (c % CLOCKS_PER_SEC) * (1000000 / CLOCKS_PER_SEC);
    r->ru_stime.tv_sec = 0;
    r->ru_stime.tv_usec = 0;
    return 0;
}

#endif /* _COMPAT_RESOURCE_H_ */
