/* An app whose compositor goes: it ends, whatever screen it is on, and a
 * SIGTERM stays the press of B it was.
 *
 * Linux only, with weston installed, and built for one of Leaf's devices:
 * cc -std=gnu11 -DPLATFORM_MLP1 -Iinclude tests/display-lost.c include/cjson/cJSON.c \
 *   -o /tmp/cat-display-lost $(pkg-config --cflags --libs sdl2 SDL2_ttf SDL2_image) \
 *   -lm -lpthread
 * CAT_FONTS_DIR=res /tmp/cat-display-lost
 *
 * Each app is a child process with a Weston of its own, headless, which the
 * test kills as a crash would. Its loop never ends by itself: B is only
 * counted, as on a screen where B goes back to the one before.
 */
#define _GNU_SOURCE
#define CAT_IMPLEMENTATION
#include "catastrophe.h"
#define CAT_WIDGETS_IMPLEMENTATION
#include "catastrophe_widgets.h"

#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

static char dir[] = "/tmp/cat-display-lost.XXXXXX";

static void nap(int ms) {
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static bool accepts(const char *path) {
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    bool up = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    close(fd);
    return up;
}

static pid_t start_weston(const char *name) {
    char option[128], path[100];
    snprintf(option, sizeof(option), "--socket=%s", name);
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int out = open("/dev/null", O_WRONLY);
        dup2(out, 1);
        dup2(out, 2);
        execlp("weston", "weston", "--backend=headless-backend.so", "--idle-time=0",
               "--width=960", "--height=720", option, (char *)NULL);
        _exit(127);
    }
    for (int i = 0; !accepts(path); i++) { /* a killed one leaves its file */
        assert(i < 100 && "weston didn't start");
        assert(waitpid(pid, NULL, WNOHANG) == 0);
        nap(50);
    }
    return pid;
}

/* The app: says 'r' once it is up, 'b' for each B. */
static void app(int say, bool busy) {
    cat_config cfg = { .window_title = "display-lost" };
    if (cat_init(&cfg) != CAT_OK) {
        fprintf(stderr, "cat_init: %s\n", cat_get_error());
        _exit(1);
    }
    assert(cat__g.display_known);
    bool told = false;
    for (;;) {
        cat_input_event ev;
        while (cat_poll_input(&ev)) {
            if (ev.pressed && ev.button == CAT_BTN_B) assert(write(say, "b", 1) == 1);
        }
        cat_clear_screen();
        if (!told) assert(write(say, "r", 1) == 1);
        told = true;
        if (busy) cat_request_frame();
        cat_present(); /* not busy: asleep in here until the minute is over */
    }
}

static pid_t start_app(const char *display, bool busy, int *from) {
    int say[2];
    assert(pipe(say) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(say[0]);
        setenv("WAYLAND_DISPLAY", display, 1);
        app(say[1], busy);
    }
    close(say[1]);
    *from = say[0];
    return pid;
}

static bool hears(int from, char want, int ms) {
    struct pollfd p = { from, POLLIN, 0 };
    char c = 0;
    return poll(&p, 1, ms) == 1 && read(from, &c, 1) == 1 && c == want;
}

/* How long the app needed to end, and its wait status. */
static long long ended(pid_t app, int *status, int ms) {
    long long from = now_ms();
    while (waitpid(app, status, WNOHANG) == 0) {
        if (now_ms() - from > ms) {
            kill(app, SIGKILL);
            waitpid(app, status, 0);
            return -1;
        }
        nap(5);
    }
    return now_ms() - from;
}

static void check(const char *what, bool busy, bool back) {
    pid_t weston = start_weston("first");
    int from, status = 0;
    pid_t pid = start_app("first", busy, &from);
    assert(hears(from, 'r', 10000));

    /* Asked to end, with its display there: B, and it runs on. */
    nap(300);
    assert(kill(pid, SIGTERM) == 0);
    if (busy) assert(hears(from, 'b', 1000)); /* asleep, it reads B at its next wake */
    nap(200);
    assert(waitpid(pid, &status, WNOHANG) == 0);

    assert(kill(weston, SIGKILL) == 0);
    assert(waitpid(weston, NULL, 0) == weston);
    if (back) weston = start_weston("first");
    long long took = ended(pid, &status, 3000);
    printf("%s: ended after %lld ms, status %d\n", what, took,
           WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    assert(took >= 0 && took < 1000);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == CAT_EXIT_DISPLAY_LOST);
    close(from);
    if (back) {
        kill(weston, SIGKILL);
        waitpid(weston, NULL, 0);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* or each child prints its copy again */
    assert(mkdtemp(dir));
    setenv("XDG_RUNTIME_DIR", dir, 1);
    setenv("SDL_VIDEODRIVER", "wayland", 1);
    setenv("SDL_JOYSTICK_DISABLE_UDEV", "1", 1);
    setenv("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR", "0", 1); /* a desktop's, and GTK exits by itself */
    check("drawing", true, false);
    check("asleep", false, false);
    check("asleep, and a new compositor at once", false, true);
    printf("display-lost: ok\n");
    return 0;
}
