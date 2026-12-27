/*
 * compat.c: functions e2fsck needs that Windows does not have.
 */

#include <conio.h>
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*compare_r)(const void *a, const void *b, void *arg);

/* merges the sorted halves of base */
static void merge_sort(char *base, size_t count, size_t size,
                       compare_r compare, void *arg, char *temp)
{
    size_t left = count / 2, right = count - left;
    char *a = base, *b = base + left * size, *out = temp;

    if (count < 2) {
        return;
    }
    merge_sort(a, left, size, compare, arg, temp);
    merge_sort(b, right, size, compare, arg, temp);

    while (left && right) {
        if (compare(a, b, arg) <= 0) {
            memcpy(out, a, size);
            a += size;
            left--;
        } else {
            memcpy(out, b, size);
            b += size;
            right--;
        }
        out += size;
    }
    /* what is left of the second half is in the right place already */
    memcpy(out, a, left * size);
    memcpy(base, temp, (count - right) * size);
}

/*
 * The same merge sort as in glibc. The result must not depend on the order in
 * which the elements are compared: ex_len_compar in journal.c of e2fsck
 * returns 0 for some elements that are different. With the quicksort of the
 * Microsoft C library the extents of a file could then be in a wrong order,
 * and e2fsck drops what comes after the first empty extent.
 */
void qsort_r(void *base, size_t count, size_t size, compare_r compare,
             void *arg)
{
    char *temp;

    if (count < 2 || size == 0) {
        return;
    }
    temp = malloc(count * size);
    if (temp == NULL) {
        fprintf(stderr, "e2fsck: not enough memory\n");
        exit(8);
    }
    merge_sort(base, count, size, compare, arg, temp);
    free(temp);
}

typedef int (__cdecl *compare_f)(const void *a, const void *b);

static int compare_plain(const void *a, const void *b, void *arg)
{
    return (*(compare_f *)arg)(a, b);
}

/* used instead of the one in the Microsoft C library */
void __cdecl qsort(void *base, size_t count, size_t size, compare_f compare)
{
    qsort_r(base, count, size, compare_plain, &compare);
}

/*
 * Used instead of malloc, see build.sh. ext2fs_count_blocks in extent.c of
 * e2fsprogs 1.47.4 uses memory it has not set. New memory is most often zero
 * on Linux but not on Windows, where the number of blocks was then wrong
 * after a fast commit journal was replayed.
 */
void *__wrap_malloc(size_t size)
{
    return calloc(1, size);
}

/* Used instead of open, see build.sh. e2fsck opens /dev/null at the start. */
int __real_open(const char *name, int flags, ...);
int __wrap_open(const char *name, int flags, ...)
{
    int mode = 0;

    if (flags & O_CREAT) {
        va_list args;

        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    return __real_open(strcmp(name, "/dev/null") ? name : "NUL", flags, mode);
}

/*
 * Used instead of check_plausibility, see build.sh. It tells what else is on
 * a volume without an ext filesystem. Volumes can't be opened this way on
 * Windows, and it would end e2fsck with the exit code for "errors corrected".
 */
int __real_check_plausibility(const char *device, int flags, int *is_dev);
int __wrap_check_plausibility(const char *device, int flags, int *is_dev)
{
    int fd = _open(device, O_RDONLY | O_BINARY);

    if (fd < 0) {
        return 1;
    }
    _close(fd);
    return __real_check_plausibility(device, flags, is_dev);
}

/* reads a key, or a character if the input doesn't come from the keyboard */
int compat_getch(void)
{
    int c = _isatty(0) ? _getch() : getchar();

    return c == '\r' ? '\n' : c;
}

/* replaces sigcatcher.c of e2fsck, Windows reports crashes by itself */
void sigcatcher_setup(void)
{
}
