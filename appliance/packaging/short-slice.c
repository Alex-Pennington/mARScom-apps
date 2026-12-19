// Opt-in Linux launcher for ordinary or batch tasks on shared CPUs.
// Only this task and its descendants receive the requested EEVDF slice.
#define _GNU_SOURCE
#include <linux/sched.h>
#include <linux/sched/types.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

enum { SLICE_NS = 100000 };

static int read_policy(struct sched_attr *a) {
    if (syscall(SYS_sched_getattr, 0, a, sizeof(*a), 0) < 0) {
        perror("sched_getattr");
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: short-slice COMMAND [ARG ...]\n");
        return 2;
    }
    struct sched_attr a = {0};
    if (read_policy(&a)) return 1;
    if (a.sched_policy != SCHED_NORMAL && a.sched_policy != SCHED_BATCH) {
        fprintf(stderr, "expected normal or batch scheduling\n");
        return 2;
    }
    const unsigned policy = a.sched_policy;
    const int nice = a.sched_nice;
    a.sched_runtime = SLICE_NS;
    if (syscall(SYS_sched_setattr, 0, &a, 0) < 0) {
        perror("sched_setattr");
        return 1;
    }
    if (read_policy(&a)) return 1;
    if (a.sched_runtime != SLICE_NS || a.sched_policy != policy || a.sched_nice != nice) {
        fprintf(stderr, "kernel did not retain the requested slice and policy\n");
        return 1;
    }
    execvp(argv[1], argv + 1);
    perror("execvp");
    return 1;
}
