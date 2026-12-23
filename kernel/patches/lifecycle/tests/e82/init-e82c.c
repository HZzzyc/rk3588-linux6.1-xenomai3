/*
 * E8.2-C init: load modules with a selectable test mode and dev_pool size,
 * bring up rtrx, run one e82-ctl mode, and (for c4) perform the controlled
 * device unregister. Test selection via kernel cmdline: e82_mode=..., e82_pool=...
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static char mode[32] = "c1-fifo";
static unsigned int pool = 64;

static void parse_cmdline(void)
{
	char buf[2048];
	int fd = open("/proc/cmdline", O_RDONLY);
	ssize_t n;
	char *save = NULL, *tok;

	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (tok = strtok_r(buf, " \n", &save); tok; tok = strtok_r(NULL, " \n", &save)) {
		if (!strncmp(tok, "e82_mode=", 9))
			snprintf(mode, sizeof(mode), "%s", tok + 9);
		else if (!strncmp(tok, "e82_pool=", 9))
			pool = (unsigned int)atoi(tok + 9);
	}
}

static int load_module(const char *path, const char *params)
{
	char *image = malloc(32 * 1024 * 1024);
	size_t used = 0;
	int fd = open(path, O_RDONLY);

	if (image == NULL)
		return -ENOMEM;
	if (fd < 0)
		goto fail;
	while (used < 32 * 1024 * 1024) {
		ssize_t n = read(fd, image + used, 32 * 1024 * 1024 - used);
		if (n < 0) {
			close(fd);
			goto fail;
		}
		if (n == 0)
			break;
		used += n;
	}
	close(fd);
	{
		int ret = syscall(SYS_init_module, image, used, params);
		int err = errno;
		free(image);
		errno = err;
		return ret;
	}
fail:
	{
		int err = errno;
		free(image);
		errno = err;
		return -err;
	}
}

static void report_load(const char *name, const char *path, const char *params)
{
	int ret = load_module(path, params);
	char line[256];
	int n = snprintf(line, sizeof(line), "E82C module %s: %s (%d)\n", name,
			 ret ? strerror(errno) : "loaded", ret);
	write(STDOUT_FILENO, line, n);
}

static int unload_module(const char *name)
{
	int ret = syscall(SYS_delete_module, name, O_NONBLOCK);
	dprintf(STDOUT_FILENO, "E82C delete_module %s: %s (%d)\n", name,
		ret ? strerror(errno) : "ok", ret);
	return ret;
}

static void run_ifconfig(const char *dev, const char *op)
{
	char *const argv[] = { "/usr/xenomai/sbin/rtifconfig", (char *)dev, (char *)op, NULL };
	pid_t child = fork();

	if (child == 0) {
		execv(argv[0], argv);
		_exit(127);
	}
	if (child > 0) {
		int status;
		waitpid(child, &status, 0);
		dprintf(STDOUT_FILENO, "E82C rtifconfig %s %s done\n", dev, op);
	}
}

static void enable_trace(void)
{
	int fd = open("/sys/kernel/debug/tracing/tracing_on", O_WRONLY);
	if (fd >= 0) {
		write(fd, "0\n", 2);
		close(fd);
	}
	fd = open("/sys/kernel/debug/tracing/trace", O_WRONLY);
	if (fd >= 0) {
		write(fd, "\n", 1);
		close(fd);
	}
	{
		const char *ev[] = { "cobalt_rtdm/cobalt_fd_lifetime",
				     "cobalt_rtdm/cobalt_fd_close",
				     "cobalt_rtdm/cobalt_rtnet_socket" };
		size_t i;
		for (i = 0; i < sizeof(ev) / sizeof(ev[0]); i++) {
			char path[256];
			snprintf(path, sizeof(path),
				 "/sys/kernel/debug/tracing/events/%s/enable", ev[i]);
			fd = open(path, O_WRONLY);
			if (fd >= 0) {
				write(fd, "1\n", 2);
				close(fd);
			}
		}
	}
	fd = open("/sys/kernel/debug/tracing/tracing_on", O_WRONLY);
	if (fd >= 0) {
		write(fd, "1\n", 2);
		close(fd);
	}
}

int main(void)
{
	char poolparam[64];
	pid_t child;
	int status;

	setenv("LD_LIBRARY_PATH", "/usr/xenomai/lib", 1);
	mount("devtmpfs", "/dev", "devtmpfs", 0, "mode=0755");
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mkdir("/sys/kernel/debug", 0755);
	mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
	enable_trace();

	parse_cmdline();
	snprintf(poolparam, sizeof(poolparam), "rtrx_dev_pool=%u", pool);
	dprintf(STDOUT_FILENO, "E82C init mode=%s pool=%u\n", mode, pool);

	report_load("rtnet", "/modules/rtnet.ko", "");
	report_load("rtpacket", "/modules/rtpacket.ko", "");
	report_load("loopback", "/modules/rt_loopback.ko", "");
	report_load("rtrx", "/modules/rt_rxtest.ko", poolparam);

	run_ifconfig("rtrx", "up");

	child = fork();
	if (child == 0) {
		execl("/tests/e82-ctl", "e82-ctl", mode, NULL);
		_exit(127);
	}
	if (child > 0 && waitpid(child, &status, 0) == child)
		dprintf(STDOUT_FILENO, "E82C child_status=0x%x\n", status);

	if (!strcmp(mode, "c4-drain") || !strcmp(mode, "c5-unload")) {
		/* Controlled device unregister after the test. */
		run_ifconfig("rtrx", "down");
		unload_module("rt_rxtest");
	}

	dprintf(STDOUT_FILENO, "E82C init: done\n");
	for (;;)
		pause();
}
