/*
 * Generic background load generator for Xenomai latency stress comparisons.
 *
 * Mirrors the workload model used in the reference measurements:
 *   - one busy CPU worker per requested worker (bound across online CPUs)
 *   - 128 MiB-class memory copy loop
 *   - paced sequential disk write/read in $TMPDIR or /tmp
 *   - loopback UDP traffic
 *   - optional management-interface UDP traffic (if ETH_DST_IP is supplied)
 *
 * Usage:
 *   load_gen DURATION_S CPU_WORKERS MEM_MB DISK_MB \
 *            [UDP_LO_PORT [ETH_DST_IP ETH_PORT]]
 *
 * DURATION_S=0 runs until SIGTERM/SIGINT and prints LOAD-STATS on exit.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_CPU 64
struct shared {
    volatile int stop;
    volatile unsigned long long cpu[MAX_CPU];
    volatile unsigned long long mem_bytes;
    volatile unsigned long long disk_bytes;
    volatile unsigned long long udp_lo_pkts;
    volatile unsigned long long udp_eth_pkts;
    volatile int mem_ok, disk_ok, net_lo_ok, net_eth_ok;
};
static struct shared *sh;
static volatile sig_atomic_t got_sig;
static void on_term(int sig) { (void)sig; got_sig = 1; }

static long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void msleep_us(long us)
{
    struct timespec ts = { .tv_sec = us / 1000000, .tv_nsec = (us % 1000000) * 1000 };
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
}

static void child_cpu(int idx, int nproc)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(idx % nproc, &set);
    sched_setaffinity(0, sizeof(set), &set);
    volatile double a = 1.0 + idx, b = 1.0000001, c = 0.9999999;
    volatile unsigned long long x = 0x12345678ULL + idx;
    while (!sh->stop) {
        for (int k = 0; k < 4096; k++) {
            a = a * b + c / (a + 1.0);
            x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        }
        if (isnan(a)) a = 1.0;
        sh->cpu[idx] += 4096;
    }
    _exit(0);
}

static void child_mem(int mem_mb)
{
    size_t sz = (size_t)mem_mb * 1024 * 1024;
    size_t part = sz / 2;
    unsigned char *a = malloc(part), *b = malloc(part);
    if (!a || !b) { sh->mem_ok = -1; _exit(0); }
    memset(a, 0x5a, part);
    memset(b, 0xa5, part);
    sh->mem_ok = 1;
    while (!sh->stop) {
        memcpy(a, b, part);
        memcpy(b, a, part);
        sh->mem_bytes += 2 * part;
    }
    free(a); free(b);
    _exit(0);
}

static void child_disk(int disk_mb, const char *path)
{
    size_t total = (size_t)disk_mb * 1024 * 1024;
    /* Sequential 32 KiB write/read paced at ~32 MB/s. */
    const size_t blk = 32768;
    char *buf = malloc(blk);
    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (!buf || fd < 0) { sh->disk_ok = -1; if (fd >= 0) close(fd); _exit(0); }
    memset(buf, 0x33, blk);
    sh->disk_ok = 1;
    while (!sh->stop) {
        for (size_t off = 0; off < total && !sh->stop; off += blk) {
            ssize_t w = pwrite(fd, buf, blk, (off_t)off);
            if (w > 0) sh->disk_bytes += (unsigned long long)w;
            msleep_us(1000);
        }
        fsync(fd);
        for (size_t off = 0; off < total && !sh->stop; off += blk) {
            ssize_t r = pread(fd, buf, blk, (off_t)off);
            if (r > 0) sh->disk_bytes += (unsigned long long)r;
            msleep_us(1000);
        }
    }
    close(fd);
    free(buf);
    _exit(0);
}

static void child_udp_lo_recv(int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(port) };
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        sh->net_lo_ok = -1; _exit(0);
    }
    sh->net_lo_ok = 1;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 50000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[2048];
    while (!sh->stop) {
        ssize_t r = recv(fd, buf, sizeof(buf), 0);
        if (r > 0) sh->udp_lo_pkts++;
    }
    close(fd);
    _exit(0);
}

static void child_udp_send(int lo_port, const char *eth_ip, int eth_port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) _exit(0);
    struct sockaddr_in lo = { .sin_family = AF_INET, .sin_port = htons(lo_port) };
    lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct sockaddr_in eth = { .sin_family = AF_INET, .sin_port = htons(eth_port) };
    int have_eth = (eth_ip && inet_pton(AF_INET, eth_ip, &eth.sin_addr) == 1);
    if (have_eth) sh->net_eth_ok = 1;
    char buf[1400];
    memset(buf, 0x55, sizeof(buf));
    long long next_eth = now_ns();
    while (!sh->stop) {
        ssize_t s = sendto(fd, buf, sizeof(buf), MSG_DONTWAIT,
                           (struct sockaddr *)&lo, sizeof(lo));
        if (s > 0) sh->udp_lo_pkts++;
        if (have_eth) {
            long long t = now_ns();
            if (t >= next_eth) {
                ssize_t e = sendto(fd, buf, sizeof(buf), MSG_DONTWAIT,
                                   (struct sockaddr *)&eth, sizeof(eth));
                if (e > 0) sh->udp_eth_pkts++;
                next_eth = t + 700000LL; /* ~2 MB/s management UDP */
            }
        }
    }
    close(fd);
    _exit(0);
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "Usage: %s DURATION_S CPU_WORKERS MEM_MB DISK_MB [UDP_LO_PORT [ETH_DST_IP ETH_PORT]]\n", argv[0]);
        return 2;
    }
    int duration = atoi(argv[1]);
    int cpu_n = atoi(argv[2]);
    int mem_mb = atoi(argv[3]);
    int disk_mb = atoi(argv[4]);
    int lo_port = argc > 5 ? atoi(argv[5]) : 19002;
    const char *eth_ip = argc > 6 ? argv[6] : NULL;
    int eth_port = argc > 7 ? atoi(argv[7]) : 19001;
    int nproc = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (cpu_n > MAX_CPU) cpu_n = MAX_CPU;
    if (cpu_n < 1) cpu_n = 1;
    sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sh == MAP_FAILED) { perror("mmap"); return 1; }
    memset(sh, 0, sizeof(*sh));
    pid_t pids[MAX_CPU + 8];
    int np = 0;
    for (int i = 0; i < cpu_n; i++) {
        pid_t p = fork();
        if (p == 0) child_cpu(i, nproc);
        if (p > 0) pids[np++] = p;
    }
    pid_t p;
    p = fork(); if (p == 0) child_mem(mem_mb); if (p > 0) pids[np++] = p;
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    char disk_path[512];
    snprintf(disk_path, sizeof(disk_path), "%s/xenomai-load.%d", tmpdir, (int)getpid());
    p = fork(); if (p == 0) child_disk(disk_mb, disk_path); if (p > 0) pids[np++] = p;
    p = fork(); if (p == 0) child_udp_lo_recv(lo_port); if (p > 0) pids[np++] = p;
    p = fork(); if (p == 0) child_udp_send(lo_port, eth_ip, eth_port); if (p > 0) pids[np++] = p;
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    long long start = now_ns();
    fprintf(stderr, "LOAD-START cpu=%d mem_mb=%d disk_mb=%d lo_port=%d eth=%s:%d\n",
            cpu_n, mem_mb, disk_mb, lo_port, eth_ip ? eth_ip : "-", eth_port);
    fflush(stderr);
    long long last_report = start;
    while (!sh->stop && !got_sig) {
        long long t = now_ns();
        if (duration > 0 && t - start >= (long long)duration * 1000000000LL)
            break;
        if (t - last_report >= 5LL * 1000000000LL) {
            last_report = t;
            fprintf(stderr, "LOAD-TICK t=%.1f cpu_iters=%llu mem_bytes=%llu disk_bytes=%llu udp_lo=%llu udp_eth=%llu\n",
                    (t - start) / 1e9, sh->cpu[0], sh->mem_bytes, sh->disk_bytes,
                    sh->udp_lo_pkts, sh->udp_eth_pkts);
            fflush(stderr);
        }
        msleep_us(100000);
    }
    sh->stop = 1;
    for (int i = 0; i < np; i++) {
        int st;
        for (int k = 0; k < 20; k++) {
            pid_t r = waitpid(pids[i], &st, WNOHANG);
            if (r == pids[i] || r < 0) break;
            msleep_us(50000);
        }
        if (kill(pids[i], 0) == 0) { kill(pids[i], SIGKILL); waitpid(pids[i], &st, 0); }
    }
    unsigned long long cpu_total = 0;
    for (int i = 0; i < cpu_n; i++) cpu_total += sh->cpu[i];
    fprintf(stderr, "LOAD-STATS elapsed_s=%.2f cpu_iters=%llu mem_bytes=%llu disk_bytes=%llu udp_lo_pkts=%llu udp_eth_pkts=%llu ok_mem=%d ok_disk=%d ok_lo=%d ok_eth=%d\n",
            (now_ns() - start) / 1e9, cpu_total, sh->mem_bytes, sh->disk_bytes,
            sh->udp_lo_pkts, sh->udp_eth_pkts, sh->mem_ok, sh->disk_ok,
            sh->net_lo_ok, sh->net_eth_ok);
    unlink(disk_path);
    munmap(sh, sizeof(*sh));
    return 0;
}
