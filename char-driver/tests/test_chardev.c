// SPDX-License-Identifier: MIT
/*
 * Userspace test program for /dev/chardev_demo.
 *
 * Usage: ./test_chardev [/dev/chardev_demo]
 * Exit status: 0 if every check passed, 1 if any check failed, 2 on setup error.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "chardev_uapi.h"

static int g_checks;
static int g_failures;

static void check(const char *what, int cond)
{
	g_checks++;
	if (cond) {
		printf("  [PASS] %s\n", what);
	} else {
		g_failures++;
		printf("  [FAIL] %s (errno=%d: %s)\n", what, errno, strerror(errno));
	}
}

static void check_long(const char *what, long got, long want)
{
	g_checks++;
	if (got == want) {
		printf("  [PASS] %s (= %ld)\n", what, got);
	} else {
		g_failures++;
		printf("  [FAIL] %s: got %ld, want %ld (errno=%d: %s)\n",
		       what, got, want, errno, strerror(errno));
	}
}

int main(int argc, char **argv)
{
	const char *path = (argc > 1) ? argv[1] : "/dev/" CHARDEV_DEV_NAME;
	static const char msg[] = "hello kernel\n"; /* 13 bytes */
	int fd, fd2;
	ssize_t n;
	char buf[64];
	__u32 len;
	struct chardev_stats st;

	setvbuf(stdout, NULL, _IONBF, 0);
	printf("device: %s\n", path);

	fd = open(path, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open(%s): %s\n", path, strerror(errno));
		return 2;
	}

	/* 1. start from a known state */
	check("ioctl(RESET) succeeds", ioctl(fd, CHARDEV_IOC_RESET, 0) == 0);
	len = 0xFFFFFFFFu;
	check("ioctl(GET_LEN) succeeds", ioctl(fd, CHARDEV_IOC_GET_LEN, &len) == 0);
	check_long("length after reset", len, 0);

	/* 2. basic write -> length -> read back -> EOF */
	n = write(fd, msg, sizeof(msg) - 1);
	check_long("write() returns byte count", n, (long)(sizeof(msg) - 1));
	len = 0xFFFFFFFFu;
	ioctl(fd, CHARDEV_IOC_GET_LEN, &len);
	check_long("GET_LEN after write", len, (long)(sizeof(msg) - 1));
	check_long("lseek(fd, 0, SEEK_SET)", lseek(fd, 0, SEEK_SET), 0);
	memset(buf, 0, sizeof(buf));
	n = read(fd, buf, sizeof(buf));
	check("read() returns the same bytes", n == (ssize_t)(sizeof(msg) - 1) &&
	      memcmp(buf, msg, sizeof(msg) - 1) == 0);
	errno = 0;
	n = read(fd, buf, sizeof(buf));
	check("read() at end of file returns 0", n == 0);

	/* 3. overwrite in place without changing the buffer length */
	lseek(fd, 0, SEEK_SET);
	n = write(fd, "abc", 3);
	check_long("overwriting write returns 3", n, 3);
	ioctl(fd, CHARDEV_IOC_GET_LEN, &len);
	check_long("GET_LEN unchanged after overwrite", len, 13);
	lseek(fd, 0, SEEK_SET);
	memset(buf, 0, sizeof(buf));
	n = read(fd, buf, 13);
	check("overwritten prefix is visible",
	      n == 13 && memcmp(buf, "abclo kernel\n", 13) == 0);

	/* 4. append at the end */
	check_long("lseek(fd, 0, SEEK_END)", lseek(fd, 0, SEEK_END), 13);
	n = write(fd, "tail", 4);
	check_long("append write returns 4", n, 4);
	ioctl(fd, CHARDEV_IOC_GET_LEN, &len);
	check_long("GET_LEN after append", len, 17);
	lseek(fd, 13, SEEK_SET);
	memset(buf, 0, sizeof(buf));
	n = read(fd, buf, 4);
	check("appended bytes read back", n == 4 && memcmp(buf, "tail", 4) == 0);

	/* 5. statistics: 3 writes / 3 reads so far (13 + 13 + 4 bytes read) */
	memset(&st, 0, sizeof(st));
	check("ioctl(GET_STATS) succeeds", ioctl(fd, CHARDEV_IOC_GET_STATS, &st) == 0);
	check_long("stats.open_calls", (long)st.open_calls, 1);
	check_long("stats.open_count", (long)st.open_count, 1);
	check_long("stats.write_calls", (long)st.write_calls, 3);
	check_long("stats.bytes_written", (long long)st.bytes_written, 20);
	check_long("stats.bytes_read", (long long)st.bytes_read, 30);
	check("stats.read_calls >= 3", st.read_calls >= 3);
	check("stats.ioctl_calls > 0", st.ioctl_calls > 0);
	check_long("stats.buf_len", (long)st.buf_len, 17);
	check_long("stats.buf_size", (long)st.buf_size, CHARDEV_BUF_SIZE);

	/* 6. buffer boundary: short write at capacity, then ENOSPC */
	check_long("lseek to 6 bytes before end", lseek(fd, CHARDEV_BUF_SIZE - 6, SEEK_SET),
		   CHARDEV_BUF_SIZE - 6);
	n = write(fd, "0123456789", 10);
	check_long("write truncates at buffer capacity", n, 6);
	ioctl(fd, CHARDEV_IOC_GET_LEN, &len);
	check_long("GET_LEN at capacity", len, CHARDEV_BUF_SIZE);
	errno = 0;
	n = write(fd, "x", 1);
	check("write on a full buffer fails with ENOSPC", n == -1 && errno == ENOSPC);

	/* 7. reset clears data */
	check("ioctl(RESET) succeeds (second time)", ioctl(fd, CHARDEV_IOC_RESET, 0) == 0);
	ioctl(fd, CHARDEV_IOC_GET_LEN, &len);
	check_long("GET_LEN after reset", len, 0);
	lseek(fd, 0, SEEK_SET);
	n = read(fd, buf, sizeof(buf));
	check("read() after reset returns 0", n == 0);

	/* 8. unsupported ioctl */
	errno = 0;
	n = ioctl(fd, _IO('x', 1), 0);
	check("unknown ioctl fails with ENOTTY", n == -1 && errno == ENOTTY);

	/* 9. second open: shared buffer, independent file positions, open_count */
	fd2 = open(path, O_RDONLY);
	check("second open succeeds", fd2 >= 0);
	if (fd2 >= 0) {
		n = write(fd, "xyz", 3);
		check_long("write before shared-buffer check", n, 3);
		check_long("lseek(fd2, 0, SEEK_SET)", lseek(fd2, 0, SEEK_SET), 0);
		memset(buf, 0, sizeof(buf));
		n = read(fd2, buf, sizeof(buf));
		check("second fd sees the same kernel buffer",
		      n == 3 && memcmp(buf, "xyz", 3) == 0);
		memset(&st, 0, sizeof(st));
		ioctl(fd, CHARDEV_IOC_GET_STATS, &st);
		check_long("stats.open_count while two fds are open", (long)st.open_count, 2);
		close(fd2);
	}
	memset(&st, 0, sizeof(st));
	ioctl(fd, CHARDEV_IOC_GET_STATS, &st);
	check_long("stats.open_count after closing the second fd", (long)st.open_count, 1);

	close(fd);

	printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
