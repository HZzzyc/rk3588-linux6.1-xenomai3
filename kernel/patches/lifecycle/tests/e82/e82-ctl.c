/*
 * E8.2-C test controller.
 *
 * Modes:
 *   c1-fifo   FIFO saturation:  dev_pool=64, prove FIFO full drop (not pool
 *             exhaustion) via rx_fifo_drops>0 && rtrx_dropped_pool==0.
 *   c2-pool   dev_pool exhaustion: small dev_pool, prove alloc failure via
 *             rtrx_dropped_pool>0 && rx_fifo_drops==0.
 *   c3-close  rtnet-stack callback holds FD ref in barrier; close from a
 *             second thread; verify CLOSING drop + FD drain + final close.
 *   c4-drain  FIFO residual drain after handler unbind (close with frames
 *             still queued); verify residual frames are freed without
 *             re-entering the unbound handler.
 *
 * Exit codes:
 *   0  PASS
 *   10 socket open/bind error
 *   11 params/precondition dirty
 *   12 injection trigger error
 *   13 barrier never parked
 *   14 callback not in rtnet-stack context
 *   20 c1/c2 assertion failure
 *   30 c3 assertion failure
 *   40 c4 assertion failure
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_packet.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <rtdm/net.h>
#include <rtdm/rtdm.h>

#define RTPACKET_DIR "/sys/module/rtpacket/parameters/"
#define RTNET_DIR "/sys/module/rtnet/parameters/"
#define RTRX_DIR "/sys/module/rt_rxtest/parameters/"
#define NS_PER_MS 1000000LL
#define WAIT_BUDGET_MS 5000
/* Backlog frames injected after the first parked callback. */
#define BACKLOG 64

static int g_fd = -1;
static atomic_int g_close_done;
static int g_close_result = -1;

static int64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void pause_ms(int ms)
{
	struct timespec delay = { .tv_nsec = ms * NS_PER_MS };

	nanosleep(&delay, NULL);
}

static int set_cpu(int cpu)
{
	cpu_set_t mask;

	CPU_ZERO(&mask);
	CPU_SET(cpu, &mask);
	return pthread_setaffinity_np(pthread_self(), sizeof(mask), &mask);
}

/* Bring rtrx down (releases the rtdev_open "up" reference). */
static void run_ifconfig_down(void)
{
	char *const argv[] = { "/usr/xenomai/sbin/rtifconfig", "rtrx", "down", NULL };
	pid_t pid = fork();

	if (pid == 0) {
		execv(argv[0], argv);
		_exit(127);
	}
	if (pid > 0) {
		int status;
		waitpid(pid, &status, 0);
		dprintf(1, "E82C rtifconfig rtrx down done\n");
	}
}

static int param_read(const char *dir, const char *name, char *buf, size_t len)
{
	char path[128];
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), "%s%s", dir, name);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -errno;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n <= 0)
		return -EIO;
	buf[n] = 0;
	return 0;
}

static int param_read_int(const char *dir, const char *name)
{
	char buf[32];

	if (param_read(dir, name, buf, sizeof(buf)))
		return -1;
	return atoi(buf);
}

static int param_write_int(const char *dir, const char *name, int value)
{
	char path[128], text[32];
	int fd, n;

	snprintf(path, sizeof(path), "%s%s", dir, name);
	n = snprintf(text, sizeof(text), "%d\n", value);
	fd = open(path, O_WRONLY);
	if (fd < 0)
		return -errno;
	if (write(fd, text, n) != n) {
		close(fd);
		return -EIO;
	}
	close(fd);
	return 0;
}

static int open_bound(void)
{
	struct sockaddr_ll addr = {
		.sll_family = AF_PACKET,
		.sll_protocol = htons(0x88a4),
		.sll_ifindex = 0,
	};
	int fd = rt_dev_socket(AF_PACKET, SOCK_RAW, htons(0x88a4));

	if (fd < 0)
		return fd;
	if (rt_dev_bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		rt_dev_close(fd);
		return -1;
	}
	return fd;
}

static void *closer_thread(void *arg)
{
	(void)arg;
	g_close_result = rt_dev_close(g_fd);
	dprintf(1, "E82C close_thread_done result=%d\n", g_close_result);
	atomic_store_explicit(&g_close_done, 1, memory_order_release);
	return NULL;
}

/*
 * Park the rtnet-stack task in the barrier on the first injected frame,
 * verify it is in rtnet-stack context, then return with the barrier still
 * held. Returns 0 on success.
 */
static int park_one(void)
{
	int hits0 = param_read_int(RTPACKET_DIR, "e81_hits");
	int inflight0 = param_read_int(RTPACKET_DIR, "e81_inflight");
	char comm[16];
	int64_t deadline;

	if (param_write_int(RTPACKET_DIR, "e81_enable", 1))
		return -1;
	if (param_write_int(RTRX_DIR, "rtrx_count", 1))
		return -1;

	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	while (param_read_int(RTPACKET_DIR, "e81_inflight") == inflight0 &&
	       param_read_int(RTPACKET_DIR, "e81_hits") == hits0 &&
	       now_ns() < deadline)
		pause_ms(10);
	if (param_read_int(RTPACKET_DIR, "e81_inflight") == inflight0)
		return -2; /* never parked */

	if (param_read(RTPACKET_DIR, "e81_last_comm", comm, sizeof(comm)) ||
	    strcmp(comm, "rtnet-stack\n") != 0)
		return -3; /* wrong context */

	dprintf(1, "E82C parked comm=%s inflight=%d\n", comm,
		param_read_int(RTPACKET_DIR, "e81_inflight"));
	return 0;
}

/* Release the parked callback (disable barrier) and wait for drain. */
static void release_and_drain(void)
{
	param_write_int(RTPACKET_DIR, "e81_enable", 0);
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	{
		int64_t deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
		while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
		       now_ns() < deadline)
			pause_ms(10);
	}
}

/* Wait until the producer processed all requested frames. */
static int wait_injected(int total, int64_t deadline)
{
	do {
		int done = param_read_int(RTRX_DIR, "rtrx_injected") +
			   param_read_int(RTRX_DIR, "rtrx_dropped_pool");
		if (done >= total)
			return 0;
		pause_ms(10);
	} while (now_ns() < deadline);
	return -ETIMEDOUT;
}

static int c1_fifo(void)
{
	int injected0, dropped0, fifo0;
	int injected, dropped, fifo;
	int hits, exits, timeouts, skipped, track, devref;
	int64_t deadline;
	int r = 0;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	injected0 = param_read_int(RTRX_DIR, "rtrx_injected");
	dropped0 = param_read_int(RTRX_DIR, "rtrx_dropped_pool");
	fifo0 = param_read_int(RTNET_DIR, "rx_fifo_drops");

	r = park_one();
	if (r == -2)
		return 13;
	if (r == -3)
		return 14;
	if (r)
		return 11;

	if (param_write_int(RTRX_DIR, "rtrx_count", BACKLOG))
		return 12;
	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	if (wait_injected(1 + BACKLOG, deadline))
		return 12;

	injected = param_read_int(RTRX_DIR, "rtrx_injected") - injected0;
	dropped = param_read_int(RTRX_DIR, "rtrx_dropped_pool") - dropped0;
	fifo = param_read_int(RTNET_DIR, "rx_fifo_drops") - fifo0;
	dprintf(1, "E82C c1 injected=%d dropped_pool=%d fifo_drops=%d\n",
		injected, dropped, fifo);

	if (!(dropped == 0 && fifo > 0))
		r = 20;

	release_and_drain();
	rt_dev_close(g_fd);
	g_fd = -1;

	hits = param_read_int(RTPACKET_DIR, "e81_hits");
	exits = param_read_int(RTPACKET_DIR, "e81_exits");
	timeouts = param_read_int(RTPACKET_DIR, "e81_timeouts");
	skipped = param_read_int(RTPACKET_DIR, "e81_skipped");
	track = param_read_int(RTPACKET_DIR, "e81_track_errors");
	devref = param_read_int(RTPACKET_DIR, "e81_devref_balance");
	if (timeouts || skipped || track || devref)
		r = 20;

	dprintf(1, "E82C c1_exit status=%d %s injected=%d dropped_pool=%d fifo_drops=%d hits=%d exits=%d timeouts=%d skipped=%d track=%d devref=%d\n",
		r, r == 0 ? "PASS" : "FAIL", injected, dropped, fifo,
		hits, exits, timeouts, skipped, track, devref);
	return r;
}

static int c2_pool(void)
{
	int injected0, dropped0, fifo0;
	int injected, dropped, fifo;
	int dev_pool, r = 0;
	int64_t deadline;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	dev_pool = param_read_int(RTRX_DIR, "rtrx_dev_pool");
	if (dev_pool <= 0)
		return 11;
	injected0 = param_read_int(RTRX_DIR, "rtrx_injected");
	dropped0 = param_read_int(RTRX_DIR, "rtrx_dropped_pool");
	fifo0 = param_read_int(RTNET_DIR, "rx_fifo_drops");

	r = park_one();
	if (r == -2)
		return 13;
	if (r == -3)
		return 14;
	if (r)
		return 11;

	/* Inject more than the pool can hold. */
	if (param_write_int(RTRX_DIR, "rtrx_count", dev_pool + 8))
		return 12;
	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	if (wait_injected(1 + dev_pool + 8, deadline))
		return 12;

	injected = param_read_int(RTRX_DIR, "rtrx_injected") - injected0;
	dropped = param_read_int(RTRX_DIR, "rtrx_dropped_pool") - dropped0;
	fifo = param_read_int(RTNET_DIR, "rx_fifo_drops") - fifo0;
	dprintf(1, "E82C c2 dev_pool=%d injected=%d dropped_pool=%d fifo_drops=%d\n",
		dev_pool, injected, dropped, fifo);

	/* Pool exhaustion: alloc failures>0, FIFO never filled. */
	if (!(dropped > 0 && fifo == 0))
		r = 20;

	release_and_drain();
	rt_dev_close(g_fd);
	g_fd = -1;

	if (param_read_int(RTPACKET_DIR, "e81_timeouts") ||
	    param_read_int(RTPACKET_DIR, "e81_skipped") ||
	    param_read_int(RTPACKET_DIR, "e81_track_errors") ||
	    param_read_int(RTPACKET_DIR, "e81_devref_balance"))
		r = 20;

	dprintf(1, "E82C c2_exit status=%d %s injected=%d dropped_pool=%d fifo_drops=%d devref=%d\n",
		r, r == 0 ? "PASS" : "FAIL", injected, dropped, fifo,
		param_read_int(RTPACKET_DIR, "e81_devref_balance"));
	return r;
}

static int c3_close(void)
{
	pthread_t closer;
	int closing0, final0, hits0, exits0, timeouts0, skipped0, track0;
	int closing, final, hits, exits, timeouts, skipped, track;
	int r = 0;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	closing0 = param_read_int(RTPACKET_DIR, "e81_closing_drops");
	final0 = param_read_int(RTPACKET_DIR, "e81_final_close");
	hits0 = param_read_int(RTPACKET_DIR, "e81_hits");
	exits0 = param_read_int(RTPACKET_DIR, "e81_exits");
	timeouts0 = param_read_int(RTPACKET_DIR, "e81_timeouts");
	skipped0 = param_read_int(RTPACKET_DIR, "e81_skipped");
	track0 = param_read_int(RTPACKET_DIR, "e81_track_errors");

	r = park_one();
	if (r == -2)
		return 13;
	if (r == -3)
		return 14;
	if (r)
		return 11;

	/* Close from a second thread while the callback is parked. */
	atomic_store_explicit(&g_close_done, 0, memory_order_release);
	if (pthread_create(&closer, NULL, closer_thread, NULL)) {
		release_and_drain();
		rt_dev_close(g_fd);
		g_fd = -1;
		return 30;
	}
	{
		int64_t deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
		while (!atomic_load_explicit(&g_close_done, memory_order_acquire) &&
		       now_ns() < deadline)
			pause_ms(10);
	}
	pthread_join(closer, NULL);

	/* Now release the parked callback. */
	param_write_int(RTPACKET_DIR, "e81_enable", 0);
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	{
		int64_t deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
		while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
		       now_ns() < deadline)
			pause_ms(10);
	}

	closing = param_read_int(RTPACKET_DIR, "e81_closing_drops") - closing0;
	final = param_read_int(RTPACKET_DIR, "e81_final_close") - final0;
	hits = param_read_int(RTPACKET_DIR, "e81_hits") - hits0;
	exits = param_read_int(RTPACKET_DIR, "e81_exits") - exits0;
	timeouts = param_read_int(RTPACKET_DIR, "e81_timeouts") - timeouts0;
	skipped = param_read_int(RTPACKET_DIR, "e81_skipped") - skipped0;
	track = param_read_int(RTPACKET_DIR, "e81_track_errors") - track0;

	/* Strict order: parked -> close -> closing-drop -> final close. */
	if (!(g_close_result == 0 && hits == 1 && exits == 1 &&
	      closing == 1 && final == 1 && timeouts == 0 && skipped == 0 &&
	      track == 0 && param_read_int(RTPACKET_DIR, "e81_devref_balance") == 0))
		r = 30;

	dprintf(1, "E82C c3_exit status=%d %s close=%d closing_drop=%d final_close=%d hits=%d exits=%d timeouts=%d skipped=%d track=%d devref=%d\n",
		r, r == 0 ? "PASS" : "FAIL", g_close_result, closing, final,
		hits, exits, timeouts, skipped, track,
		param_read_int(RTPACKET_DIR, "e81_devref_balance"));
	return r;
}

static int c4_drain(void)
{
	pthread_t closer;
	int closing0, final0, hits0, exits0, timeouts0, skipped0, track0;
	int closing, final, hits, exits, timeouts, skipped, track;
	int r = 0;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	closing0 = param_read_int(RTPACKET_DIR, "e81_closing_drops");
	final0 = param_read_int(RTPACKET_DIR, "e81_final_close");
	hits0 = param_read_int(RTPACKET_DIR, "e81_hits");
	exits0 = param_read_int(RTPACKET_DIR, "e81_exits");
	timeouts0 = param_read_int(RTPACKET_DIR, "e81_timeouts");
	skipped0 = param_read_int(RTPACKET_DIR, "e81_skipped");
	track0 = param_read_int(RTPACKET_DIR, "e81_track_errors");

	/* Park on frame 1, leaving 4 more frames in the RX FIFO. */
	r = park_one();
	if (r == -2)
		return 13;
	if (r == -3)
		return 14;
	if (r)
		return 11;
	if (param_write_int(RTRX_DIR, "rtrx_count", 4))
		return 12;
	pause_ms(200); /* let the producer fill the FIFO behind the parked task */

	/* Close with residual frames still in the FIFO. */
	atomic_store_explicit(&g_close_done, 0, memory_order_release);
	if (pthread_create(&closer, NULL, closer_thread, NULL)) {
		release_and_drain();
		rt_dev_close(g_fd);
		g_fd = -1;
		return 40;
	}
	{
		int64_t deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
		while (!atomic_load_explicit(&g_close_done, memory_order_acquire) &&
		       now_ns() < deadline)
			pause_ms(10);
	}
	pthread_join(closer, NULL);

	param_write_int(RTPACKET_DIR, "e81_enable", 0);
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	{
		int64_t deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
		while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
		       now_ns() < deadline)
			pause_ms(10);
	}
	/* Give rtnet-stack time to drain the residual FIFO frames. */
	pause_ms(300);

	closing = param_read_int(RTPACKET_DIR, "e81_closing_drops") - closing0;
	final = param_read_int(RTPACKET_DIR, "e81_final_close") - final0;
	hits = param_read_int(RTPACKET_DIR, "e81_hits") - hits0;
	exits = param_read_int(RTPACKET_DIR, "e81_exits") - exits0;
	timeouts = param_read_int(RTPACKET_DIR, "e81_timeouts") - timeouts0;
	skipped = param_read_int(RTPACKET_DIR, "e81_skipped") - skipped0;
	track = param_read_int(RTPACKET_DIR, "e81_track_errors") - track0;

	/* Residual frames must NOT re-enter the unbound handler: hits stays 1. */
	if (!(g_close_result == 0 && hits == 1 && exits == 1 &&
	      closing == 1 && final == 1 && timeouts == 0 && skipped == 0 &&
	      track == 0 && param_read_int(RTPACKET_DIR, "e81_devref_balance") == 0))
		r = 40;

	dprintf(1, "E82C c4_exit status=%d %s close=%d closing_drop=%d final_close=%d hits=%d exits=%d timeouts=%d skipped=%d track=%d devref=%d\n",
		r, r == 0 ? "PASS" : "FAIL", g_close_result, closing, final,
		hits, exits, timeouts, skipped, track,
		param_read_int(RTPACKET_DIR, "e81_devref_balance"));
	return r;
}

/*
 * C5: module-unload protection. Queue one skb (socket holds a device
 * reference), verify ordinary delete_module fails (module in use), then
 * close (purge releases the reference), verify the balance returns to 0,
 * and retry unload successfully.
 */
static int c5_unload(void)
{
	int devref0, devref;
	int ret;
	int64_t deadline;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	devref0 = param_read_int(RTPACKET_DIR, "e81_devref_balance");

	/* Park on frame 1, then release so the frame is enqueued. */
	ret = park_one();
	if (ret == -2)
		return 13;
	if (ret == -3)
		return 14;
	if (ret)
		return 11;
	param_write_int(RTPACKET_DIR, "e81_enable", 0);
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
	       now_ns() < deadline)
		pause_ms(10);
	pause_ms(200); /* let the callback finish enqueue */

	/* Socket now holds exactly one device reference. */
	devref = param_read_int(RTPACKET_DIR, "e81_devref_balance") - devref0;
	dprintf(1, "E82C c5 queued devref=%d\n", devref);
	if (devref != 1) {
		dprintf(1, "E82C c5 FAIL unexpected_queued_devref=%d\n", devref);
		return 50;
	}

	/* 1. Ordinary delete_module must fail while a skb holds the ref. */
	errno = 0;
	ret = syscall(SYS_delete_module, "rt_rxtest", O_NONBLOCK);
	dprintf(1, "E82C c5 delete_module(queued)=%d errno=%d\n", ret, errno);
	if (ret == 0) {
		dprintf(1, "E82C c5 FAIL unload_succeeded_with_queued_skb\n");
		return 51;
	}

	/* 2. Close: purge releases the device reference. */
	if (rt_dev_close(g_fd)) {
		dprintf(1, "E82C c5 FAIL close\n");
		return 52;
	}
	g_fd = -1;
	devref = param_read_int(RTPACKET_DIR, "e81_devref_balance") - devref0;
	dprintf(1, "E82C c5 after_close devref=%d\n", devref);
	{
		char ref[32];
		param_read("/sys/module/rt_rxtest/", "refcnt", ref, sizeof(ref));
		dprintf(1, "E82C c5 modref refcnt=%s", ref);
	}
	if (devref != 0) {
		dprintf(1, "E82C c5 FAIL devref_leak=%d\n", devref);
		return 53;
	}

	/*
	 * The socket-side reference is now released. The device still holds
	 * an independent "up" reference (rtdev_open, rtdev.c:796), so the
	 * final unload is done by init after rtifconfig rtrx down.
	 */
	dprintf(1, "E82C c5_exit status=0 PASS (unload after down handled by init)\n");
	return 0;
}

/*
 * C6 (control): prove the device "up" reference (rtdev_open, rtdev.c:796)
 * alone blocks delete_module, and that rtifconfig down releases it.
 */
static int c6_up_ref(void)
{
	int ret;

	/* device is already up from init */
	errno = 0;
	ret = syscall(SYS_delete_module, "rt_rxtest", O_NONBLOCK);
	dprintf(1, "E82C c6 delete_module(up)=%d errno=%d\n", ret, errno);
	if (ret == 0) {
		dprintf(1, "E82C c6 FAIL up_ref_did_not_block\n");
		return 60;
	}

	run_ifconfig_down();

	errno = 0;
	ret = syscall(SYS_delete_module, "rt_rxtest", O_NONBLOCK);
	dprintf(1, "E82C c6 delete_module(down)=%d errno=%d\n", ret, errno);
	if (ret != 0) {
		dprintf(1, "E82C c6 FAIL down_did_not_release_up_ref\n");
		return 61;
	}

	dprintf(1, "E82C c6_exit status=0 PASS\n");
	return 0;
}

/*
 * C7 (main): isolate the socket skb device reference from the "up"
 * reference. After rtifconfig down releases the "up" reference, the only
 * remaining device reference is the socket skb's; ordinary delete_module
 * must still fail until the socket is closed and purged.
 */
static int c7_sock_ref(void)
{
	int devref0, devref;
	int ret;
	int64_t deadline;

	g_fd = open_bound();
	if (g_fd < 0)
		return 10;
	devref0 = param_read_int(RTPACKET_DIR, "e81_devref_balance");

	/* Queue one skb, then stop the producer and in-flight callback. */
	ret = park_one();
	if (ret == -2)
		return 13;
	if (ret == -3)
		return 14;
	if (ret)
		return 11;
	param_write_int(RTPACKET_DIR, "e81_enable", 0);
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
	       now_ns() < deadline)
		pause_ms(10);
	pause_ms(200);

	/* Device down: releases the "up" reference, NOT the socket skb ref. */
	run_ifconfig_down();

	devref = param_read_int(RTPACKET_DIR, "e81_devref_balance") - devref0;
	dprintf(1, "E82C c7 after_down devref=%d\n", devref);
	if (devref != 1) {
		dprintf(1, "E82C c7 FAIL socket_ref_lost_after_down=%d\n", devref);
		return 71;
	}

	/* Ordinary delete_module must fail: socket skb ref still holds it. */
	errno = 0;
	ret = syscall(SYS_delete_module, "rt_rxtest", O_NONBLOCK);
	dprintf(1, "E82C c7 delete_module(sock_ref)=%d errno=%d\n", ret, errno);
	if (ret == 0) {
		dprintf(1, "E82C c7 FAIL socket_ref_did_not_block\n");
		return 72;
	}

	/* Close socket: purge releases the socket skb device reference. */
	if (rt_dev_close(g_fd)) {
		dprintf(1, "E82C c7 FAIL close\n");
		return 73;
	}
	g_fd = -1;
	devref = param_read_int(RTPACKET_DIR, "e81_devref_balance") - devref0;
	dprintf(1, "E82C c7 after_close devref=%d\n", devref);
	if (devref != 0) {
		dprintf(1, "E82C c7 FAIL devref_leak=%d\n", devref);
		return 74;
	}

	/* Retry unload: must succeed now. */
	errno = 0;
	ret = syscall(SYS_delete_module, "rt_rxtest", O_NONBLOCK);
	dprintf(1, "E82C c7 delete_module(after_close)=%d errno=%d\n", ret, errno);
	if (ret != 0) {
		dprintf(1, "E82C c7 FAIL unload_failed_after_close\n");
		return 75;
	}

	dprintf(1, "E82C c7_exit status=0 PASS\n");
	return 0;
}

int main(int argc, char **argv)
{
	int ret;

	set_cpu(0);
	if (argc != 2)
		return 2;
	if (!strcmp(argv[1], "c1-fifo"))
		ret = c1_fifo();
	else if (!strcmp(argv[1], "c2-pool"))
		ret = c2_pool();
	else if (!strcmp(argv[1], "c3-close"))
		ret = c3_close();
	else if (!strcmp(argv[1], "c4-drain"))
		ret = c4_drain();
	else if (!strcmp(argv[1], "c5-unload"))
		ret = c5_unload();
	else if (!strcmp(argv[1], "c6-up-ref"))
		ret = c6_up_ref();
	else if (!strcmp(argv[1], "c7-sock-ref"))
		ret = c7_sock_ref();
	else
		return 2;
	dprintf(1, "E82C suite_done mode=%s status=%d\n", argv[1], ret);
	return ret;
}
