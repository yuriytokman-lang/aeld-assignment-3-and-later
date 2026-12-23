#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <syslog.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define PORT "9000"
#define DATA_FILE "/var/tmp/aesdsocketdata"
#define BUF_SIZE 1024

static volatile sig_atomic_t caught_signal = 0;

static void signal_handler(int signo)
{
    if (signo == SIGINT || signo == SIGTERM) {
        caught_signal = 1;
    }
}

static void daemonize(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        exit(EXIT_FAILURE);
    }
    if (pid > 0) {
        exit(EXIT_SUCCESS);
    }
    if (setsid() < 0) {
        exit(EXIT_FAILURE);
    }
    if (chdir("/") < 0) {
        exit(EXIT_FAILURE);
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) {
            close(devnull);
        }
    }
}

int main(int argc, char *argv[])
{
    bool run_as_daemon = false;
    int opt;
    while ((opt = getopt(argc, argv, "d")) != -1) {
        if (opt == 'd') {
            run_as_daemon = true;
        }
    }

    openlog("aesdsocket", LOG_PID, LOG_USER);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    if (sigaction(SIGINT, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0) {
        syslog(LOG_ERR, "Failed to register signal handlers: %s", strerror(errno));
        closelog();
        return -1;
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(NULL, PORT, &hints, &res) != 0) {
        syslog(LOG_ERR, "getaddrinfo failed: %s", strerror(errno));
        closelog();
        return -1;
    }

    int server_fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (server_fd < 0) {
        syslog(LOG_ERR, "socket failed: %s", strerror(errno));
        freeaddrinfo(res);
        closelog();
        return -1;
    }

    int yes = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    if (bind(server_fd, res->ai_addr, res->ai_addrlen) < 0) {
        syslog(LOG_ERR, "bind failed: %s", strerror(errno));
        close(server_fd);
        freeaddrinfo(res);
        closelog();
        return -1;
    }
    freeaddrinfo(res);

    if (run_as_daemon) {
        daemonize();
    }

    if (listen(server_fd, 10) < 0) {
        syslog(LOG_ERR, "listen failed: %s", strerror(errno));
        close(server_fd);
        closelog();
        return -1;
    }

    while (!caught_signal) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &addr_len);
        if (client_fd < 0) {
            if (errno == EINTR && caught_signal) {
                break;
            }
            continue;
        }

        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
        syslog(LOG_INFO, "Accepted connection from %s", client_ip);

        char *pkt_buf = NULL;
        size_t pkt_len = 0;
        char recv_buf[BUF_SIZE];
        ssize_t bytes_read;

        while (!caught_signal && (bytes_read = recv(client_fd, recv_buf, sizeof(recv_buf), 0)) > 0) {
            char *new_buf = realloc(pkt_buf, pkt_len + bytes_read + 1);
            if (!new_buf) {
                syslog(LOG_ERR, "realloc failed");
                free(pkt_buf);
                pkt_buf = NULL;
                pkt_len = 0;
                break;
            }
            pkt_buf = new_buf;
            memcpy(pkt_buf + pkt_len, recv_buf, bytes_read);
            pkt_len += bytes_read;
            pkt_buf[pkt_len] = '\0';

            char *newline_pos;
            while ((newline_pos = memchr(pkt_buf, '\n', pkt_len)) != NULL) {
                size_t line_len = (newline_pos - pkt_buf) + 1;

                int data_fd = open(DATA_FILE, O_CREAT | O_WRONLY | O_APPEND, 0644);
                if (data_fd >= 0) {
                    size_t written = 0;
                    while (written < line_len) {
                        ssize_t w = write(data_fd, pkt_buf + written, line_len - written);
                        if (w <= 0) break;
                        written += w;
                    }
                    close(data_fd);
                }

                int read_fd = open(DATA_FILE, O_RDONLY);
                if (read_fd >= 0) {
                    char send_buf[BUF_SIZE];
                    ssize_t r;
                    while ((r = read(read_fd, send_buf, sizeof(send_buf))) > 0) {
                        ssize_t sent = 0;
                        while (sent < r) {
                            ssize_t s = send(client_fd, send_buf + sent, r - sent, 0);
                            if (s <= 0) break;
                            sent += s;
                        }
                    }
                    close(read_fd);
                }

                size_t remaining = pkt_len - line_len;
                memmove(pkt_buf, pkt_buf + line_len, remaining);
                pkt_len = remaining;
                pkt_buf[pkt_len] = '\0';
            }
        }

        free(pkt_buf);
        close(client_fd);
        syslog(LOG_INFO, "Closed connection from %s", client_ip);
    }

    if (caught_signal) {
        syslog(LOG_INFO, "Caught signal, exiting");
    }

    close(server_fd);
    unlink(DATA_FILE);
    closelog();
    return 0;
}
