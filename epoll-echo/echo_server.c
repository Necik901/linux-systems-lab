// SPDX-License-Identifier: MIT
/*
 * echo_server.c - single-threaded, edge-triggered epoll echo server
 *
 * Design
 *   - One event loop, one epoll instance, every socket is non-blocking.
 *   - Sockets are registered with EPOLLET (edge-triggered), so each event must
 *     be driven to EAGAIN: reads loop until EAGAIN, writes loop until the
 *     pending buffer is drained or write() returns EAGAIN.
 *   - Each connection owns a 64 KiB output buffer. Bytes read from the socket
 *     go straight into its tail and are flushed from its head. When the buffer
 *     fills up, EPOLLIN is disabled for that connection and EPOLLOUT added, so
 *     the kernel receive buffer applies back-pressure to the peer instead of
 *     the server dropping data or allocating without bound. Once drained,
 *     EPOLLIN is re-armed with epoll_ctl(MOD), which re-triggers ET for any
 *     data that arrived while reading was paused.
 *   - Half-close is supported: after read() returns 0 the remaining output is
 *     flushed, then the connection is closed.
 *
 * Usage: ./echo_server [port]   (default 9000)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#define DEFAULT_PORT   9000
#define MAX_EVENTS     128
#define MAX_CONNS      1024
#define MAX_FD         65536
#define OUT_BUF_SIZE   65536
#define LISTEN_BACKLOG 128

struct conn {
	int fd;
	uint32_t events;   /* epoll mask currently registered (always incl. EPOLLET) */
	char out[OUT_BUF_SIZE];
	size_t out_len;    /* valid bytes in out[]                                    */
	size_t out_sent;   /* bytes already accepted by the kernel                    */
	int peer_closed;   /* read() returned 0                                       */
};

static int g_epfd = -1;
static struct conn *g_conns[MAX_FD];
static int g_conn_count;
static uint64_t g_total_conns;
static uint64_t g_total_bytes;
static volatile sig_atomic_t g_stop;

static void on_signal(int signo)
{
	(void)signo;
	g_stop = 1;
}

static void conn_close(struct conn *c)
{
	int fd = c->fd;

	epoll_ctl(g_epfd, EPOLL_CTL_DEL, fd, NULL);
	close(fd);
	if (fd >= 0 && fd < MAX_FD && g_conns[fd] == c) {
		g_conns[fd] = NULL;
		g_conn_count--;
	}
	free(c);
}

/* Recompute the interesting events from the connection state and apply them. */
static void conn_update_events(struct conn *c)
{
	uint32_t ev = EPOLLET;
	struct epoll_event e;

	if (!c->peer_closed && c->out_len < OUT_BUF_SIZE)
		ev |= EPOLLIN;
	if (c->out_sent < c->out_len)
		ev |= EPOLLOUT;

	if (ev == c->events)
		return;

	e.events = ev;
	e.data.fd = c->fd;
	if (epoll_ctl(g_epfd, EPOLL_CTL_MOD, c->fd, &e) < 0) {
		perror("epoll_ctl(MOD)");
		return;
	}
	c->events = ev;
}

/*
 * Flush pending output.
 * Returns 1 when everything has been written, 0 on EAGAIN, -1 on a fatal error.
 */
static int conn_flush(struct conn *c)
{
	while (c->out_sent < c->out_len) {
		ssize_t n = write(c->fd, c->out + c->out_sent,
				  c->out_len - c->out_sent);

		if (n > 0) {
			c->out_sent += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return 0;
		return -1;
	}
	c->out_sent = 0;
	c->out_len = 0;
	return 1;
}

static void conn_handle(struct conn *c, uint32_t revents)
{
	int fatal = 0;

	if (revents & EPOLLERR) {
		conn_close(c);
		return;
	}

	if ((revents & EPOLLIN) && !c->peer_closed) {
		for (;;) {
			ssize_t n;

			/* Make room at the tail from bytes already sent. */
			if (c->out_len == OUT_BUF_SIZE) {
				if (c->out_sent == 0)
					break; /* really full: wait for EPOLLOUT */
				memmove(c->out, c->out + c->out_sent,
					c->out_len - c->out_sent);
				c->out_len -= c->out_sent;
				c->out_sent = 0;
			}

			n = read(c->fd, c->out + c->out_len,
				 OUT_BUF_SIZE - c->out_len);
			if (n > 0) {
				c->out_len += (size_t)n;
				g_total_bytes += (uint64_t)n;
				if (conn_flush(c) < 0) {
					fatal = 1;
					break;
				}
				continue;
			}
			if (n == 0) {
				c->peer_closed = 1;
				break;
			}
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			fatal = 1;
			break;
		}
	}

	if (fatal) {
		conn_close(c);
		return;
	}

	if (revents & EPOLLOUT) {
		if (conn_flush(c) < 0) {
			conn_close(c);
			return;
		}
	}

	if (revents & EPOLLHUP) {
		conn_close(c);
		return;
	}

	if (c->peer_closed && c->out_sent == c->out_len) {
		conn_close(c);
		return;
	}

	conn_update_events(c);
}

static void do_accept(int listen_fd)
{
	for (;;) {
		int fd = accept4(listen_fd, NULL, NULL,
				 SOCK_NONBLOCK | SOCK_CLOEXEC);
		struct conn *c;
		struct epoll_event ev;

		if (fd < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			perror("accept4");
			break;
		}

		if (fd >= MAX_FD || g_conn_count >= MAX_CONNS) {
			fprintf(stderr, "connection limit reached, rejecting fd %d\n", fd);
			close(fd);
			continue;
		}

		c = calloc(1, sizeof(*c));
		if (!c) {
			perror("calloc");
			close(fd);
			continue;
		}
		c->fd = fd;
		c->events = EPOLLIN | EPOLLET;

		ev.events = c->events;
		ev.data.fd = fd;
		if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
			perror("epoll_ctl(ADD)");
			free(c);
			close(fd);
			continue;
		}

		g_conns[fd] = c;
		g_conn_count++;
		g_total_conns++;
	}
}

int main(int argc, char **argv)
{
	int port = DEFAULT_PORT;
	int listen_fd;
	int yes = 1;
	int i;
	struct sockaddr_in addr;
	struct epoll_event ev;
	struct epoll_event events[MAX_EVENTS];
	struct sigaction sa;

	if (argc > 1) {
		port = atoi(argv[1]);
		if (port < 1 || port > 65535) {
			fprintf(stderr, "usage: %s [port]\n", argv[0]);
			return 2;
		}
	}

	signal(SIGPIPE, SIG_IGN);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* no SA_RESTART: epoll_wait should return EINTR */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (listen_fd < 0) {
		perror("socket");
		return 1;
	}

	if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) < 0) {
		perror("setsockopt(SO_REUSEADDR)");
		close(listen_fd);
		return 1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons((uint16_t)port);

	if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("bind");
		close(listen_fd);
		return 1;
	}
	if (listen(listen_fd, LISTEN_BACKLOG) < 0) {
		perror("listen");
		close(listen_fd);
		return 1;
	}

	g_epfd = epoll_create1(EPOLL_CLOEXEC);
	if (g_epfd < 0) {
		perror("epoll_create1");
		close(listen_fd);
		return 1;
	}

	ev.events = EPOLLIN | EPOLLET;
	ev.data.fd = listen_fd;
	if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
		perror("epoll_ctl(ADD listen)");
		close(g_epfd);
		close(listen_fd);
		return 1;
	}

	printf("echo_server: listening on 0.0.0.0:%d (epoll, edge-triggered, max %d conns)\n",
	       port, MAX_CONNS);
	fflush(stdout);

	while (!g_stop) {
		int n = epoll_wait(g_epfd, events, MAX_EVENTS, -1);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			perror("epoll_wait");
			break;
		}

		for (i = 0; i < n; i++) {
			int fd = events[i].data.fd;

			if (fd == listen_fd) {
				do_accept(listen_fd);
			} else {
				struct conn *c = (fd >= 0 && fd < MAX_FD) ?
						 g_conns[fd] : NULL;

				if (c)
					conn_handle(c, events[i].events);
			}
		}
	}

	/* Graceful shutdown: drop every live connection and report totals. */
	for (i = 0; i < MAX_FD; i++) {
		if (g_conns[i])
			conn_close(g_conns[i]);
	}
	close(listen_fd);
	close(g_epfd);

	printf("echo_server: stopped, connections=%llu bytes_echoed=%llu\n",
	       (unsigned long long)g_total_conns,
	       (unsigned long long)g_total_bytes);
	return 0;
}
