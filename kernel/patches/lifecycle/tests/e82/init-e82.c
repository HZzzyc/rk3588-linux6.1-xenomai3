/*
 * E8.2-B init: load the RTnet modules (including the rt_rxtest device),
 * bring up rtrx, and run the single-frame smoke test.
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

static int load_module(const char *path)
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
		int ret = syscall(SYS_init_module, image, used, "");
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

static void report_load(const char *name, const char *path)
{
	int ret = load_module(path);
	char line[256];
	int n = snprintf(line, sizeof(line), "E82 module %s: %s (%d)\n", name,
			 ret ? strerror(errno) : "loaded", ret);
	write(STDOUT_FILENO, line, n);
}

static void enable_trace_event(const char *name)
{
	char path[256];
	int fd;
	ssize_t ret;

	snprintf(path, sizeof(path), "/sys/kernel/debug/tracing/events/%s/enable", name);
	fd = open(path, O_WRONLY);
	if (fd < 0)
		return;
	ret = write(fd, "1\n", 2);
	close(fd);
	(void)ret;
}

int main(void)
{
	static const char *modules[][2] = {
		{ "rtnet", "/modules/rtnet.ko" },
		{ "rtpacket", "/modules/rtpacket.ko" },
		{ "loopback", "/modules/rt_loopback.ko" },
		{ "rtrx", "/modules/rt_rxtest.ko" },
	};
	char *const ifconfig_argv[] = { "/usr/xenomai/sbin/rtifconfig", "rtrx", "up", NULL };
	size_t i;
	pid_t child;
	int status;

	setenv("LD_LIBRARY_PATH", "/usr/xenomai/lib", 1);
	mount("devtmpfs", "/dev", "devtmpfs", 0, "mode=0755");
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mkdir("/sys/kernel/debug", 0755);
	if (mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL) == 0) {
		int trace_fd = open("/sys/kernel/debug/tracing/tracing_on", O_WRONLY);
		if (trace_fd >= 0) {
			write(trace_fd, "0\n", 2);
			close(trace_fd);
		}
		trace_fd = open("/sys/kernel/debug/tracing/trace", O_WRONLY);
		if (trace_fd >= 0) {
			write(trace_fd, "\n", 1);
			close(trace_fd);
		}
		enable_trace_event("cobalt_rtdm/cobalt_fd_lifetime");
		enable_trace_event("cobalt_rtdm/cobalt_fd_close");
		enable_trace_event("cobalt_rtdm/cobalt_rtnet_socket");
		trace_fd = open("/sys/kernel/debug/tracing/tracing_on", O_WRONLY);
		if (trace_fd >= 0) {
			write(trace_fd, "1\n", 2);
			close(trace_fd);
		}
	}

	write(STDOUT_FILENO, "E82 init: loading RTnet modules\n", 31);
	for (i = 0; i < sizeof(modules) / sizeof(modules[0]); i++)
		report_load(modules[i][0], modules[i][1]);

	if (access("/usr/xenomai/sbin/rtifconfig", X_OK) == 0) {
		child = fork();
		if (child == 0) {
			execv(ifconfig_argv[0], ifconfig_argv);
			perror("rtifconfig rtrx up");
			_exit(127);
		}
		if (child > 0) {
			waitpid(child, &status, 0);
			write(STDOUT_FILENO, "E82 init: rtifconfig rtrx up done\n", 33);
		}
	}

	if (access("/tests/e82-smoke", X_OK) == 0) {
		child = fork();
		if (child == 0) {
			execl("/tests/e82-smoke", "e82-smoke", NULL);
			_exit(127);
		}
		if (child > 0 && waitpid(child, &status, 0) == child)
			dprintf(STDOUT_FILENO, "E82 smoke child_status=0x%x\n", status);
	}

	write(STDOUT_FILENO, "E82 init: done\n", 15);
	for (;;)
		pause();
}
