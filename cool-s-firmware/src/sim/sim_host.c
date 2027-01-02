/* for stat() on Windows drives */
#define _FILE_OFFSET_BITS 64

#include "sim_host.h"

#include <stdio.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>

#include <nsi_tasks.h>
#include <nsi_tracing.h>

/* prints appear at once, also through tools/sim.py */
static void buffer_lines(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
}
NSI_TASK(buffer_lines, PRE_BOOT_1, 0);

long long sim_host_changed(const char *path)
{
	struct stat info;

	if (stat(path, &info) != 0) {
		return -1;
	}
	return info.st_mtim.tv_sec * 1000000000LL + info.st_mtim.tv_nsec;
}

long sim_host_read(const char *path, void *out, unsigned long max)
{
	FILE *file = fopen(path, "rb");

	if (!file) {
		return -1;
	}
	size_t len = fread(out, 1, max, file);
	int failed = ferror(file);

	fclose(file);
	return failed ? -1 : (long)len;
}

void sim_host_random(void *out, unsigned long len)
{
	if (getrandom(out, len, 0) != (ssize_t)len) {
		nsi_print_error_and_exit("No random numbers\n");
	}
}

long long sim_host_time(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec * 1000000LL + now.tv_nsec / 1000;
}
