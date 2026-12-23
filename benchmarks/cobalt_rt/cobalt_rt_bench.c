#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAX_AXES 32
#define DECIMALS 1000000LL

struct axis {
    double p0, p1;
    double pos, vel, acc, jerk;
    double phase;
};

static struct axis axes[MAX_AXES];
static volatile double sink;

static void init_axes(int n)
{
    for (int i = 0; i < n; i++) {
        axes[i].p0 = -10.0 - 0.1 * i;
        axes[i].p1 = 10.0 + 0.25 * i;
        axes[i].phase = 0.01 * (i + 1);
        axes[i].pos = axes[i].p0;
        axes[i].vel = axes[i].acc = axes[i].jerk = 0.0;
    }
}

static inline double s_curve_axis(struct axis *a, double t, double T)
{
    /* Quintic minimum-jerk profile (S-curve) + velocity/accel/jerk terms,
       evaluated in 4 sub-segments to emulate multi-axis profile planning. */
    double total = 0.0;
    for (int k = 0; k < 4; k++) {
        double u = (t + k * 0.00125 * T) / T;
        u = u - floor(u);
        double u2 = u * u;
        double u3 = u2 * u;
        double u4 = u3 * u;
        double u5 = u4 * u;
        double s = 10.0 * u3 - 15.0 * u4 + 6.0 * u5;          /* position 0..1 */
        double v = (30.0 * u2 - 60.0 * u3 + 30.0 * u4) / T;  /* velocity */
        double acc = (60.0 * u - 180.0 * u2 + 120.0 * u3) / (T * T);
        double jerk = (60.0 - 360.0 * u + 360.0 * u2) / (T * T * T);
        double dp = a->p1 - a->p0;
        a->pos = a->p0 + dp * s;
        a->vel = dp * v;
        a->acc = dp * acc;
        a->jerk = dp * jerk;
        /* Mix in cheap transcendental ops typical of cam/speed planning. */
        total += a->pos * 0.999999 + a->vel * 0.000001 + a->acc * 1e-9 +
                 a->jerk * 1e-12 + sqrt(fabs(a->vel) + 1.0) * 1e-9 +
                 sin(a->phase + s * 6.283185307179586) * 1e-9;
    }
    return total;
}

static double plan_tick(int n, double t)
{
    double sum = 0.0;
    double T = 0.25;
    for (int i = 0; i < n; i++)
        sum += s_curve_axis(&axes[i], t + axes[i].phase, T);
    /* prevent dead-code elimination without adding significant cost */
    sink += sum;
    return sum;
}

static long long ts_ns(const struct timespec *t)
{
    return (long long)t->tv_sec * 1000000000LL + t->tv_nsec;
}

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

static void read_sched_stat(pid_t pid, unsigned long long *msw,
                            unsigned long long *pf)
{
    FILE *f = fopen("/proc/xenomai/sched/stat", "r");
    char line[512];
    unsigned long long m = 0, p = 0;
    *msw = *pf = 0;
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        int cpu, rpid;
        unsigned long long a, b, c, d, e, g;
        char name[128] = "";
        if (sscanf(line, " %d %d %llu %llu %llu %llu %llu %llu %127s",
                   &cpu, &rpid, &a, &b, &c, &d, &e, &g, name) >= 8) {
            if (rpid == pid) {
                m += a;
                p += d;
            }
        }
    }
    fclose(f);
    *msw = m;
    *pf = p;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "Usage: %s PERIOD_US AXES DURATION_S [CSV_PATH]\n", argv[0]);
        return 2;
    }
    long period_us = atol(argv[1]);
    int n_axes = atoi(argv[2]);
    double duration_s = atof(argv[3]);
    const char *csv_path = argc > 4 ? argv[4] : NULL;
    if (period_us <= 0 || n_axes <= 0 || n_axes > MAX_AXES || duration_s <= 0)
        return 2;
    mlockall(MCL_CURRENT | MCL_FUTURE);
    struct sched_param sp = { .sched_priority = 99 };
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc) {
        fprintf(stderr, "RT-SETUP-FAIL pthread_setschedparam rc=%d (%s)\n",
                rc, strerror(rc));
        return 1;
    }
    init_axes(n_axes);
    long long period_ns = period_us * 1000LL;
    long long n_ticks = (long long)(duration_s * 1e9 / period_ns);
    long long *jit = calloc((size_t)n_ticks, sizeof(*jit));
    long long *comp = calloc((size_t)n_ticks, sizeof(*comp));
    if (!jit || !comp) {
        fprintf(stderr, "alloc failed\n");
        return 1;
    }
    FILE *csv = csv_path ? fopen(csv_path, "w") : NULL;
    if (csv) {
        fprintf(csv, "tick,expected_rel_ns,wake_jitter_ns,compute_ns,missed\n");
    }
    unsigned long long msw0, pf0, msw1, pf1;
    pid_t pid = getpid();
    read_sched_stat(pid, &msw0, &pf0);
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    struct timespec t_start = next;
    long long overruns = 0, errors = 0;
    struct timespec wake, end;
    for (long long i = 0; i < n_ticks; i++) {
        next.tv_nsec += period_ns % 1000000000LL;
        next.tv_sec += period_ns / 1000000000LL;
        if (next.tv_nsec >= 1000000000LL) {
            next.tv_sec++;
            next.tv_nsec -= 1000000000LL;
        }
        rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        clock_gettime(CLOCK_MONOTONIC, &wake);
        long long j = ts_ns(&wake) - ts_ns(&next);
        double t_rel = (double)(i + 1) * period_us / 1e6;
        plan_tick(n_axes, t_rel);
        clock_gettime(CLOCK_MONOTONIC, &end);
        long long c = ts_ns(&end) - ts_ns(&wake);
        int missed = (ts_ns(&end) > ts_ns(&next) + period_ns) ? 1 : 0;
        if (missed)
            overruns++;
        jit[i] = j;
        comp[i] = c;
        if (csv) {
            fprintf(csv, "%lld,%lld,%lld,%lld,%d\n", i,
                    i * period_ns, j, c, missed);
            if ((i & 1023) == 1023)
                fflush(csv);
        }
        if (rc != 0 && rc != EINTR)
            errors++;
    }
    if (csv)
        fclose(csv);
    read_sched_stat(pid, &msw1, &pf1);
    struct timespec t_stop;
    clock_gettime(CLOCK_MONOTONIC, &t_stop);
    long long elapsed_ns = ts_ns(&t_stop) - ts_ns(&t_start);
    long long jmin = jit[0], jmax = jit[0], jsum = 0;
    long long cmin = comp[0], cmax = comp[0], csum = 0;
    for (long long i = 0; i < n_ticks; i++) {
        if (jit[i] < jmin) jmin = jit[i];
        if (jit[i] > jmax) jmax = jit[i];
        jsum += jit[i];
        if (comp[i] < cmin) cmin = comp[i];
        if (comp[i] > cmax) cmax = comp[i];
        csum += comp[i];
    }
    qsort(jit, (size_t)n_ticks, sizeof(*jit), cmp_ll);
    qsort(comp, (size_t)n_ticks, sizeof(*comp), cmp_ll);
    long long p99 = jit[(long long)((n_ticks - 1) * 0.99)];
    long long p999 = jit[(long long)((n_ticks - 1) * 0.999)];
    long long cp99 = comp[(long long)((n_ticks - 1) * 0.99)];
    long long cp999 = comp[(long long)((n_ticks - 1) * 0.999)];
    printf("COBALT-RT-RESULT period_us=%ld axes=%d duration_s=%.1f ticks=%lld "
           "elapsed_us=%.1f jit_min_us=%.3f jit_avg_us=%.3f jit_p99_us=%.3f "
           "jit_p999_us=%.3f jit_max_us=%.3f comp_min_us=%.3f comp_avg_us=%.3f "
           "comp_p99_us=%.3f comp_p999_us=%.3f comp_wcet_us=%.3f overruns=%lld "
           "errors=%lld msw_delta=%llu pf_delta=%llu pid=%d\n",
           period_us, n_axes, duration_s, n_ticks,
           elapsed_ns / 1000.0,
           jmin / 1000.0, (double)jsum / n_ticks / 1000.0,
           p99 / 1000.0, p999 / 1000.0, jmax / 1000.0,
           cmin / 1000.0, (double)csum / n_ticks / 1000.0,
           cp99 / 1000.0, cp999 / 1000.0, cmax / 1000.0,
           overruns, errors,
           msw1 - msw0, pf1 - pf0, (int)pid);
    free(jit);
    free(comp);
    return 0;
}
