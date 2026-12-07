/* cat_prepare_input()'s helper and the wake-set probe worker.
 *
 * Linux only, built for a device platform so the wake set is compiled in:
 * cc -std=gnu11 -DPLATFORM_MLP1 -Iinclude tests/input-helpers.c include/cjson/cJSON.c \
 *   -o /tmp/cat-input-helpers $(pkg-config --cflags --libs sdl2 SDL2_ttf SDL2_image) \
 *   -lm -lpthread
 * SDL_VIDEODRIVER=dummy SDL_JOYSTICK_DISABLE_UDEV=1 /tmp/cat-input-helpers
 *
 * The sweep runs over FIFOs in a temporary directory instead of
 * /dev/input: a reader with no writer is idle under poll() like an evdev
 * node, and connecting then closing a writer makes it report POLLHUP like a
 * disconnected device. A node counts as a gamepad when is_pad[n] says so.
 * Every close goes through test_close(), which records the thread and takes
 * 30 ms, as an evdev close() does on the MLP1.
 */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/resource.h>

static char test_dir_path[32];
static bool is_pad[16];
static pthread_t main_thread;
static atomic_int closes_on_main;
static atomic_int closes_off_main;
static atomic_int probes;
static atomic_int init_calls_on_main;
static atomic_int init_calls_off_main;
static int init_delay_ms;

static const char *test_dir(void) { return test_dir_path; }

static bool test_is_gamepad(int fd) {
    char link[64], target[128];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, target, sizeof(target) - 1);
    if (n <= 0) return false;
    target[n] = '\0';
    const char *node = strrchr(target, '/');
    int index = node ? atoi(node + 6) : -1; /* "/event" */
    atomic_fetch_add(&probes, 1);
    return index >= 0 && index < 16 && is_pad[index];
}

static void test_close(int fd) {
    if (pthread_equal(pthread_self(), main_thread)) atomic_fetch_add(&closes_on_main, 1);
    else atomic_fetch_add(&closes_off_main, 1);
    usleep(30 * 1000);
    close(fd);
}

static int test_init_subsystem(Uint32 flags) {
    if (pthread_equal(pthread_self(), main_thread)) atomic_fetch_add(&init_calls_on_main, 1);
    else atomic_fetch_add(&init_calls_off_main, 1);
    usleep((useconds_t)init_delay_ms * 1000);
    return (SDL_InitSubSystem)(flags);
}

#define CAT__WAKE_INPUT_DIR test_dir()
#define CAT__WAKE_FD_IS_GAMEPAD(fd) test_is_gamepad(fd)
#define CAT__WAKE_CLOSE(fd) test_close(fd)
#define SDL_InitSubSystem(flags) test_init_subsystem(flags)
#define CAT_IMPLEMENTATION
#include "catastrophe.h"
#undef SDL_InitSubSystem
#include <assert.h>

static void node_path(char *out, size_t size, int n) {
    snprintf(out, size, "%s/event%d", test_dir_path, n);
}

static void make_node(int n, bool pad) {
    char path[64];
    node_path(path, sizeof(path), n);
    is_pad[n] = pad;
    assert(mkfifo(path, 0600) == 0);
}

/* Replace node n with a new one (new inode), as a reconnect does. */
static void remake_node(int n, bool pad) {
    char path[64], tmp[64];
    node_path(path, sizeof(path), n);
    snprintf(tmp, sizeof(tmp), "%s/new", test_dir_path);
    assert(mkfifo(tmp, 0600) == 0);
    is_pad[n] = pad;
    assert(rename(tmp, path) == 0);
}

static unsigned sweeps_done(void) {
    pthread_mutex_lock(&cat__g.wake_probe.mu);
    unsigned n = cat__g.wake_probe.sweeps_done;
    pthread_mutex_unlock(&cat__g.wake_probe.mu);
    return n;
}

static bool pending_closes(void) {
    pthread_mutex_lock(&cat__g.wake_probe.mu);
    bool pending = cat__g.wake_probe.close_count > 0 || cat__g.wake_probe.sweep;
    pthread_mutex_unlock(&cat__g.wake_probe.mu);
    return pending;
}

/* Wait for the sweep after `before` and for every queued close. */
static void settle(unsigned before) {
    uint32_t start = SDL_GetTicks();
    while (sweeps_done() == before || pending_closes()) {
        assert(SDL_GetTicks() - start < 3000);
        SDL_Delay(5);
    }
    SDL_Delay(40); /* a close taken off the queue may still be running */
}

static bool have(int n) {
    char path[64];
    node_path(path, sizeof(path), n);
    return cat__wake_have(path);
}

static double thread_cpu_ms(void) {
    struct rusage ru;
    getrusage(RUSAGE_THREAD, &ru);
    return ru.ru_utime.tv_sec * 1000.0 + ru.ru_utime.tv_usec / 1000.0 +
           ru.ru_stime.tv_sec * 1000.0 + ru.ru_stime.tv_usec / 1000.0;
}

static void reset_state(void) {
    memset(&cat__g, 0, sizeof(cat__g));
    for (int i = 0; i < CAT__WAKE_MAX_FDS; i++) cat__g.wake_fds[i] = -1;
    for (int i = 0; i < CAT__MAX_PADS; i++) cat__g.pads[i].id = -1;
    cat__g.idle_wake_fd = -1;
}

static void test_prepare(void) {
    /* A slow SDL joystick init runs on the helper: the caller returns at
       once, cat_init's join waits for the rest, and the backend does not
       initialize the subsystem a second time. No SDL call on this thread
       until the join, as the contract says. */
    reset_state();
    init_delay_ms = 150;
    uint32_t t0 = cat__mono_ms();
    cat_prepare_input();
    assert(cat__mono_ms() - t0 < 50);
    usleep(50 * 1000); /* the app's own startup work */
    uint32_t waited = cat__input_prep_join();
    assert(waited >= 60 && waited < 400);
    assert(cat__g.input_prepared);
    assert(atomic_load(&init_calls_off_main) == 1);
    assert(atomic_load(&init_calls_on_main) == 0);
    assert(SDL_WasInit(SDL_INIT_JOYSTICK));
    cat__input_backend_init();
    assert(atomic_load(&init_calls_on_main) == 0);
    /* One reference: quitting it once takes the subsystem down. */
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
    assert(!SDL_WasInit(SDL_INIT_JOYSTICK));
    cat__wake_close_all();

    /* CAT_INPUT_PREPARE=0: no helper; the backend initializes inline. */
    reset_state();
    init_delay_ms = 0;
    setenv("CAT_INPUT_PREPARE", "0", 1);
    cat_prepare_input();
    assert(cat__input_prep_join() == 0);
    assert(!cat__g.input_prepared);
    assert(atomic_load(&init_calls_off_main) == 1);
    cat__input_backend_init();
    assert(atomic_load(&init_calls_on_main) == 1);
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
    cat__wake_close_all();
    unsetenv("CAT_INPUT_PREPARE");
}

static void test_wake_worker(void) {
    reset_state();
    atomic_store(&closes_on_main, 0);
    atomic_store(&closes_off_main, 0);
    atomic_store(&probes, 0);

    /* The MLP1's shape: four non-gamepad nodes, the raw pad, and the virtual
       pad named in the environment. */
    for (int n = 0; n < 4; n++) make_node(n, false);
    make_node(4, true);
    make_node(5, true);
    char named[64];
    node_path(named, sizeof(named), 5);
    setenv("CAT_INPUT_WAKE_EVENT", named, 1);

    /* Init returns without waiting on the four 30 ms closes; the named pad
       is in the set at once. */
    uint32_t t0 = SDL_GetTicks();
    cat__wake_init();
    assert(SDL_GetTicks() - t0 < 30);
    assert(cat__g.wake_probe.running);
    assert(cat__g.wake_fd_count == 1 && have(5));
    settle(0);
    assert(atomic_load(&closes_on_main) == 0);
    assert(atomic_load(&closes_off_main) == 4);
    assert(atomic_load(&probes) == 5);
    cat__wake_adopt();
    assert(cat__g.wake_fd_count == 2 && have(4));

    /* A rescan skips the rejected nodes without opening them. */
    unsigned before = sweeps_done();
    cat__wake_rescan();
    settle(before);
    assert(atomic_load(&probes) == 5);
    assert(atomic_load(&closes_off_main) == 4);

    /* A re-created node is probed again: once still not a gamepad, once a
       gamepad that is adopted. */
    remake_node(1, false);
    remake_node(2, true);
    before = sweeps_done();
    cat__wake_rescan();
    settle(before);
    assert(atomic_load(&probes) == 7);
    assert(atomic_load(&closes_off_main) == 5);
    cat__wake_adopt();
    assert(cat__g.wake_fd_count == 3 && have(2));

    /* A node that vanished is let go of, closed off the render thread. */
    char path[64];
    node_path(path, sizeof(path), 2);
    assert(unlink(path) == 0);
    before = sweeps_done();
    t0 = SDL_GetTicks();
    cat__wake_rescan();
    assert(SDL_GetTicks() - t0 < 30);
    assert(cat__g.wake_fd_count == 2 && !have(2));
    settle(before);
    assert(atomic_load(&closes_off_main) == 6);
    assert(atomic_load(&closes_on_main) == 0);

    /* A gamepad that appears while cat_present() sleeps: the worker's
       notify wakes the poll, it is adopted, and the sleep goes on. */
    SDL_Surface *surface = SDL_CreateRGBSurface(0, 16, 16, 32, 0, 0, 0, 0);
    assert(surface);
    cat__g.renderer = SDL_CreateSoftwareRenderer(surface);
    assert(cat__g.renderer);
    make_node(6, true);
    cat__g.wake_rescan_ms = SDL_GetTicks(); /* periodic sweep due */
    cat__g.next_redraw_ms = 0;
    cat_request_frame_in(400);
    t0 = SDL_GetTicks();
    cat_present();
    uint32_t slept = SDL_GetTicks() - t0;
    assert(slept >= 350 && slept < 700);
    assert(cat__g.wake_fd_count == 3 && have(6));

    /* A device that goes away mid-sleep reports POLLHUP: it is dropped at
       once instead of spinning poll() for the rest of the sleep. */
    node_path(path, sizeof(path), 6);
    int writer = open(path, O_WRONLY | O_NONBLOCK);
    assert(writer >= 0);
    close(writer); /* the reader now reports POLLHUP */
    assert(unlink(path) == 0);
    cat__g.wake_rescan_ms = SDL_GetTicks() + 60000;
    cat__g.next_redraw_ms = 0;
    cat_request_frame_in(300);
    double cpu0 = thread_cpu_ms();
    t0 = SDL_GetTicks();
    cat_present();
    slept = SDL_GetTicks() - t0;
    double cpu = thread_cpu_ms() - cpu0;
    assert(slept >= 250 && slept < 600);
    assert(cpu < 60.0);
    assert(cat__g.wake_fd_count == 2 && !have(6));

    /* Stopping joins the worker; everything is closed. */
    cat__wake_close_all();
    assert(!cat__g.wake_probe.running);
    assert(cat__g.wake_fd_count == 0);
    assert(atomic_load(&closes_on_main) == 2); /* the two fds still held */
    SDL_DestroyRenderer(cat__g.renderer);
    SDL_FreeSurface(surface);
    unsetenv("CAT_INPUT_WAKE_EVENT");
}

int main(void) {
    main_thread = pthread_self();
    snprintf(test_dir_path, sizeof(test_dir_path), "/tmp/catw.XXXXXX");
    assert(mkdtemp(test_dir_path));
    test_prepare();
    assert(SDL_Init(SDL_INIT_TIMER) == 0);
    test_wake_worker();
    SDL_Quit();
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", test_dir_path);
    assert(system(cmd) == 0);
    puts("input helpers: prepare on a helper, wake sweep and closes off the render thread passed");
    return 0;
}
