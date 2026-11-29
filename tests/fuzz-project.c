/* libFuzzer target (make FUZZ=1 fuzz): a project file as untrusted input, through the loader's plugin
 * lines (plugin, plugstate: base64, a line at a time) and on into tinydaw's state streams: any plugin it
 * names that's one of the test plugins is opened with the state the file gave it (CLAP's clap_istream,
 * VST3's IBStream), as opening a song would. Seeds: tests/fuzz-seeds/. */
#include "daw.h"
#include "plugin.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char path[256];

typedef struct _TTF_Font TTF_Font;
TTF_Font *open_font(int size);
TTF_Font *open_font(int size) { (void)size; return NULL; }   /* (main.c's, left out: the fuzzer draws nothing) */

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", (*argv)[0]);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    char *real = realpath(dir, NULL);           /* the two good test plugins, in a folder of their own (build/ */
    char only[300], link[400], target[1300];    /* also has the ones that crash and hang while scanned) */
    snprintf(only, sizeof only, "/dev/shm/tinydaw-fuzz-plugins-%d", (int)getpid());
    mkdir(only, 0700);
    const char *names[] = {"tinydaw-test.clap", "tinydaw-test.vst3"};
    for (int i = 0; i < 2; i++) {
        snprintf(target, sizeof target, "%s/../build/%s", real ? real : dir, names[i]);
        snprintf(link, sizeof link, "%s/%s", only, names[i]);
        if (symlink(target, link) != 0) perror(link);
    }
    free(real);
    plug_audio_enter();                         /* (the main thread holds every role here, alone) */
    plug_scan(only);
    fprintf(stderr, "fuzz: %d test plugins\n", plug_count());
    snprintf(path, sizeof path, "/dev/shm/tinydaw-fuzz-%d.tdaw", (int)getpid());
    return 0;
}

int LLVMFuzzerTestOneInput(const unsigned char *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(data, 1, size, f);
    fclose(f);
    static Project p;
    char msg[1200];
    if (project_load(&p, path, msg, sizeof msg) == 0) {
        for (int i = 0; i < p.nplugs; i++) {
            if (strncmp(p.plugs[i].id, "org.tinydaw.test", 16) && strncmp(p.plugs[i].id, "vst3:7D1A2B3C", 13)) continue;
            char err[200];
            PlugInst *pi = plug_open(p.plugs[i].id, 48000, p.plugs[i].state, p.plugs[i].nstate, 1, err, sizeof err);
            if (pi) {
                size_t n = 0;
                free(plug_save(pi, &n, NULL));  /* and back out, as saving would */
                plug_close(pi);
            }
        }
        project_free(&p);
    }
    return 0;
}
