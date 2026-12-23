/*
 * E8.2-B single-frame smoke test.
 *
 * Proves that a frame injected via the rt_rxtest device travels:
 *   rtnetif_rx() -> global RX FIFO -> rt_stack_mgr_task (rtnet-stack)
 *   -> rt_stack_deliver() -> rt_packet_rcv()
 * and that the RTpacket callback runs in the rtnet-stack task, where the
 * E81 barrier can safely park and be released.
 *
 * Exit codes:
 *   0   PASS
 *   10  socket open/bind failed
 *   11  params missing / precondition dirty
 *   12  injection trigger failed
 *   13  callback never reached the barrier
 *   14  callback not in rtnet-stack context (comm mismatch)
 *   15  release failed / barrier did not drain
 *   16  frame not received or payload mismatch
 *   17  counter accounting mismatch (timeouts/skipped/track/pool)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_packet.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <rtdm/net.h>
#include <rtdm/rtdm.h>

#define RTPACKET_DIR "/sys/module/rtpacket/parameters/"
#define RTRX_DIR "/sys/module/rt_rxtest/parameters/"
#define NS_PER_MS 1000000LL
/* Budgets; kernel barrier deadline is 2000 ms. */
#define WAIT_BUDGET_MS 3000
#define RECV_BUDGET_MS 3000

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

static int open_bound(void)
{
	struct sockaddr_ll addr = {
		.sll_family = AF_PACKET,
		.sll_protocol = htons(0x88a4),
		.sll_ifindex = 0,	/* accept frames from any device */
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

int main(void)
{
	struct iovec iov;
	struct msghdr msg;
	unsigned char frame[128];
	char comm[16];
	int fd, hits0, exits0, timeouts0, skipped0, track0;
	int injected0, dropped0, release0;
	int hits, exits, timeouts, skipped, track, injected, dropped;
	int64_t t0, deadline;
	int status = 0, n;

	set_cpu(0);

	fd = open_bound();
	if (fd < 0) {
		dprintf(1, "E82 FAIL open_bound=%d\n", fd);
		return 10;
	}

	/* Read precondition counters. */
	hits0 = param_read_int(RTPACKET_DIR, "e81_hits");
	exits0 = param_read_int(RTPACKET_DIR, "e81_exits");
	timeouts0 = param_read_int(RTPACKET_DIR, "e81_timeouts");
	skipped0 = param_read_int(RTPACKET_DIR, "e81_skipped");
	track0 = param_read_int(RTPACKET_DIR, "e81_track_errors");
	release0 = param_read_int(RTPACKET_DIR, "e81_release");
	injected0 = param_read_int(RTRX_DIR, "rtrx_injected");
	dropped0 = param_read_int(RTRX_DIR, "rtrx_dropped_pool");
	if (hits0 < 0 || exits0 < 0 || timeouts0 < 0 || skipped0 < 0 ||
	    track0 < 0 || release0 < 0 || injected0 < 0 || dropped0 < 0) {
		dprintf(1, "E82 FAIL params_missing\n");
		status = 11;
		goto close_out;
	}

	if (param_write_int(RTPACKET_DIR, "e81_enable", 1)) {
		dprintf(1, "E82 FAIL enable_failed\n");
		status = 11;
		goto close_out;
	}

	t0 = now_ns();
	deadline = t0 + WAIT_BUDGET_MS * NS_PER_MS;

	/* Trigger a single frame injection through rtnetif_rx(). */
	if (param_write_int(RTRX_DIR, "rtrx_count", 1)) {
		dprintf(1, "E82 FAIL trigger_failed\n");
		status = 12;
		goto release_out;
	}

	/* Wait for the callback to enter the barrier. */
	while (param_read_int(RTPACKET_DIR, "e81_hits") == hits0 &&
	       now_ns() < deadline)
		pause_ms(10);
	if (param_read_int(RTPACKET_DIR, "e81_hits") == hits0) {
		dprintf(1, "E82 FAIL barrier_never_hit\n");
		status = 13;
		goto release_out;
	}

	/* Prove the callback ran in the rtnet-stack task. */
	if (param_read(RTPACKET_DIR, "e81_last_comm", comm, sizeof(comm)) ||
	    strcmp(comm, "rtnet-stack\n") != 0) {
		dprintf(1, "E82 FAIL callback_comm='%s' expected='rtnet-stack'\n",
			comm);
		status = 14;
		goto release_out;
	}

	/* Release the barrier. */
	if (param_write_int(RTPACKET_DIR, "e81_release", release0 + 1)) {
		dprintf(1, "E82 FAIL release_failed\n");
		status = 15;
		goto release_out;
	}

	/* Wait for the callback to leave the barrier. */
	deadline = now_ns() + WAIT_BUDGET_MS * NS_PER_MS;
	while (param_read_int(RTPACKET_DIR, "e81_inflight") > 0 &&
	       now_ns() < deadline)
		pause_ms(10);
	if (param_read_int(RTPACKET_DIR, "e81_inflight") != 0) {
		dprintf(1, "E82 FAIL inflight_not_drained=%d\n",
			param_read_int(RTPACKET_DIR, "e81_inflight"));
		status = 15;
		goto release_out;
	}

	/* Receive the injected frame. */
	memset(&msg, 0, sizeof(msg));
	iov.iov_base = frame;
	iov.iov_len = sizeof(frame);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;

	deadline = now_ns() + RECV_BUDGET_MS * NS_PER_MS;
	n = -EWOULDBLOCK;
	while (n < 0 && now_ns() < deadline) {
		n = rt_dev_recvmsg(fd, &msg, MSG_DONTWAIT);
		if (n < 0 && n != -EWOULDBLOCK && n != -EAGAIN)
			break;
		if (n < 0)
			pause_ms(10);
	}
	if (n < 14 || memmem(frame, n, "E82-RX-SMOKE-", 13) == NULL) {
		dprintf(1, "E82 FAIL recv=%d payload_mismatch\n", n);
		status = 16;
		goto release_out;
	}

	rt_dev_close(fd);
	fd = -1;
	param_write_int(RTPACKET_DIR, "e81_enable", 0);

	hits = param_read_int(RTPACKET_DIR, "e81_hits") - hits0;
	exits = param_read_int(RTPACKET_DIR, "e81_exits") - exits0;
	timeouts = param_read_int(RTPACKET_DIR, "e81_timeouts") - timeouts0;
	skipped = param_read_int(RTPACKET_DIR, "e81_skipped") - skipped0;
	track = param_read_int(RTPACKET_DIR, "e81_track_errors") - track0;
	injected = param_read_int(RTRX_DIR, "rtrx_injected") - injected0;
	dropped = param_read_int(RTRX_DIR, "rtrx_dropped_pool") - dropped0;

	dprintf(1, "E82 result recv=%d comm=%s hits=%d exits=%d timeouts=%d skipped=%d track_delta=%d injected=%d dropped_pool=%d\n",
		n, comm, hits, exits, timeouts, skipped, track, injected, dropped);

	if (hits != 1 || exits != 1 || timeouts != 0 || skipped != 0 ||
	    track != 0 || injected != 1 || dropped != 0)
		status = 17;

	dprintf(1, "E82 smoke_exit status=%d verdict=%s\n", status,
		status == 0 ? "PASS" : "FAIL");
	return status;

release_out:
	param_write_int(RTPACKET_DIR, "e81_release",
			param_read_int(RTPACKET_DIR, "e81_release") + 1);
	param_write_int(RTPACKET_DIR, "e81_enable", 0);
close_out:
	if (fd >= 0)
		rt_dev_close(fd);
	dprintf(1, "E82 smoke_exit status=%d verdict=FAIL\n", status);
	return status;
}
