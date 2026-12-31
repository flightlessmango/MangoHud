// Run on a test X server, e.g. xvfb-run -a ./test-mangoapp /path/to/mangoapp hidden
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <sys/msg.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "../src/app/mangoapp_proto.h"

using namespace std::chrono_literals;

// Another client can destroy its window between (Un)MapNotify and
// XGetWindowProperty. Keep Xlib from exiting before we reap our child.
static bool x_error = false;
static int handle_error(Display *, XErrorEvent *event) {
    if (event->error_code != BadWindow || event->request_code != X_GetProperty) {
        fprintf(stderr, "X error %u on request %u\n", event->error_code, event->request_code);
        x_error = true;
    }
    return 0;
}

static Window wait_for_overlay(Display *dpy, pid_t pid, bool hidden) {
    const Atom owner = XInternAtom(dpy, "_NET_WM_PID", False);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    // MangoApp first maps its window, then unmaps it for no_display.
    while (std::chrono::steady_clock::now() < deadline) {
        XEvent event;
        while (XCheckTypedWindowEvent(dpy, DefaultRootWindow(dpy),
                                      hidden ? UnmapNotify : MapNotify, &event)) {
            Window window = hidden ? event.xunmap.window : event.xmap.window;
            Atom type;
            int format;
            unsigned long count, left;
            unsigned char *data = nullptr;
            XGetWindowProperty(dpy, window, owner, 0, 1, False, XA_CARDINAL,
                               &type, &format, &count, &left, &data);
            bool ours = data && format == 32 && count == 1 && *reinterpret_cast<long *>(data) == pid;
            XFree(data);
            if (ours)
                return window;
        }
        usleep(10000);
    }
    return None;
}

static bool check_events(Display *dpy, Window window, int queue) {
    // Simulate Gamescope property notifications on our own window. Frame
    // messages make MangoApp read X replies even while the HUD is hidden.
    Atom prop = XInternAtom(dpy, "_MANGOAPP_TEST", False);
    mangoapp_msg_v1 frame = {};
    frame.hdr = {1, 1};
    frame.visible_frametime_ns = 16666667;
    frame.outputWidth = 1280;
    frame.outputHeight = 800;
    for (int batch = 0; batch < 16; ++batch) {
        for (unsigned long i = 0; i < 256; ++i)
            XChangeProperty(dpy, window, prop, XA_CARDINAL, 32, PropModeReplace,
                            reinterpret_cast<unsigned char *>(&i), 1);
        XSync(dpy, False);
        if (msgsnd(queue, &frame, sizeof(frame) - sizeof(long), IPC_NOWAIT) == -1) {
            perror("msgsnd");
            return false;
        }
    }

    // GLFW replies to _NET_WM_PING when it processes the queued events.
    Window root = DefaultRootWindow(dpy);
    XEvent ping = {};
    ping.xclient.type = ClientMessage;
    ping.xclient.window = window;
    ping.xclient.message_type = XInternAtom(dpy, "WM_PROTOCOLS", False);
    ping.xclient.format = 32;
    ping.xclient.data.l[0] = XInternAtom(dpy, "_NET_WM_PING", False);
    ping.xclient.data.l[1] = getpid();
    ping.xclient.data.l[2] = window;
    if (!XSendEvent(dpy, window, False, NoEventMask, &ping))
        return false;
    XFlush(dpy);

    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        XEvent reply;
        while (XCheckTypedWindowEvent(dpy, root, ClientMessage, &reply)) {
            if (reply.xclient.message_type == ping.xclient.message_type &&
                !memcmp(reply.xclient.data.l, ping.xclient.data.l, 3 * sizeof(long)))
                return true;
        }
        usleep(10000);
    }
    fprintf(stderr, "No _NET_WM_PING reply after property changes\n");
    return false;
}

int main(int argc, char **argv) {
    if (argc != 3 || (strcmp(argv[2], "hidden") && strcmp(argv[2], "visible"))) {
        fprintf(stderr, "Usage: %s /path/to/mangoapp hidden|visible\n", argv[0]);
        return 2;
    }
    const char *display = getenv("DISPLAY");
    if (!display || !*display) {
        fprintf(stderr, "Skipping MangoApp test without an X display\n");
        return 77;
    }
    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        fprintf(stderr, "Cannot open X display\n");
        return 1;
    }
    XSetErrorHandler(handle_error);
    XSelectInput(dpy, DefaultRootWindow(dpy), SubstructureNotifyMask);
    XSync(dpy, False);

    // MangoApp uses ftok("mangoapp", 65). Give each test its own queue.
    auto app = std::filesystem::absolute(argv[1]);
    auto dir = (std::filesystem::temp_directory_path() / "mangoapp-test-XXXXXX").string();
    if (!mkdtemp(dir.data())) {
        perror("mkdtemp");
        return 1;
    }
    auto marker = dir + "/mangoapp";
    if (mkdir(marker.c_str(), 0700)) {
        perror("mkdir");
        rmdir(dir.c_str());
        return 1;
    }
    key_t key = ftok(marker.c_str(), 65);
    int queue = key == -1 ? -1 : msgget(key, IPC_CREAT | IPC_EXCL | 0600);
    if (queue < 0) {
        perror("create message queue");
        std::filesystem::remove_all(dir);
        return 1;
    }

    bool hidden = !strcmp(argv[2], "hidden");
    pid_t pid = fork();
    if (pid == 0) {
        if (chdir(dir.c_str()))
            _exit(1);
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("MANGOAPP_MSG_TYPE");
        unsetenv("MANGOHUD_CONFIGFILE");
        setenv("XDG_SESSION_TYPE", "x11", 1);
        setenv("HOME", dir.c_str(), 1);
        setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
        setenv("MANGOHUD_CONFIG", hidden ? "no_display" : "fps_only", 1);
        execl(app.c_str(), app.c_str(), nullptr);
        perror("exec mangoapp");
        _exit(1);
    }

    bool ok = false;
    if (pid < 0) {
        perror("fork");
    } else {
        Window window = wait_for_overlay(dpy, pid, hidden);
        if (window)
            ok = check_events(dpy, window, queue);
        else
            fprintf(stderr, "MangoApp did not become %s\n", argv[2]);
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
    }
    msgctl(queue, IPC_RMID, nullptr);
    std::filesystem::remove_all(dir);
    XCloseDisplay(dpy);
    return ok && !x_error ? 0 : 1;
}
