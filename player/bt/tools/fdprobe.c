#define _GNU_SOURCE
#include <dbus/dbus.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *name = "org.funeos.FdProbe";
static const char *iface = "org.funeos.FdProbe";
static const char *payload = "funeos-fdprobe\n";

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static DBusConnection *bus(void) {
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *c = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!c) {
        printf("connect failed: %s\n", err.message);
        exit(1);
    }
    dbus_connection_set_exit_on_disconnect(c, FALSE);
    return c;
}

static int serve(void) {
    DBusConnection *c = bus();
    DBusError err;
    dbus_error_init(&err);
    int r = dbus_bus_request_name(c, name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        printf("name failed: %d %s\n", r, err.message ? err.message : "");
        return 1;
    }
    printf("serving %s\n", name);
    fflush(stdout);
    for (;;) {
        if (!dbus_connection_read_write(c, 1000)) {
            printf("disconnected\n");
            return 1;
        }
        DBusMessage *m;
        while ((m = dbus_connection_pop_message(c))) {
            if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
                printf("disconnected\n");
                dbus_message_unref(m);
                return 1;
            }
            if (dbus_message_is_method_call(m, iface, "Pipe")) {
                int p[2];
                DBusMessage *reply;
                if (pipe2(p, O_CLOEXEC) == 0) {
                    ssize_t w = write(p[1], payload, strlen(payload));
                    close(p[1]);
                    reply = dbus_message_new_method_return(m);
                    dbus_message_append_args(reply, DBUS_TYPE_UNIX_FD, &p[0], DBUS_TYPE_INVALID);
                    close(p[0]);
                    printf("pipe served, %zd bytes\n", w);
                } else {
                    reply = dbus_message_new_error(m, DBUS_ERROR_FAILED, strerror(errno));
                }
                dbus_connection_send(c, reply, NULL);
                dbus_message_unref(reply);
                fflush(stdout);
            }
            dbus_message_unref(m);
        }
    }
}

static int call(void) {
    DBusConnection *c = bus();
    printf("unix fd passing %s\n", dbus_connection_can_send_type(c, DBUS_TYPE_UNIX_FD) ? "yes" : "no");
    DBusMessage *m = dbus_message_new_method_call(name, "/", iface, "Pipe");
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(c, m, 5000, &err);
    dbus_message_unref(m);
    if (!reply) {
        printf("call failed: %s\n", err.message);
        return 1;
    }
    int fd = -1;
    if (!dbus_message_get_args(reply, &err, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID)) {
        printf("no fd: %s\n", err.message);
        return 1;
    }
    char buf[64];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) {
        printf("read failed\n");
        return 1;
    }
    buf[n] = 0;
    int ok = strcmp(buf, payload) == 0;
    printf("fd read %zd bytes, %s\n", n, ok ? "match" : "mismatch");
    return ok ? 0 : 1;
}

static int watch(int seconds) {
    DBusConnection *c = bus();
    printf("watching, exit on disconnect off\n");
    fflush(stdout);
    long end = now_ms() + seconds * 1000L;
    int lost = 0;
    while (now_ms() < end) {
        if (lost) {
            usleep(200000);
            continue;
        }
        int up = dbus_connection_read_write(c, 200);
        DBusMessage *m;
        while ((m = dbus_connection_pop_message(c))) {
            if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
                lost = 1;
                printf("Disconnected signal, still alive\n");
            }
            dbus_message_unref(m);
        }
        if (!up && !lost) {
            lost = 1;
            printf("disconnected without the signal\n");
        }
        if (lost) {
            fflush(stdout);
            dbus_connection_close(c);
            dbus_connection_unref(c);
        }
    }
    printf("alive at end, %s\n", lost ? "bus lost" : "bus kept");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "serve") == 0) {
        return serve();
    }
    if (argc >= 2 && strcmp(argv[1], "call") == 0) {
        return call();
    }
    if (argc >= 2 && strcmp(argv[1], "watch") == 0) {
        return watch(argc >= 3 ? atoi(argv[2]) : 30);
    }
    fprintf(stderr, "usage: bt-fdprobe serve | call | watch [SECONDS]\n");
    return 2;
}
