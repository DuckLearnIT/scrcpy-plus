#include "smart_input.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "adb/adb.h"
#include "util/log.h"
#include "util/process.h"
#include "util/thread.h"
#include "util/tick.h"

// ---- key mapping --------------------------------------------------------

static _Atomic int current_profile = SC_PROFILE_DEFAULT;

enum sc_app_profile
sc_smart_input_profile(void) {
    return atomic_load_explicit(&current_profile, memory_order_relaxed);
}

#define NO_MODS(m) (!((m) & (SC_MOD_LCTRL | SC_MOD_RCTRL | SC_MOD_LALT | SC_MOD_RALT | SC_MOD_LSHIFT | SC_MOD_RSHIFT | SC_MOD_LGUI | SC_MOD_RGUI)))

bool
sc_smart_input_map_key(struct sc_key_event *evt) {
    switch (sc_smart_input_profile()) {
        case SC_PROFILE_VIDEO:
            // Space toggles play/pause (TikTok, YouTube, ...)
            if (evt->keycode == SC_KEYCODE_SPACE && NO_MODS(evt->mods_state)) {
                evt->keycode = SC_KEYCODE_MEDIA_PLAY_PAUSE;
                return true;
            }
            break;
        default:
            break;
    }
    return false;
}

// ---- foreground app poller ---------------------------------------------

static struct {
    sc_thread thread;
    sc_mutex mutex;
    sc_cond cond;
    bool stopped;
    bool running;
    char *serial;
} sp;

static bool
poll_package(char *pkg, size_t size) {
    const char *const argv[] = {
        sc_adb_get_executable(), "-s", sp.serial, "shell",
        "dumpsys window | grep mCurrentFocus", NULL,
    };
    sc_pipe pout;
    sc_pid pid;
    if (sc_process_execute_p(argv, &pid, SC_PROCESS_NO_STDERR, NULL, &pout,
                             NULL) != SC_PROCESS_SUCCESS) {
        return false;
    }
    char buf[512];
    ssize_t r = sc_pipe_read_all(pout, buf, sizeof(buf) - 1);
    sc_pipe_close(pout);
    sc_process_wait(pid, true);
    if (r <= 0) {
        return false;
    }
    buf[r] = '\0';
    return sc_smart_parse_package(buf, pkg, size);
}

static int
run_poller(void *data) {
    (void) data;
    sc_mutex_lock(&sp.mutex);
    while (!sp.stopped) {
        sc_mutex_unlock(&sp.mutex);
        char pkg[128];
        if (poll_package(pkg, sizeof(pkg))) {
            enum sc_app_profile p = sc_smart_profile_for_package(pkg);
            int old = atomic_exchange(&current_profile, p);
            if (old != (int) p) {
                LOGD("Smart input: %s -> profile %d", pkg, (int) p);
            }
        }
        sc_mutex_lock(&sp.mutex);
        if (!sp.stopped) {
            sc_tick deadline = sc_tick_now() + SC_TICK_FROM_SEC(1);
            sc_cond_timedwait(&sp.cond, &sp.mutex, deadline);
        }
    }
    sc_mutex_unlock(&sp.mutex);
    return 0;
}

bool
sc_smart_input_start(const char *serial) {
    memset(&sp, 0, sizeof(sp));
    sp.serial = strdup(serial);
    if (!sp.serial || !sc_mutex_init(&sp.mutex)) {
        return false;
    }
    if (!sc_cond_init(&sp.cond)) {
        sc_mutex_destroy(&sp.mutex);
        return false;
    }
    if (!sc_thread_create(&sp.thread, run_poller, "scrcpy-smart", NULL)) {
        sc_cond_destroy(&sp.cond);
        sc_mutex_destroy(&sp.mutex);
        return false;
    }
    sp.running = true;
    return true;
}

void
sc_smart_input_stop(void) {
    if (!sp.running) {
        return;
    }
    sc_mutex_lock(&sp.mutex);
    sp.stopped = true;
    sc_cond_signal(&sp.cond);
    sc_mutex_unlock(&sp.mutex);
    sc_thread_join(&sp.thread, NULL);
    sc_cond_destroy(&sp.cond);
    sc_mutex_destroy(&sp.mutex);
    free(sp.serial);
    sp.running = false;
}
