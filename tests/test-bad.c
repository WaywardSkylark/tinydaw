/* Plugins that misbehave while being scanned, for the self-test: built twice, as build/tinydaw-crash.clap
 * (crashes when its entry is initialised) and build/tinydaw-hang.clap (never returns from it). Scanning
 * must leave them out without taking tinydaw down. */
#include <clap/clap.h>
#include <signal.h>
#include <stddef.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static bool e_init(const char *path)
{
    (void)path;
#ifdef HANG
    for (;;) {
#ifdef _WIN32
        Sleep(1000);
#else
        sleep(1);
#endif
    }
#else
    volatile int *nowhere = NULL;
    *nowhere = 1;                       /* a crash */
#endif
    return true;
}
static void e_deinit(void) {}
static const void *e_factory(const char *id) { (void)id; return NULL; }

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, e_init, e_deinit, e_factory};
