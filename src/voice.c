/* SPDX-License-Identifier: MIT */
/* tinydaw: the Singer. Words sung on notes.
 *
 * Each syllable is spoken by eSpeak NG, a free speech synthesizer that tinydaw runs as a separate
 * program (so it's never built into tinydaw). The speech is analysed into the loudness of 28 bands
 * over time, plus how hissy (unvoiced) each moment is. That is then played back through the same
 * bands on a new sound: a buzz at the note's pitch for the voiced parts and noise for the "s" and
 * "t" sounds. This is a vocoder: the words come out in tune, held as long as the note, with the
 * character of the buzz (robot, talkbox, choir or whisper).
 *
 * Syllables are stretched at their vowel, so consonants stay crisp when a note is held. Speech is
 * cached per syllable, so changing the tune or the voice doesn't run eSpeak again. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "daw.h"
#include "compat.h"
#include "world_bridge.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#define PI 3.14159265358979323846

/* Prototype switches, one bit each.  Off by default, so existing songs render as before.
 * A: the vowel lands on the beat.  B: word stress from eSpeak -x.  D: legato within a word.
 * E: a lyric rhythm on the 16th grid.  S: phrase expression/singer's formant.  W: whole-line
 * speech, still sung note by note.  X: Clear only, the whole phrase through one WORLD analysis and
 * resynthesis (formants preserved; consonants keep their unvoiced mask; falls back to PSOLA).
 * C (whole words) is deliberately not implemented: eSpeak -x prints phonemes with no syllable or
 * word-fragment boundary, so a whole word's audio cannot be cut across its hyphen/space fragments
 * without guessing.  Listening to it would be a different feature, not a safe one. */
int vocal_proto;
int vocal_feel;
int vocal_natural_min_frames;

const char *const VOCAL_STYLES[VS_STYLES] = {"Robot", "Talkbox", "Choir", "Whisper", "Clear", "Natural"};
const ClearSinger CLEAR_SINGERS[] = {
    {"Aria", "high, bright and clear", "f5", 1},
    {"Lumi", "high, soft and sweet", "Annie", 1},
    {"Kai", "low, warm and smooth", "klatt4", 0},
    {"Ren", "low, steady and plain", "m3", 0},
};
const int NCLEAR_SINGERS = (int)(sizeof CLEAR_SINGERS / sizeof CLEAR_SINGERS[0]);
const char *const VOCAL_LANGS[][2] = {
    {"English (US)", "en-us"}, {"English (UK)", "en-gb"}, {"Spanish", "es"}, {"French", "fr"},
    {"German", "de"}, {"Italian", "it"}, {"Portuguese", "pt-br"}, {"Dutch", "nl"}, {"Japanese", "ja"},
    {"Hindi", "hi"}, {"Swahili", "sw"}, {"Indonesian", "id"},
};
const int NVOCAL_LANGS = (int)(sizeof VOCAL_LANGS / sizeof VOCAL_LANGS[0]);

/* ---------------------------------------------------------------- finding and running eSpeak NG */

/* Natural can speak through Piper instead, when the user has pointed tinydaw at a Piper program and
 * a voice .onnx.  Both settings are kept in settings.conf, empty by default; nothing is bundled. */
char piper_program[900], piper_voice[900];
static unsigned piper_fail_tag;             /* the paths whose Piper run failed */
static char piper_fail_msg[300];
static unsigned piper_note_tag;             /* the fallback note for the current render */
static char piper_note_msg[300];

static unsigned piper_cfg_tag(void)
{
    unsigned h = 2166136261u;
    const char *s[2] = {piper_program, piper_voice};
    for (int k = 0; k < 2; k++)
        for (const unsigned char *p = (const unsigned char *)s[k]; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

const char *piper_last_note(void)
{
    return piper_note_tag && piper_note_tag == piper_cfg_tag() ? piper_note_msg : "";
}

static void piper_note_clear(void)
{
    piper_note_tag = 0;
    piper_note_msg[0] = 0;
}

static void piper_note_set(unsigned tag, const char *why)
{
    piper_note_tag = tag;
    snprintf(piper_note_msg, sizeof piper_note_msg, "%s", why);
}

/* Before a Natural line: say why eSpeak will be used, if the settings aren't usable. */
static void piper_prepare_note(void)
{
    piper_note_clear();
    if (!piper_program[0] || !piper_voice[0]) return;
    unsigned tag = piper_cfg_tag();
    char why[300];
    int st = piper_status(why, sizeof why);
    if (st < 0) piper_note_set(tag, why);
    else if (piper_fail_tag == tag) piper_note_set(tag, piper_fail_msg);
}

#ifdef _WIN32
static wchar_t espeak_exe[1024];

static int try_exe(const wchar_t *path)
{
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return 0;
    wcsncpy(espeak_exe, path, 1023);
    return 1;
}

static int find_espeak(void)
{
    if (espeak_exe[0]) return 1;
    wchar_t buf[1024];
    const wchar_t *env = _wgetenv(L"TINYDAW_ESPEAK");
    if (env && try_exe(env)) return 1;
    DWORD n = GetModuleFileNameW(NULL, buf, 1000);   /* next to tinydaw.exe */
    if (n > 0 && n < 1000) {
        wchar_t *slash = wcsrchr(buf, L'\\');
        if (slash) {
            wcscpy(slash + 1, L"espeak-ng\\bin\\espeak-ng.exe");   /* the copy that comes with tinydaw */
            if (try_exe(buf)) return 1;
            wcscpy(slash + 1, L"espeak-ng\\espeak-ng.exe");
            if (try_exe(buf)) return 1;
        }
    }
    if (SearchPathW(NULL, L"espeak-ng.exe", NULL, 1024, buf, NULL) && try_exe(buf)) return 1;
    const wchar_t *dirs[] = {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432"};
    for (int i = 0; i < 3; i++) {
        const wchar_t *pf = _wgetenv(dirs[i]);
        if (!pf) continue;
        _snwprintf(buf, 1024, L"%ls\\eSpeak NG\\espeak-ng.exe", pf);
        if (try_exe(buf)) return 1;
    }
    return 0;
}

int speech_available(char *where, size_t n)
{
    int ok = find_espeak();
    if (where && n) {
        where[0] = 0;
        if (ok) WideCharToMultiByte(CP_UTF8, 0, espeak_exe, -1, where, (int)n, NULL, NULL);
    }
    return ok;
}

static int piper_u8w(const char *s, wchar_t *w, size_t n)
{
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, w, (int)n) > 0;
}

static int piper_program_ok(const char *path)
{
    wchar_t w[1024];
    if (!piper_u8w(path, w, 1024)) return 0;
    if (GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) return 1;
    wchar_t found[1024];
    return SearchPathW(NULL, w, NULL, 1024, found, NULL) != 0;
}

static int piper_voice_ok(const char *path)
{
    wchar_t w[1200];
    if (!piper_u8w(path, w, 1200)) return 0;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fd;
    return GetFileAttributesExW(w, GetFileExInfoStandard, &fd) && fd.nFileSizeHigh == 0 && fd.nFileSizeLow > 0;
}

int piper_status(char *why, size_t n)
{
    if (!piper_program[0] && !piper_voice[0]) {
        if (why && n) why[0] = 0;
        return 0;
    }
    if (!piper_program[0]) {
        if (why && n) snprintf(why, n, "Piper needs its program path too");
        return -1;
    }
    if (!piper_voice[0]) {
        if (why && n) snprintf(why, n, "Piper needs a voice .onnx path too");
        return -1;
    }
    if (!piper_program_ok(piper_program)) {
        if (why && n) snprintf(why, n, "Piper program not found: %.240s", piper_program);
        return -1;
    }
    if (!piper_voice_ok(piper_voice)) {
        if (why && n) snprintf(why, n, "Piper voice not found: %.240s", piper_voice);
        return -1;
    }
    if (why && n) snprintf(why, n, "%.260s", piper_program);
    return 1;
}

static FILE *open_u8(const wchar_t *path, const wchar_t *mode) { return _wfopen(path, mode); }

/* echo TEXT | piper -m VOICE.onnx -f OUT.wav, with the text fed from a file and no shell. */
static int run_piper(const wchar_t *txt, const wchar_t *wav, char *err, size_t errlen)
{
    wchar_t wp[1024], wv[1200], cmd[3400];
    if (!piper_u8w(piper_program, wp, 1024) || !piper_u8w(piper_voice, wv, 1200)) {
        snprintf(err, errlen, "Piper's paths aren't valid text");
        return -1;
    }
    _snwprintf(cmd, 3400, L"\"%ls\" -m \"%ls\" -f \"%ls\"", wp, wv, wav);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE in = CreateFileW(txt, GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    if (in == INVALID_HANDLE_VALUE || nul == INVALID_HANDLE_VALUE) {
        if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        snprintf(err, errlen, "Piper couldn't read its input or output");
        return -1;
    }
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = si.hStdError = nul;
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(in);
    CloseHandle(nul);
    if (!ok) {
        snprintf(err, errlen, "Piper couldn't start (error %lu)", (unsigned long)GetLastError());
        return -1;
    }
    DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    if (wait == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (wait == WAIT_TIMEOUT) {
        snprintf(err, errlen, "Piper timed out");
        return -1;
    }
    if (code != 0) {
        snprintf(err, errlen, "Piper exited with code %lu", (unsigned long)code);
        return -1;
    }
    return 0;
}

/* Runs eSpeak NG on a text file into a WAV file, without a console window flashing up. */
static int run_espeak(const char *voice, int speed, int pitch, int flat, int plain, const wchar_t *txt, const wchar_t *wav)
{
    wchar_t cmd[3300], v[64], pt[32] = L"";
    MultiByteToWideChar(CP_UTF8, 0, voice, -1, v, 64);
    if (pitch >= 0) _snwprintf(pt, 32, L" -p %d", pitch);   /* one steady pitch */
    wchar_t fl[16] = L"";
    if (flat) wcscpy(fl, L" -P 0");
    _snwprintf(cmd, 3300, L"\"%ls\" -v %ls -s %d%ls%ls%s -b 1 -w \"%ls\" -f \"%ls\"", espeak_exe, v, speed, pt, fl,
               plain ? L"" : L" -z -D", wav, txt);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(espeak_exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code == 0 ? 0 : -1;
}
#else
static char espeak_exe[1200];

static int try_exe(const char *path)
{
    if (access(path, X_OK) != 0) return 0;
    snprintf(espeak_exe, sizeof espeak_exe, "%s", path);
    return 1;
}

static int find_espeak(void)
{
    if (espeak_exe[0] && access(espeak_exe, X_OK) == 0) return 1;
    const char *env = getenv("TINYDAW_ESPEAK");
    if (env && try_exe(env)) return 1;
    const char *path = getenv("PATH");
    char buf[1200];
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    const char *names[] = {"espeak-ng", "espeak"};
    for (int k = 0; k < 2; k++) {
        for (const char *p = path; *p;) {
            size_t n = strcspn(p, ":");
            snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, names[k]);
            if (try_exe(buf)) return 1;
            p += n + (p[n] == ':');
        }
    }
    return 0;
}

int speech_available(char *where, size_t n)
{
    int ok = find_espeak();
    if (where && n) snprintf(where, n, "%s", ok ? espeak_exe : "");
    return ok;
}

static int piper_program_ok(const char *path)
{
    if (strchr(path, '/')) return access(path, X_OK) == 0;
    const char *env = getenv("PATH");
    char buf[1200];
    if (!env) env = "/usr/local/bin:/usr/bin:/bin";
    for (const char *p = env; *p;) {
        size_t n = strcspn(p, ":");
        snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, path);
        if (access(buf, X_OK) == 0) return 1;
        p += n + (p[n] == ':');
    }
    return 0;
}

static int piper_voice_ok(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

int piper_status(char *why, size_t n)
{
    if (!piper_program[0] && !piper_voice[0]) {
        if (why && n) why[0] = 0;
        return 0;
    }
    if (!piper_program[0]) {
        if (why && n) snprintf(why, n, "Piper needs its program path too");
        return -1;
    }
    if (!piper_voice[0]) {
        if (why && n) snprintf(why, n, "Piper needs a voice .onnx path too");
        return -1;
    }
    if (!piper_program_ok(piper_program)) {
        if (why && n) snprintf(why, n, "Piper program not found: %.240s", piper_program);
        return -1;
    }
    if (!piper_voice_ok(piper_voice)) {
        if (why && n) snprintf(why, n, "Piper voice not found: %.240s", piper_voice);
        return -1;
    }
    if (why && n) snprintf(why, n, "%.260s", piper_program);
    return 1;
}

static FILE *open_u8(const char *path, const char *mode) { return fopen(path, mode); }

/* echo TEXT | piper -m VOICE.onnx -f OUT.wav, with the text fed from a file and no shell. */
static int run_piper(const char *txt, const char *wav, char *err, size_t errlen)
{
    char *argv[8];
    int k = 0;
    argv[k++] = piper_program; argv[k++] = "-m"; argv[k++] = piper_voice;
    argv[k++] = "-f"; argv[k++] = (char *)wav; argv[k] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, txt, O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int rc = posix_spawnp(&pid, piper_program, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        snprintf(err, errlen, "Piper couldn't start (%s)", strerror(rc));
        return -1;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        snprintf(err, errlen, "Piper couldn't be waited for");
        return -1;
    }
    if (!WIFEXITED(status)) {
        snprintf(err, errlen, "Piper stopped before it finished");
        return -1;
    }
    if (WEXITSTATUS(status) != 0) {
        snprintf(err, errlen, "Piper exited with code %d", WEXITSTATUS(status));
        return -1;
    }
    return 0;
}

static int run_espeak(const char *voice, int speed, int pitch, int flat, int plain, const char *txt, const char *wav)
{
    char sp[16], pt[16];
    snprintf(sp, sizeof sp, "%d", speed);
    snprintf(pt, sizeof pt, "%d", pitch);
    char *argv[20];
    int k = 0;
    argv[k++] = espeak_exe; argv[k++] = "-v"; argv[k++] = (char *)voice;
    argv[k++] = "-s"; argv[k++] = sp;
    if (!plain) { argv[k++] = "-z"; argv[k++] = "-D"; }
    argv[k++] = "-b"; argv[k++] = "1";
    argv[k++] = "-w"; argv[k++] = (char *)wav; argv[k++] = "-f"; argv[k++] = (char *)txt;
    if (pitch >= 0) { argv[k++] = "-p"; argv[k++] = pt; }   /* one steady pitch */
    if (flat) { argv[k++] = "-P"; argv[k++] = "0"; }
    argv[k] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, espeak_exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}
#endif

/* Reads the 16-bit PCM WAV eSpeak writes: mono samples as floats, and the rate. */
static float *read_wav(FILE *f, int *rate, long *n)
{
    unsigned char h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return NULL;
    int channels = 1, bits = 16;
    *rate = 22050;
    for (;;) {
        unsigned char c[8];
        if (fread(c, 1, 8, f) != 8) return NULL;
        uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
        if (!memcmp(c, "fmt ", 4)) {
            unsigned char fm[16];
            if (len < 16 || fread(fm, 1, 16, f) != 16) return NULL;
            channels = fm[2] | fm[3] << 8;
            *rate = (int)(fm[4] | fm[5] << 8 | fm[6] << 16 | (uint32_t)fm[7] << 24);
            bits = fm[14] | fm[15] << 8;
            if (len > 16) fseek(f, (long)(len - 16 + (len & 1)), SEEK_CUR);
        } else if (!memcmp(c, "data", 4)) {
            if (bits != 16 || channels < 1 || *rate < 4000) return NULL;
            if (len == 0 || len == 0xFFFFFFFFu) {     /* written to the end */
                long here = ftell(f);
                fseek(f, 0, SEEK_END);
                len = (uint32_t)(ftell(f) - here);
                fseek(f, here, SEEK_SET);
            }
            long frames = (long)(len / 2 / (uint32_t)channels);
            float *out = malloc((size_t)(frames > 0 ? frames : 1) * sizeof(float));
            int16_t *raw = malloc((size_t)(frames > 0 ? frames : 1) * (size_t)channels * 2);
            if (!out || !raw) {
                free(out);
                free(raw);
                return NULL;
            }
            frames = (long)fread(raw, (size_t)channels * 2, (size_t)frames, f);
            for (long i = 0; i < frames; i++) {
                const unsigned char *b = (const unsigned char *)&raw[i * channels];
                out[i] = (int16_t)(b[0] | b[1] << 8) / 32768.0f;   /* WAV is little-endian */
            }
            free(raw);
            *n = frames;
            return out;
        } else {
            fseek(f, (long)(len + (len & 1)), SEEK_CUR);
        }
    }
}

/* One piece of text spoken, as mono floats at *rate. Cached, since the same syllables come back
 * again and again while a line is being tried out. */
typedef struct {
    char text[48], voice[24];
    int pitch, speed, flat, plain;
    int piper;                               /* this cache entry came from a Piper-capable request */
    unsigned piper_tag;                      /* ... with these two paths */
    double trim;
    float *data;
    long n;
    int rate;
    unsigned used;
} Spoken;
static Spoken cache[160];
static unsigned cache_clock;

static const Spoken *speak_at(const char *text, const char *voice, int pitch, int speed, double trim, int flat, int plain,
                              int use_piper, char *err, size_t errlen)
{
    unsigned tag = piper_cfg_tag();
    for (int i = 0; i < 160; i++)
        if (cache[i].data && !strcmp(cache[i].text, text) && !strcmp(cache[i].voice, voice) &&
            cache[i].pitch == pitch && cache[i].speed == speed && cache[i].trim == trim && cache[i].flat == flat &&
            cache[i].plain == plain && cache[i].piper == use_piper && (!use_piper || cache[i].piper_tag == tag)) {
            cache[i].used = ++cache_clock;
            return &cache[i];
        }
    static unsigned serial;
    serial++;
#ifdef _WIN32
    wchar_t dir[600], txt[700], wav[700];
    if (!GetTempPathW(600, dir)) wcscpy(dir, L".\\");
    _snwprintf(txt, 700, L"%lstinydaw-say-%lu-%u.txt", dir, (unsigned long)GetCurrentProcessId(), serial);
    _snwprintf(wav, 700, L"%lstinydaw-say-%lu-%u.wav", dir, (unsigned long)GetCurrentProcessId(), serial);
    FILE *t = open_u8(txt, L"wb");
#else
    const char *dir = getenv("TMPDIR");
    char txt[700], wav[700];
    if (!dir || !dir[0]) dir = "/tmp";
    snprintf(txt, sizeof txt, "%s/tinydaw-say-%d-%u.txt", dir, (int)getpid(), serial);
    snprintf(wav, sizeof wav, "%s/tinydaw-say-%d-%u.wav", dir, (int)getpid(), serial);
    FILE *t = open_u8(txt, "wb");
#endif
    if (!t) {
        snprintf(err, errlen, "can't write a temporary file");
        return NULL;
    }
    fputs(text, t);
    fclose(t);
    int rc = -1, piped = 0;
    if (use_piper && piper_program[0] && piper_voice[0]) {
        char why[300] = "";
        int st = piper_status(why, sizeof why);
        if (st == 1 && piper_fail_tag != tag) {
            if (run_piper(txt, wav, why, sizeof why) == 0) piped = 1;
            else {
                piper_fail_tag = tag;
                snprintf(piper_fail_msg, sizeof piper_fail_msg, "Piper didn't run: %s; using eSpeak NG", why);
            }
        }
    }
    if (!piped && !find_espeak()) {
        snprintf(err, errlen, "%s", use_piper && piper_program[0] && piper_voice[0]
                                     ? "Piper didn't run and eSpeak NG isn't installed"
                                     : "singing needs eSpeak NG, which isn't installed");
#ifdef _WIN32
        _wremove(txt);
        _wremove(wav);
#else
        remove(txt);
        remove(wav);
#endif
        return NULL;
    }
    if (!piped) rc = run_espeak(voice, speed, pitch, flat, plain, txt, wav);
    else rc = 0;
    float *data = NULL;
    long n = 0;
    int rate = 22050;
    if (rc == 0) {
#ifdef _WIN32
        FILE *w = open_u8(wav, L"rb");
#else
        FILE *w = open_u8(wav, "rb");
#endif
        if (w) {
            data = read_wav(w, &rate, &n);
            fclose(w);
        }
    }
    if (piped && (!data || n < 64)) {           /* a Piper that exits 0 but writes nothing usable */
        free(data);
        data = NULL;
        n = 0;
        rate = 22050;
        piper_fail_tag = tag;
        snprintf(piper_fail_msg, sizeof piper_fail_msg, "Piper didn't write a usable WAV; using eSpeak NG");
        if (!find_espeak()) {
            snprintf(err, errlen, "Piper didn't write a WAV and eSpeak NG isn't installed");
#ifdef _WIN32
            _wremove(txt);
            _wremove(wav);
#else
            remove(txt);
            remove(wav);
#endif
            return NULL;
        }
        if (run_espeak(voice, speed, pitch, flat, plain, txt, wav) == 0) {
#ifdef _WIN32
            FILE *w2 = open_u8(wav, L"rb");
#else
            FILE *w2 = open_u8(wav, "rb");
#endif
            if (w2) {
                data = read_wav(w2, &rate, &n);
                fclose(w2);
            }
        }
    }
#ifdef _WIN32
    _wremove(txt);
    _wremove(wav);
#else
    remove(txt);
    remove(wav);
#endif
    if (!data || n < 64) {
        free(data);
        snprintf(err, errlen, "eSpeak NG couldn't say \"%s\"", text);
        return NULL;
    }
    float pk = 0;                                /* trim the silence around it */
    for (long i = 0; i < n; i++) pk = fmaxf(pk, fabsf(data[i]));
    long a = 0, b = n;
    if (trim > 0) {
        while (a < n && fabsf(data[a]) < pk * trim) a++;
        while (b > a && fabsf(data[b - 1]) < pk * trim) b--;
    }
    if (b - a < 64) {
        a = 0;
        b = n;
    }
    memmove(data, data + a, (size_t)(b - a) * sizeof(float));
    n = b - a;
    int slot = 0;                                /* the least recently used slot */
    for (int i = 1; i < 160; i++)
        if (cache[i].used < cache[slot].used) slot = i;
    free(cache[slot].data);
    Spoken *s = &cache[slot];
    snprintf(s->text, sizeof s->text, "%.47s", text);
    snprintf(s->voice, sizeof s->voice, "%.23s", voice);
    s->pitch = pitch;
    s->speed = speed;
    s->trim = trim;
    s->flat = flat;
    s->plain = plain;
    s->piper = use_piper;
    s->piper_tag = use_piper ? tag : 0;
    s->data = data;
    s->n = n;
    s->rate = rate;
    s->used = ++cache_clock;
    return s;
}

static const Spoken *speak(const char *text, const char *voice, int pitch, char *err, size_t errlen)
{
    return speak_at(text, voice, pitch, 150, 0.02, 1, 0, 0, err, errlen);
}

/* Natural asks for the user's Piper when it is set; every other style keeps eSpeak. */
static const Spoken *speak_piper(const char *text, const char *voice, int pitch, char *err, size_t errlen)
{
    return speak_at(text, voice, pitch, 150, 0.02, 1, 0, 1, err, errlen);
}

/* ---------------------------------------------------------------- word stress, from eSpeak -x

 * Step B needs to know which part of a word is stressed.  eSpeak NG can print the phonemes of a
 * word with -x (a separate run of the same program used for the singing, so no new dependency).
 * Its output marks the stressed syllable with ' before the vowel and separates words with spaces;
 * there is no explicit syllable boundary, so a syllable is counted as one run of vowel phonemes.
 * We join a hyphenated word back together ("hel-lo" -> "hello") and ask eSpeak about that word.
 * The stress is used only when the number of syllables eSpeak reports equals the number of
 * hyphen/space fragments: otherwise the split is ambiguous (compounds and unusual hyphenation are
 * common), and this word is left neutral rather than guessed. */

typedef struct {
    char text[256], voice[24], phonemes[512];
    int ok;
    unsigned used;
} StressLine;
static StressLine stress_cache[64];
static unsigned stress_clock;

static int phoneme_vowel(unsigned char c)
{
    /* The eSpeak -x mnemonic alphabet's vowel letters.  Numbers and # are modifiers (a# is one
     * vowel), not extra syllables; consonants are the other letters. */
    return c && strchr("aeiouyAEIOUV03@&QWYR", c) != NULL;
}

#ifdef _WIN32
static int run_espeak_phonemes(const char *voice, const char *text, char *out, size_t outlen)
{
    static unsigned serial;
    serial++;
    wchar_t dir[600], txt[700], pho[700], cmd[3300], v[64];
    if (!GetTempPathW(600, dir)) wcscpy(dir, L".\\");
    _snwprintf(txt, 700, L"%lstinydaw-pho-%lu-%u.txt", dir, (unsigned long)GetCurrentProcessId(), serial);
    _snwprintf(pho, 700, L"%lstinydaw-pho-%lu-%u.pho", dir, (unsigned long)GetCurrentProcessId(), serial);
    MultiByteToWideChar(CP_UTF8, 0, voice, -1, v, 64);
    FILE *t = open_u8(txt, L"wb");
    if (!t) return -1;
    fputs(text, t);
    fclose(t);
    _snwprintf(cmd, 3300, L"\"%ls\" -v %ls -q -x -D -b 1 --phonout=\"%ls\" -f \"%ls\"",
               espeak_exe, v, pho, txt);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    int ok = CreateProcessW(espeak_exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    DWORD code = 1;
    if (ok) {
        WaitForSingleObject(pi.hProcess, 20000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    size_t got = 0;
    if (ok && code == 0) {
        FILE *f = open_u8(pho, L"rb");
        if (f) {
            got = fread(out, 1, outlen - 1, f);
            fclose(f);
        }
    }
    out[got] = 0;
    _wremove(txt);
    _wremove(pho);
    return got ? 0 : -1;
}
#else
static int run_espeak_phonemes(const char *voice, const char *text, char *out, size_t outlen)
{
    static unsigned serial;
    serial++;
    const char *dir = getenv("TMPDIR");
    char txt[700], pho[700], po[720];
    if (!dir || !dir[0]) dir = "/tmp";
    snprintf(txt, sizeof txt, "%s/tinydaw-pho-%d-%u.txt", dir, (int)getpid(), serial);
    snprintf(pho, sizeof pho, "%s/tinydaw-pho-%d-%u.pho", dir, (int)getpid(), serial);
    snprintf(po, sizeof po, "--phonout=%s", pho);
    FILE *t = open_u8(txt, "wb");
    if (!t) return -1;
    fputs(text, t);
    fclose(t);
    char *argv[20];
    int k = 0;
    argv[k++] = espeak_exe; argv[k++] = "-v"; argv[k++] = (char *)voice;
    argv[k++] = "-q"; argv[k++] = "-x"; argv[k++] = "-D"; argv[k++] = "-b"; argv[k++] = "1";
    argv[k++] = po; argv[k++] = "-f"; argv[k++] = txt; argv[k] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, espeak_exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    int status = 0;
    if (rc == 0 && waitpid(pid, &status, 0) < 0) rc = -1;
    if (rc == 0 && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) rc = -1;
    size_t got = 0;
    if (rc == 0) {
        FILE *f = open_u8(pho, "rb");
        if (f) {
            got = fread(out, 1, outlen - 1, f);
            fclose(f);
        }
    }
    out[got] = 0;
    remove(txt);
    remove(pho);
    return got ? 0 : -1;
}
#endif

/* The -x line for one word, cached (a lyric asks about the same words again and again). */
static int stress_line(const char *text, const char *voice, char *out, size_t outlen)
{
    if (!text[0] || strlen(text) >= sizeof stress_cache[0].text) return -1;
    for (int i = 0; i < 64; i++)
        if (stress_cache[i].text[0] && !strcmp(stress_cache[i].text, text) &&
            !strcmp(stress_cache[i].voice, voice)) {
            stress_cache[i].used = ++stress_clock;
            if (!stress_cache[i].ok) return -1;
            snprintf(out, outlen, "%s", stress_cache[i].phonemes);
            return 0;
        }
    if (!find_espeak()) return -1;
    char pho[512] = "";
    int ok = run_espeak_phonemes(voice, text, pho, sizeof pho) == 0;
    int slot = 0;
    for (int i = 1; i < 64; i++)
        if (stress_cache[i].used < stress_cache[slot].used) slot = i;
    StressLine *s = &stress_cache[slot];
    snprintf(s->text, sizeof s->text, "%s", text);
    snprintf(s->voice, sizeof s->voice, "%.23s", voice);
    snprintf(s->phonemes, sizeof s->phonemes, "%s", pho);
    s->ok = ok;
    s->used = ++stress_clock;
    if (!ok) return -1;
    snprintf(out, outlen, "%s", pho);
    return 0;
}

/* Fills stress[i]: 1 stressed, -1 unstressed, 0 can't tell.  Ask eSpeak about the WHOLE PHRASE,
 * not each word alone: word-alone runs put a primary stress on every monosyllable ("up", "the"),
 * while a real sentence marks only the beats ("f'0UldIN ,Vp D@ m'O@nIN p'eIp3").  Its syllable
 * count must equal the fragment count; unhyphenated multi-syllable words are left neutral. */
static int stress_marks(const char *pho, int *marks, int max, int *nsyll)
{
    int n = 0, count = 0, pending = 0, in_vowel = 0;
    for (const unsigned char *p = (const unsigned char *)pho; *p; p++) {
        unsigned char c = *p;
        if (c == '(') { while (*p && *p != ')') p++; continue; }
        if (c == '\'' || c == ',') { pending = 1; continue; }
        if (phoneme_vowel(c)) {
            if (!in_vowel) {
                if (pending && count < max) marks[count] = n;
                if (pending) count++;
                pending = 0;
                n++;
                in_vowel = 1;
            }
        } else if (c == ':' || c == '#' || c == '_' || (c >= '0' && c <= '9')) {
            /* modifier */
        } else in_vowel = 0;
    }
    if (nsyll) *nsyll = n;
    return count;
}

static void vocal_stress(const char syl[][40], const int *word_of, int n, const char *voice, signed char *stress)
{
    memset(stress, 0, (size_t)n);
    char phrase[512];
    size_t k = 0;
    for (int i = 0; i < n; i++) {
        if (i && word_of[i] != word_of[i - 1]) {
            if (k + 1 >= sizeof phrase) { return; }
            phrase[k++] = ' ';
        }
        size_t len = strlen(syl[i]);
        if (k + len >= sizeof phrase) return;
        memcpy(phrase + k, syl[i], len);
        k += len;
    }
    phrase[k] = 0;
    char pho[512];
    if (k == 0 || stress_line(phrase, voice, pho, sizeof pho) != 0) return;
    int marks[VOCAL_NOTES], nsyll = 0;
    int nm = stress_marks(pho, marks, VOCAL_NOTES, &nsyll);
    if (nsyll != n) return;
    for (int q = 0; q < nm; q++)
        if (marks[q] >= 0 && marks[q] < n) stress[marks[q]] = 1;
    for (int q = 0; q < n; q++) if (!stress[q]) stress[q] = -1;
}

static int vocal_parse(const char *words, char syl[][40], int *rest_before, int *word_of, int max);

/* E: a lyric rhythm on the grid.  Starts are 16ths (swung offbeats at 0.667), stressed syllables
 * sit on a beat/half-beat, each punctuation-delimited line keeps its old start and span, and a line
 * that does not fit is shortened in .5 -> .25 steps.  Nothing is continuously scaled. */
int vocal_rhythm(VocalSpec *v, int feel)
{
    char syl[VOCAL_NOTES][40];
    int rest[VOCAL_NOTES], word_of[VOCAL_NOTES];
    int n = vocal_parse(v->words, syl, rest, word_of, VOCAL_NOTES);
    if (n <= 0 || v->nnotes <= 0) return 0;
    if (n > v->nnotes) n = v->nnotes;
    if (n > VOCAL_NOTES) n = VOCAL_NOTES;
    char voice[32];
    if (v->style == VS_CLEAR) {
        const ClearSinger *cs = &CLEAR_SINGERS[v->singer >= 0 && v->singer < NCLEAR_SINGERS ? v->singer : 0];
        snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], cs->variant);
    } else snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], v->high ? "f3" : "m3");
    signed char stress[VOCAL_NOTES];
    vocal_stress((const char (*)[40])syl, word_of, n, voice, stress);
    if (feel < 0 || feel > 3) feel = 0;
    int line = (vocal_proto & VOCAL_W) != 0 ||
               (v->style == VS_CLEAR && (vocal_proto & VOCAL_WORLD) != 0);
    if ((vocal_proto & VOCAL_E) && !(vocal_proto & VOCAL_S) && !line && feel == 0) return n;
    double starts[VOCAL_NOTES], lens[VOCAL_NOTES];
    int i = 0;
    while (i < n) {
        int j = i;
        while (j + 1 < n && rest[j + 1] == 0) j++;
        double L0 = v->notes[i].start, L1 = 0;
        for (int q = i; q <= j; q++) L1 = fmax(L1, v->notes[q].start + v->notes[q].len);
        double span = L1 - L0;
        if (span < 0.25) span = 0.25;
        double dur[VOCAL_NOTES];
        for (int q = i; q <= j; q++)
            dur[q] = stress[q] > 0 ? (feel == 3 ? 1.0 : 0.5) : (feel == 2 ? 0.25 : 0.5);
        dur[j] = fmax(dur[j], 0.5);
        double sum = 0;
        for (int q = i; q <= j; q++) sum += dur[q];
        while (sum > span + 1e-9) {                 /* discrete shortening, never scaling */
            int k = -1;
            for (int q = j; q >= i; q--) if (stress[q] <= 0 && dur[q] > 0.25 + 1e-9) { k = q; break; }
            if (k < 0) for (int q = j; q >= i; q--) if (stress[q] > 0 && dur[q] > 0.25 + 1e-9) { k = q; break; }
            if (k < 0) break;
            sum -= dur[k] - 0.25;
            dur[k] = 0.25;
        }
        double t = L0;
        for (int q = i; q <= j; q++) {
            if (q > i) t += dur[q - 1];
            t = ceil((t - 1e-9) / 0.25) * 0.25;
            if (stress[q] > 0) t = ceil((t - 1e-9) / 0.5) * 0.5;
            if (feel == 1 && stress[q] <= 0 && q > i) {
                double beat = floor(t + 1e-9);
                if (fabs(t - (beat + 0.5)) < 1e-9) t = beat + 0.667;
            }
            starts[q] = t;
            lens[q] = dur[q];
        }
        if (vocal_proto & VOCAL_S) {                 /* 1b: no holes; the last carries the line */
            for (int q = i; q < j; q++) lens[q] = fmax(0.25, starts[q + 1] - starts[q]);
            lens[j] = fmax(0.25, L1 - starts[j]);
        } else if (L1 > starts[j] + lens[j] + 1e-9) lens[j] = L1 - starts[j];
        i = j + 1;
    }
    for (int q = 0; q < n; q++) { v->notes[q].start = starts[q]; v->notes[q].len = lens[q]; }
    return n;
}

void vocal_dump(const VocalSpec *v, FILE *f)
{
    char syl[VOCAL_NOTES][40];
    int rest[VOCAL_NOTES], word_of[VOCAL_NOTES];
    int n = vocal_parse(v->words, syl, rest, word_of, VOCAL_NOTES);
    if (n > v->nnotes) n = v->nnotes;
    if (n > VOCAL_NOTES) n = VOCAL_NOTES;
    char voice[32];
    if (v->style == VS_CLEAR) {
        const ClearSinger *cs = &CLEAR_SINGERS[v->singer >= 0 && v->singer < NCLEAR_SINGERS ? v->singer : 0];
        snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], cs->variant);
    } else snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], v->high ? "f3" : "m3");
    signed char stress[VOCAL_NOTES];
    vocal_stress((const char (*)[40])syl, word_of, n, voice, stress);
    for (int q = 0; q < n; q++)
        fprintf(f, "%2d %-16s stress=%2d start=%7.3f len=%6.3f pitch=%d\n", q + 1, syl[q], stress[q],
                v->notes[q].start, v->notes[q].len, v->notes[q].note);
}

/* ---------------------------------------------------------------- words into syllables */

static int vocal_parse(const char *words, char syl[][40], int *rest_before, int *word_of, int max)
{
    int n = 0, rest = 0, word = 0;
    size_t k = 0;
    char cur[40];
    for (const char *p = words;; p++) {
        unsigned char c = (unsigned char)*p;
        int keep = c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '\'';
        if (keep) {
            if (k < sizeof cur - 1) cur[k++] = (char)c;
            continue;
        }
        if (k > 0) {                             /* a syllable ends */
            cur[k] = 0;
            if (n < max) {
                snprintf(syl[n], 40, "%s", cur);
                if (rest_before) rest_before[n] = rest;
                if (word_of) word_of[n] = word;
                n++;
            }
            k = 0;
            rest = 0;
        }
        if (c == '-') {
            /* hel-lo: two fragments, one word.  The stress reader joins them back together. */
        } else if (c) {
            word++;
        }
        if (c == ',' || c == ';' || c == ':') rest = rest > 1 ? rest : 1;     /* a short breath */
        if (c == '.' || c == '!' || c == '?' || c == '\n') rest = 2;           /* the end of a line */
        if (!c) break;
    }
    return n;
}

int vocal_syllables(const char *words, char syl[][40], int *rest_before, int max)
{
    return vocal_parse(words, syl, rest_before, NULL, max);
}

/* ---------------------------------------------------------------- the vocoder */

#define NB 28
#define HOP_S 0.002                              /* analysis frames every 2 ms */

typedef struct {
    float *env;                                  /* frames * NB band levels */
    float *uv;                                   /* 0 voiced .. 1 hiss, per frame */
    long frames;
    long v0, v1;                                 /* the vowel: where to stretch */
} Analysis;

static double band_hz(int b) { return 100.0 * pow(75.0, (double)b / (NB - 1)); }   /* 100 Hz .. 7.5 kHz */

typedef struct { double a1, a2, a3, k, s1, s2; } Bp;

static void bp_set(Bp *f, double hz, double k, int rate)
{
    if (hz > rate * 0.45) hz = rate * 0.45;
    double g = tan(PI * hz / rate);
    f->k = k;
    f->a1 = 1 / (1 + g * (g + k));
    f->a2 = g * f->a1;
    f->a3 = g * f->a2;
    f->s1 = f->s2 = 0;
}

static inline double bp_run(Bp *f, double x)
{
    double v3 = x - f->s2, v1 = f->a1 * f->s1 + f->a2 * v3, v2 = f->s2 + f->a2 * f->s1 + f->a3 * v3;
    f->s1 = 2 * v1 - f->s1;
    f->s2 = 2 * v2 - f->s2;
    return v1 * f->k;
}

static const double BAND_K = 0.2;                /* about a third of an octave wide */

static int analyse(const Spoken *s, Analysis *a)
{
    int hop = (int)(s->rate * HOP_S);
    a->frames = s->n / hop + 1;
    a->env = calloc((size_t)a->frames * NB, sizeof(float));
    a->uv = calloc((size_t)a->frames, sizeof(float));
    if (!a->env || !a->uv) return -1;
    Bp f[NB];
    double lp[NB] = {0}, kl = exp(-2 * PI * 50.0 / s->rate), prev = 0;
    for (int b = 0; b < NB; b++) bp_set(&f[b], band_hz(b), BAND_K, s->rate);
    for (long i = 0; i < s->n; i++) {
        double x = s->data[i] - 0.9 * prev;      /* pre-emphasis: the upper bands count too */
        prev = s->data[i];
        for (int b = 0; b < NB; b++) {
            double y = bp_run(&f[b], x);
            lp[b] = y * y + (lp[b] - y * y) * kl;
        }
        if (i % hop == 0) {
            long fr = i / hop;
            double hi = 0, all = 1e-12;
            for (int b = 0; b < NB; b++) {
                double e = sqrt(lp[b]);
                a->env[fr * NB + b] = (float)e;
                all += e * e;
                if (band_hz(b) > 3000) hi += e * e;
            }
            double r = hi / all;                 /* hiss is mostly up high */
            a->uv[fr] = (float)fmin(1, fmax(0, (r - 0.3) / 0.35));
        }
    }
    double top = 0;                              /* the vowel: voiced and loud */
    for (long fr = 0; fr < a->frames; fr++) {
        double e = 0;
        for (int b = 0; b < NB; b++) e += a->env[fr * NB + b];
        top = fmax(top, e);
    }
    a->v0 = -1;
    a->v1 = -1;
    for (long fr = 0; fr < a->frames; fr++) {
        double e = 0;
        for (int b = 0; b < NB; b++) e += a->env[fr * NB + b];
        if (a->uv[fr] < 0.4 && e > top * 0.35) {
            if (a->v0 < 0) a->v0 = fr;
            a->v1 = fr;
        }
    }
    if (a->v0 < 0 || a->v1 - a->v0 < 4) {        /* no clear vowel: stretch the middle */
        a->v0 = a->frames / 3;
        a->v1 = a->frames * 2 / 3;
    }
    return 0;
}

static double white(uint32_t *r)
{
    *r ^= *r << 13;
    *r ^= *r >> 17;
    *r ^= *r << 5;
    return *r / 2147483647.5 - 1.0;
}

/* Sings one syllable into out (stereo, at the project rate) from frame `at`, `len` frames long. */
double vocal_bend_at(const VocalSpec *v, double beat)
{
    int n = v->nbend;
    if (n <= 0) return 0;
    if (beat <= v->bend_beat[0]) return v->bend_semis[0];
    if (beat >= v->bend_beat[n - 1]) return v->bend_semis[n - 1];
    int lo = 0, hi = n - 1;                      /* the two points either side */
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (v->bend_beat[mid] <= beat) lo = mid;
        else hi = mid;
    }
    double span = v->bend_beat[hi] - v->bend_beat[lo];
    double k = span > 0 ? (beat - v->bend_beat[lo]) / span : 1;
    return v->bend_semis[lo] + (v->bend_semis[hi] - v->bend_semis[lo]) * k;
}

/* How the source syllable's three parts (consonants, vowel, coda) map onto the note's time.  A
 * stressed vowel is held a little longer while the note itself stays the same length: the
 * consonant parts are squeezed to make room.  The retime is used only when vscale is set; with
 * vscale == 1 the old formulas are kept exactly, so a render with the prototype switches off is
 * unchanged. */
typedef struct { double o0, o1, o2, s0, s1, s2; } Retime;

static Retime retime_init(double src_len, double v0, double v1, double t_len, int stretch, double vscale)
{
    Retime r;
    r.s0 = v0;
    r.s1 = v1;
    r.s2 = src_len;
    if (stretch) {                               /* the vowel is held; consonants stay at speed */
        r.o0 = v0;
        r.o1 = t_len - (src_len - v1);
        r.o2 = t_len;
    } else {                                     /* the whole syllable is fitted to the note */
        r.o0 = src_len > 0 ? v0 * t_len / src_len : 0;
        r.o1 = src_len > 0 ? v1 * t_len / src_len : 0;
        r.o2 = t_len;
    }
    if (vscale == 1.0 || src_len <= 0 || t_len <= 0) return r;
    double vow = r.o1 - r.o0, fixed = r.o0 + (r.o2 - r.o1);
    if (vow <= 0) return r;
    double want = vow * vscale;
    double most = fixed > 1e-9 ? r.o2 - fixed * 0.25 : r.o2 * 0.95;
    if (most < 0) most = 0;
    if (want > most) want = most;
    if (want <= 0) return r;
    double k = fixed > 1e-9 ? (r.o2 - want) / fixed : 0;
    r.o0 *= k;
    r.o1 = r.o0 + want;
    return r;
}

static double retime_at(const Retime *r, double t)
{
    if (t <= 0 || t < r->o0) return r->o0 > 0 ? r->s0 * t / r->o0 : 0;
    if (t < r->o1) return r->s0 + (r->s1 - r->s0) * (t - r->o0) / (r->o1 - r->o0);
    if (t < r->o2) return r->s1 + (r->s2 - r->s1) * (t - r->o1) / (r->o2 - r->o1);
    return r->s2;
}

/* 1b/C: speak the whole line once, speak its fragments, and cut the whole-line audio where each
 * fragment aligns by dynamic time warping on the 28-band envelope.  The fragment provides the
 * boundary (consonant included in the next note); if anything disagrees, the caller keeps the
 * fragment audio instead.  No new dependency: the fragments are already eSpeak's. */
static long dtw_cut(const Analysis *whole, const Analysis *part, int np, const long *part_start, long *cut)
{
    long W = whole->frames, P = 0;
    for (int i = 0; i < np; i++) P += part[i].frames;
    if (W < 2 || P < 2 || W > 12000 || P > 12000) return -1;
    unsigned char *dir = malloc((size_t)W * (size_t)P);
    float *prev = malloc((size_t)P * sizeof *prev), *cur = malloc((size_t)P * sizeof *cur);
    if (!dir || !prev || !cur) { free(dir); free(prev); free(cur); return -1; }
#define DCOST(i,j) ({ double d_ = 0; const float *ea_ = whole->env + (i) * NB;     const float *eb_ = part[0].env; long off_ = (j); int pi_ = 0;     while (pi_ + 1 < np && off_ >= part_start[pi_ + 1]) { pi_++; off_ -= part_start[pi_]; }     eb_ = part[pi_].env + off_ * NB;     for (int b_ = 0; b_ < NB; b_++) d_ += fabs((double)ea_[b_] - eb_[b_]); d_; })
    for (long j = 0; j < P; j++) prev[j] = (float)(DCOST(0, j) + (j ? prev[j - 1] : 0));
    for (long i = 1; i < W; i++) {
        cur[0] = (float)(DCOST(i, 0) + prev[0]);
        dir[i * P] = 2;
        for (long j = 1; j < P; j++) {
            int best = 0;
            float v = prev[j - 1];
            if (prev[j] < v) { v = prev[j]; best = 1; }
            if (cur[j - 1] < v) { v = cur[j - 1]; best = 2; }
            cur[j] = (float)(v + DCOST(i, j));
            dir[i * P + j] = (unsigned char)best;
        }
        float *sw = prev; prev = cur; cur = sw;
    }
    long *at = malloc((size_t)P * sizeof *at);
    if (!at) { free(dir); free(prev); free(cur); return -1; }
    long i = W - 1, j = P - 1;
    while (i >= 0 && j >= 0) {
        at[j] = i;
        unsigned char d = dir[i * P + j];
        if (d == 0) { i--; j--; }
        else if (d == 1) i--;
        else j--;
    }
    int ok = 1;
    for (int k = 0; k < np; k++) {
        long pf = part_start[k];
        long wf = pf < P ? at[pf] : W - 1;
        cut[k] = wf;
        if (k && cut[k] <= cut[k - 1]) ok = 0;
    }
    cut[np] = W;
    free(at);
    free(dir);
    free(prev);
    free(cur);
#undef DCOST
    return ok ? 0 : -1;
}

/* The line as one spoken phrase: the hyphens only split syllables for the notes, not the speech. */
static void line_text(const VocalSpec *v, char *phrase, size_t cap)
{
    size_t k = 0;
    for (const char *p = v->words; *p && k + 1 < cap; p++) {
        if (*p == '-') continue;
        phrase[k++] = *p;
    }
    phrase[k] = 0;
}

/* Split a whole-line speech WAV at DTW boundaries.  Returns np Spoken copies, or NULL. */
static Spoken *speak_line_parts(const VocalSpec *v, int np, char syl[][40], const char *voice, char *err, size_t errlen)
{
    if (np <= 0) return NULL;
    char phrase[1024];
    line_text(v, phrase, sizeof phrase);
    const Spoken *whole = speak(phrase, voice, -1, err, errlen);
    if (!whole) return NULL;
    Analysis wa;
    memset(&wa, 0, sizeof wa);
    if (analyse(whole, &wa) != 0) { free(wa.env); free(wa.uv); return NULL; }
    Analysis *pa = calloc((size_t)np, sizeof *pa);
    Spoken *frag = calloc((size_t)np, sizeof *frag);
    long *pstart = malloc((size_t)np * sizeof *pstart);
    long *cut = malloc((size_t)(np + 1) * sizeof *cut);
    Spoken *out = calloc((size_t)np, sizeof *out);
    int ok = pa && frag && pstart && cut && out;
    long total = 0;
    for (int i = 0; ok && i < np; i++) {
        const Spoken *s = speak(syl[i], voice, -1, err, errlen);
        if (!s) { ok = 0; break; }
        if (analyse(s, &pa[i]) != 0) { ok = 0; break; }
        pstart[i] = total;
        total += pa[i].frames;
        frag[i] = *s;                            /* data is owned by the cache */
    }
    if (ok && dtw_cut(&wa, pa, np, pstart, cut) == 0) {
        double src_per_frame = whole->rate * HOP_S;
        long first = 0;
        for (int i = 0; i < np; i++) {
            long a = (long)(cut[i] * src_per_frame), b = (long)(cut[i + 1] * src_per_frame);
            if (i == 0) a = 0;
            if (i == np - 1) b = whole->n;
            if (a < first) a = first;
            if (b > whole->n) b = whole->n;
            if (b <= a) { ok = 0; break; }
            long len = b - a;
            out[i].data = malloc((size_t)len * sizeof *out[i].data);
            if (!out[i].data) { ok = 0; break; }
            memcpy(out[i].data, whole->data + a, (size_t)len * sizeof *out[i].data);
            out[i].n = len;
            out[i].rate = whole->rate;
            snprintf(out[i].text, sizeof out[i].text, "%.47s", syl[i]);
            first = b;
        }
    } else ok = 0;
    for (int i = 0; i < np; i++) { free(pa ? pa[i].env : NULL); free(pa ? pa[i].uv : NULL); }
    free(pa); free(frag); free(pstart); free(cut);
    free(wa.env); free(wa.uv);
    if (!ok) {
        if (out) for (int i = 0; i < np; i++) free(out[i].data);
        free(out);
        return NULL;
    }
    return out;
}

static void sing(const Analysis *a, const VocalSpec *v, int note, int prev_note, long at, long len, float *out,
                 long out_frames, uint32_t *rng, double gain, double vscale, int join_prev, int join_next)
{
    double base = (v->a4 > 0 ? v->a4 : 440.0);
    double f_to = base * pow(2.0, (note - 69) / 12.0), f_from = prev_note > 0 ? base * pow(2.0, (prev_note - 69) / 12.0) : f_to;
    double fshift = v->high ? 1.1 : 0.95;        /* the vocal tract: a little smaller or bigger */
    int stereo = v->style == VS_CHOIR;
    int nv = stereo ? 4 : 1;
    Bp fl[NB], fr[NB];
    double comp[NB];
    for (int b = 0; b < NB; b++) {
        bp_set(&fl[b], band_hz(b) * fshift, BAND_K, SR);
        bp_set(&fr[b], band_hz(b) * fshift, BAND_K, SR);
        comp[b] = pow(band_hz(b) / 200.0, 0.5);  /* a buzz has less up high than speech: even it out */
    }
    double ph[4] = {0, 0.31, 0.57, 0.83}, det[4] = {-9, -3, 4, 10}, pan[4] = {-0.8, 0.3, -0.3, 0.8};
    double src_len = (double)a->frames, onset = (double)a->v0, coda = src_len - a->v1;
    double t_len = len / (double)SR / HOP_S;     /* in analysis frames */
    int stretch = onset + coda < t_len * 0.8;
    long fade = SR / 125;                        /* 8 ms */
    long cross = SR / 125, tail = 0, out_len = len, head = fade;
    if (join_next || join_prev) {
        if (cross > len) cross = len;
        head = cross;
        if (join_next) {
            tail = cross;
            out_len = len + tail;
        }
    }
    int retimed = vscale != 1.0;
    Retime rt;
    if (retimed) rt = retime_init(src_len, onset, a->v1, t_len, stretch, vscale);
    double vib = v->vibrato * 0.6;               /* semitones at full */
    for (long i = 0; i < out_len && at + i < out_frames; i++) {
        if (at + i < 0) continue;
        double t = (double)i / SR, tf = t / HOP_S, src;
        if (retimed) {
            src = retime_at(&rt, tf);
        } else if (stretch) {                    /* consonants at speed, the vowel held */
            double mid = t_len - onset - coda;
            src = tf < onset ? tf : tf < onset + mid ? onset + (tf - onset) * (a->v1 - a->v0) / mid
                                                     : a->v1 + (tf - onset - mid);
        } else {
            src = tf * src_len / t_len;
        }
        if (src > src_len - 1.001) src = src_len - 1.001;
        long s0 = (long)src;
        double fx = src - s0;
        double uv = a->uv[s0] * (1 - fx) + a->uv[s0 + 1 < a->frames ? s0 + 1 : s0] * fx;

        double glide = fmin(1, t / 0.04);
        double semis = 12 * log2(f_from / f_to) * (1 - glide);
        if (t > 0.2) semis += vib * sin(2 * PI * 5.5 * (t - 0.2)) * fmin(1, (t - 0.2) / 0.3);
        if (v->nbend) semis += vocal_bend_at(v, ((double)(at + i) / SR) * (v->bpm > 0 ? v->bpm : 120) / 60.0);   /* the drawn curve */
        double f = f_to * pow(2.0, semis / 12.0);
        double cl = 0, cr = 0;
        for (int k = 0; k < nv; k++) {           /* the buzz */
            double dt = f * pow(2.0, det[k] * (stereo ? 1 : 0) / 1200.0) / SR;
            double p = ph[k], x;
            switch (v->style) {
            case VS_TALKBOX: x = (2 * p - 1) * 0.6 + (p < 0.25 ? 1 : -1) * 0.6; break;
            case VS_WHISPER: x = 0; break;
            default: x = 2 * p - 1;
            }
            ph[k] += dt;
            ph[k] -= floor(ph[k]);
            double g = stereo ? 0.5 : 1;
            cl += x * g * sqrt(0.5 * (1 - (stereo ? pan[k] : 0)));
            cr += x * g * sqrt(0.5 * (1 + (stereo ? pan[k] : 0)));
        }
        double hiss = white(rng);
        double voiced = v->style == VS_WHISPER ? 0 : 1 - uv, unv = v->style == VS_WHISPER ? 1.2 : uv * 1.6;
        double xl = cl * voiced + hiss * unv * 0.7, xr = cr * voiced + hiss * unv * 0.7;
        double yl = 0, yr = 0;
        const float *e0 = &a->env[s0 * NB], *e1 = &a->env[(s0 + 1 < a->frames ? s0 + 1 : s0) * NB];
        for (int b = 0; b < NB; b++) {
            double e = (e0[b] * (1 - fx) + e1[b] * fx) * comp[b];
            yl += bp_run(&fl[b], xl) * e;
            if (stereo) yr += bp_run(&fr[b], xr) * e;
        }
        if (!stereo) yr = yl;
        if (v->style == VS_TALKBOX) {
            yl = tanh(yl * 3) / 3;
            yr = tanh(yr * 3) / 3;
        }
        double env = 1;
        if (i < head) env = (double)i / head;
        if (join_next) {                         /* the tail overlaps the next note's head */
            if (i >= len && tail > 0) env *= (double)(out_len - i) / tail;
        } else if (len - i < head) {
            env = fmin(env, (double)(len - i) / head);
        }
        out[2 * (at + i)] += (float)(yl * env * gain);
        out[2 * (at + i) + 1] += (float)(yr * env * gain);
    }
}


/* ---------------------------------------------------------------- the clear voice (PSOLA)
 *
 * eSpeak sings the syllable on one steady pitch close to the note. Its voiced part is cut into
 * grains, one pitch period each around every glottal pulse, and the grains are laid down again
 * one period of the *note* apart: the pitch moves but the vowel's formants (its sound) don't.
 * Holding a note repeats grains from the vowel. Consonants are copied as they are. */

static double autocorr(const float *x, long n, long at, int win, int lag)
{
    if (at < 0 || at + win + lag >= n) return 0;
    double c = 0, e1 = 0, e2 = 0;
    for (int i = 0; i < win; i++) {
        c += x[at + i] * x[at + i + lag];
        e1 += x[at + i] * x[at + i];
        e2 += x[at + i + lag] * x[at + i + lag];
    }
    return c / sqrt(e1 * e2 + 1e-12);
}

/* The pitch period at `a`: the shortest lag that's nearly as alike as the best one, so a period
 * is never mistaken for two. 0 when there isn't one. */
static int period_at(const float *x, long n, long a, int win, int r, double *strength)
{
    static double c[1024];
    int lo = r / 500, hi = r / 55;
    if (hi > 1022) hi = 1022;
    double best = 0;
    for (int L = lo; L <= hi; L++) {
        c[L] = autocorr(x, n, a, win, L);
        best = fmax(best, c[L]);
    }
    if (strength) *strength = best;
    if (best < 0.3) return 0;
    for (int L = lo + 1; L < hi; L++)
        if (c[L] > 0.9 * best && c[L] >= c[L - 1] && c[L] >= c[L + 1]) return L;
    return 0;
}

/* What pitch each eSpeak -p gives for a singer, measured once (voices differ, and some wrap
 * around near the top), then the -p that comes closest to `hz`. */
static struct { char voice[24]; double hz[20]; } calib[8];

static int pitch_for(const char *voice, double hz)
{
    int k = -1;
    for (int i = 0; i < 8 && k < 0; i++)
        if (!strcmp(calib[i].voice, voice)) k = i;
    if (k < 0) {
        static int next;
        k = next;
        next = (next + 1) % 8;
        snprintf(calib[k].voice, sizeof calib[k].voice, "%.23s", voice);
        char err[100];
        for (int j = 0; j < 20; j++) {
            calib[k].hz[j] = 0;
            const Spoken *s = speak("aah", voice, j * 5, err, sizeof err);
            if (!s) continue;
            int win = s->rate / 40, L = period_at(s->data, s->n, s->n / 2 - win / 2, win, s->rate, NULL);
            calib[k].hz[j] = L ? (double)s->rate / L : 0;
        }
    }
    int best = 50 / 5;
    double bd = 1e9;
    for (int j = 0; j < 20; j++) {               /* nearest in pitch, a little lower rather than higher */
        double h = calib[k].hz[j];
        if (h <= 0) continue;
        double d = fabs(log2(hz / h)) + (h > hz ? 0.05 : 0);
        if (d < bd) {
            bd = d;
            best = j;
        }
    }
    return best * 5;
}

static void sing_clear(const Spoken *s, const VocalSpec *v, int note, int prev_note, long at, long len, float *out,
                       long out_frames, double gain, double vscale, int join_prev, int join_next)
{
    const float *x = s->data;
    long n = s->n;
    int r = s->rate, win = r / 40, hop = r / 200;
    long nfr = n / hop + 1;
    unsigned char *voiced = calloc((size_t)nfr, 1);
    int *lags = calloc((size_t)nfr, sizeof(int));
    if (!voiced || !lags) {
        free(voiced);
        free(lags);
        return;
    }
    double top = 0;
    for (long i = 0; i < n; i++) top = fmax(top, fabs(x[i]));
    int nl = 0;                                  /* the steady pitch it was sung at */
    for (long f = 0; f < nfr; f++) {
        long a = f * hop - win / 2;
        double rms = 0;
        for (int i = 0; i < win && a + i < n; i++)
            if (a + i >= 0) rms += x[a + i] * x[a + i];
        rms = sqrt(rms / win);
        int best = period_at(x, n, a, win, r, NULL), bc_ok = best > 0;
        double bc = bc_ok ? autocorr(x, n, a, win, best) : 0;
        if (bc > 0.6 && rms > top * 0.04) {
            voiced[f] = 1;
            lags[nl++] = best;
        }
    }
    double T0;
    if (nl) {                                    /* the median period, then refined below */
        for (int i = 1; i < nl; i++)
            for (int j = i; j > 0 && lags[j] < lags[j - 1]; j--) {
                int t = lags[j];
                lags[j] = lags[j - 1];
                lags[j - 1] = t;
            }
        T0 = lags[nl / 2];
        long vm = -1, vcount = 0;                /* refine it to a fraction of a sample, over the */
        for (long f = 0; f < nfr; f++)           /* middle of the voiced part */
            if (voiced[f] && ++vcount) vm = vm < 0 ? f : vm;
        if (vm >= 0) {
            long mid = (vm + vcount / 2) * hop;
            int L = (int)T0, w2 = (int)fmin(4 * win, (double)(n - mid - L - 2));
            if (w2 > 4 * L && mid > 0) {
                double a = autocorr(x, n, mid - w2 / 2, w2, L - 1), b = autocorr(x, n, mid - w2 / 2, w2, L),
                       c = autocorr(x, n, mid - w2 / 2, w2, L + 1);
                double den = a - 2 * b + c;
                if (den < 0) T0 = L + fmax(-0.5, fmin(0.5, 0.5 * (a - c) / den));
            }
        }
    } else {
        T0 = r / 150.0;
    }
    free(lags);
    int H = (int)lround(T0);

    long *marks = malloc((size_t)(n / (H > 0 ? H : 1) + 4) * sizeof(long));   /* the glottal pulses */
    int nm = 0;
    if (marks) {
        for (long i = 0; i < n;) {
            long f = i / hop;
            if (f >= nfr || !voiced[f]) {
                i += hop;
                continue;
            }
            long best = i;
            for (long k = i; k < i + H && k < n; k++)
                if (x[k] > x[best]) best = k;
            /* then exactly a period apart: the pitch is steady, and every grain is cut at the same
             * point in its cycle (peak-picking can hop between two peaks and add a low growl) */
            double m = (double)best;
            while ((long)m < n && (long)m / hop < nfr && voiced[(long)m / hop]) {
                marks[nm++] = (long)lround(m);
                m += T0;
            }
            i = (long)m + hop;
        }
    }

    long v0 = -1, v1 = -1;                       /* the vowel: voiced and loud */
    for (long f = 0; f < nfr; f++)
        if (voiced[f]) {
            if (v0 < 0) v0 = f * hop;
            v1 = f * hop;
        }
    if (v0 < 0 || v1 - v0 < 4 * hop) {
        v0 = n / 3;
        v1 = 2 * n / 3;
    }
    double len_r = (double)len * r / SR, onset = v0, coda = n - v1;
    int stretch = onset + coda < len_r * 0.8;
    double base = v->a4 > 0 ? v->a4 : 440.0;
    double f_to = base * pow(2.0, (note - 69) / 12.0), f_from = prev_note > 0 ? base * pow(2.0, (prev_note - 69) / 12.0) : f_to;
    double vib = v->vibrato * 0.6;
    int expr = (vocal_proto & VOCAL_S) != 0;     /* 1b/1c phrase and singer expression */

    long xfade = SR / 125, tail = 0, head = SR / 200;
    if (join_next || join_prev) {
        if (xfade > len) xfade = len;
        head = xfade;
        if (join_next) tail = xfade;
    }
    if (head < 1) head = 1;
    double tail_r = tail * (double)r / SR, out_len_r = len_r + tail_r;
    int retimed = vscale != 1.0;
    Retime rt;
    if (retimed) rt = retime_init(n, v0, v1, len_r, stretch, vscale);

    long ylen = (long)out_len_r + 2 * H + 4;
    float *y = calloc((size_t)ylen, sizeof(float));
    /* a gentle singer's formant near 3 kHz, plus a small loudness wobble that follows the vibrato */
    double fw0 = 2 * PI * 3000 / r, fa = sin(fw0) / (2 * 1.2);
    double fb0 = fa, fb2 = -fa, fa0 = 1 + fa, fa1 = -2 * cos(fw0), fa2 = 1 - fa;
    double fx1 = 0, fx2 = 0, fy1 = 0, fy2 = 0;
    if (y) {
        for (double t = 0; t < out_len_r;) {
            double src;
            if (retimed) {
                src = retime_at(&rt, t);
            } else if (stretch) {
                double mid = len_r - onset - coda;
                src = t < onset ? t : t < onset + mid ? onset + (t - onset) * (v1 - v0) / mid : v1 + (t - onset - mid);
            } else {
                src = t * n / len_r;
            }
            if ((retimed || t >= len_r) && src > n - 1) src = n - 1;   /* hold the tail's last sample */
            long sf = (long)src / hop;
            int vo = sf < nfr && voiced[sf] && nm > 0;
            long c = (long)src, c2 = c;
            double alpha = 0;
            if (vo) {                            /* the two pulses either side of this point */
                int lo = 0, hi = nm - 1;
                while (lo < hi) {
                    int mid = (lo + hi) / 2;
                    if (marks[mid] <= c) lo = mid + 1;
                    else hi = mid;
                }
                int k1 = lo > 0 ? lo - 1 : 0, k2 = lo;
                c = marks[k1];
                c2 = marks[k2];
                /* blended by how far between them: no pulse is ever repeated or skipped, which
                 * would roughen the sound with a growl an octave down */
                alpha = c2 > c && marks[k2] - marks[k1] < 2 * H ? fmin(1, fmax(0, (src - c) / (double)(c2 - c))) : 0;
                if (alpha == 0) c2 = c;
            }
            long o = (long)t;
            for (int k = -H; k <= H; k++) {      /* a two-period grain, Hann windowed */
                long oi = o + k + H;
                if (oi < 0 || oi >= ylen) continue;
                long s1 = c + k, s2 = c2 + k;
                double a1 = s1 >= 0 && s1 < n ? x[s1] : 0, a2 = s2 >= 0 && s2 < n ? x[s2] : 0;
                double w = 0.5 + 0.5 * cos(PI * k / H);
                y[oi] += (float)((a1 * (1 - alpha) + a2 * alpha) * w);
            }
            double sec = t / r, semis = 12 * log2(f_from / f_to) * (1 - fmin(1, sec / 0.06));
            double change = 12 * log2(f_from / f_to);
            if (expr) {
                semis += change * 0.08 * exp(-sec / 0.06);                 /* a small overshoot */
                semis -= change * 0.04 * exp(-fmax(0, len_r / r - sec) / 0.04); /* preparation dip */
                semis += 0.03 * sin(2 * PI * 0.73 * sec + note * 0.7);     /* a little drift */
            }
            if (sec > 0.18) semis += vib * sin(2 * PI * 5.5 * (sec - 0.18)) * fmin(1, (sec - 0.18) / 0.3);
            if (v->nbend) semis += vocal_bend_at(v, ((double)at / SR + sec) * (v->bpm > 0 ? v->bpm : 120) / 60.0);   /* the drawn curve */
            double T1 = r / (f_to * pow(2.0, semis / 12.0));
            t += vo ? T1 : T0;
        }
        long out_len = len + tail;               /* to the project rate, cubic, with soft ends */
        for (long i = 0; i < out_len && at + i < out_frames; i++) {
            if (at + i < 0) continue;
            double sec = (double)i / SR;
            double pos = (double)i * r / SR + H;
            long k = (long)pos;
            double fr = pos - k;
            if (k < 1 || k + 2 >= ylen) continue;
            double p0 = y[k - 1], p1 = y[k], p2 = y[k + 1], p3 = y[k + 2];
            double val = p1 + 0.5 * fr * (p2 - p0 + fr * (2 * p0 - 5 * p1 + 4 * p2 - p3 + fr * (3 * (p1 - p2) + p3 - p0)));
            if (expr) {
                double bp = (fb0 * val + fb2 * fx2 - fa1 * fy1 - fa2 * fy2) / fa0;
                fx2 = fx1; fx1 = val; fy2 = fy1; fy1 = bp;
                val += 0.25 * bp;                                     /* singer's formant */
                double vamp = 1 + 0.04 * vib * fmin(1, fmax(0, (sec - 0.18) / 0.3)) * sin(2 * PI * 5.5 * (sec - 0.18));
                val *= vamp;
            }
            double env = 1;
            if (i < head) env = (double)i / head;
            if (join_next) {                     /* the tail overlaps the next note's head */
                if (i >= len && tail > 0) env *= (double)(out_len - i) / tail;
            } else if (len - i < head) {
                env = fmin(env, (double)(len - i) / head);
            }
            out[2 * (at + i)] += (float)(val * env * gain);
            out[2 * (at + i) + 1] += (float)(val * env * gain);
        }
        free(y);
    }
    free(marks);
    free(voiced);
}

/* 1d: the tune follows the words and chords.  The generated contour stays; a line's last note
 * moves to the nearest chord tone under it, and a stressed syllable that would sit below its
 * neighbour is lifted one scale step.  Subtle on purpose; T is off by default. */
int vocal_tune(VocalSpec *v, const Project *project)
{
    if (!(vocal_proto & VOCAL_T) || v->nnotes <= 0) return 0;
    char syl[VOCAL_NOTES][40];
    int rest[VOCAL_NOTES], word_of[VOCAL_NOTES];
    int n = vocal_parse(v->words, syl, rest, word_of, VOCAL_NOTES);
    if (n > v->nnotes) n = v->nnotes;
    if (n > VOCAL_NOTES) n = VOCAL_NOTES;
    char voice[32];
    if (v->style == VS_CLEAR) {
        const ClearSinger *cs = &CLEAR_SINGERS[v->singer >= 0 && v->singer < NCLEAR_SINGERS ? v->singer : 0];
        snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], cs->variant);
    } else snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0][1], v->high ? "f3" : "m3");
    signed char stress[VOCAL_NOTES];
    vocal_stress((const char (*)[40])syl, word_of, n, voice, stress);
    int i = 0;
    while (i < n) {
        int j = i;
        while (j + 1 < n && rest[j + 1] == 0) j++;
        int ci = chord_at(project, v->notes[j].start);
        if (ci >= 0) {
            int tones[6], nt = chord_voice(&project->chords[ci], NULL, 0, v->notes[j].note - 12, v->notes[j].note + 12, tones);
            int best = v->notes[j].note, bd = 99;
            for (int k = 0; k < nt; k++) {
                int d = abs(tones[k] - v->notes[j].note);
                if (d < bd) { bd = d; best = tones[k]; }
            }
            if (bd <= 4) v->notes[j].note = best;
        }
        for (int q = i; q < j; q++) {
            if (stress[q] > 0 && q + 1 < n && v->notes[q].note < v->notes[q + 1].note)
                v->notes[q].note += 1;                 /* a little stress lift */
        }
        i = j + 1;
    }
    return n;
}

/* Stage 2: one WORLD pass over the whole line.  The C side only supplies the pitch track: one
 * frequency for every 5 ms output frame, from the notes and the drawn pitch curve.  The bridge
 * keeps the source's voiced/unvoiced mask, so consonants stay consonants and vowels are the only
 * part that is stretched. */
static void world_pitch_track(const VocalSpec *v, double first, double spb, long hop, int out_frames, double *f0)
{
    double base = v->a4 > 0 ? v->a4 : 440.0;
    double vib = v->vibrato * 0.6;
    for (int j = 0; j < out_frames; j++) {
        double beat = first + (double)j * hop / SR / spb;
        int cur = 0;
        for (int i = 0; i < v->nnotes; i++)
            if (v->notes[i].start <= beat + 1e-9) cur = i;
        const VocalNote *cn = &v->notes[cur];
        double semis = vocal_bend_at(v, beat);
        double sec = (beat - cn->start) * spb;
        int in_note = beat >= cn->start - 1e-9 && beat < cn->start + cn->len - 1e-9;
        if (in_note && sec > 0.18)
            semis += vib * sin(2 * PI * 5.5 * (sec - 0.18)) * fmin(1, (sec - 0.18) / 0.3);
        if (cur > 0 && in_note) {                /* joined notes glide as they do in the PSOLA path */
            const VocalNote *pv = &v->notes[cur - 1];
            double gap = cn->start - (pv->start + pv->len);
            if (gap > -0.01 && gap < 0.15 && sec < 0.06) {
                double from = base * pow(2.0, (pv->note - 69) / 12.0);
                double to = base * pow(2.0, (cn->note - 69) / 12.0);
                semis += 12 * log2(from / to) * (1 - sec / 0.06);
            }
        }
        double hz = base * pow(2.0, (cn->note - 69 + semis) / 12.0);
        if (hz < 20) hz = 20;
        if (hz > SR * 0.5 - 1) hz = SR * 0.5 - 1;
        f0[j] = hz;
    }
}

/* Returns 0 if it filled the line, -1 to let render_vocal fall back to the PSOLA/eSpeak path. */
static int add_world_line(const Spoken *whole, const VocalSpec *v, long total, float *out)
{
    double bpm = v->bpm > 0 ? v->bpm : 120, spb = 60.0 / bpm;
    double first = v->notes[0].start, end = first;
    for (int i = 0; i < v->nnotes; i++)
        end = fmax(end, v->notes[i].start + v->notes[i].len);
    long at0 = lround(first * spb * SR);
    long span = lround((end - first) * spb * SR);
    if (at0 < 0) at0 = 0;
    if (at0 >= total || span < 2) return -1;
    if (span > total - at0) span = total - at0;
    long hop = (long)SR * 5 / 1000;
    if (hop < 1) return -1;
    int out_frames = (int)((span + hop - 1) / hop + 1);
    if (out_frames < 2 || whole->n <= 0 || whole->n > 100000000) return -1;

    double *target = malloc((size_t)out_frames * sizeof *target);
    if (!target) return -1;
    world_pitch_track(v, first, spb, hop, out_frames, target);
    float *mono = NULL;
    int ylen = world_sing(whole->data, (int)whole->n, whole->rate, target, out_frames, &mono);
    free(target);
    if (ylen <= 0 || !mono) {
        free(mono);
        return -1;
    }

    long head = SR / 200, tail = SR / 100;       /* soft 5 ms in, 10 ms out */
    if (head < 1) head = 1;
    if (tail < 1) tail = 1;
    double step = (double)whole->rate / SR;
    for (long i = 0; i < span; i++) {
        double pos = (double)i * step;
        long k = (long)pos;
        double fr = pos - k;
        double val;
        if (k < 0) val = 0;
        else if (k + 2 >= ylen) val = mono[k < ylen ? k : ylen - 1];
        else {
            double p0 = mono[k - 1], p1 = mono[k], p2 = mono[k + 1], p3 = mono[k + 2];
            val = p1 + 0.5 * fr * (p2 - p0 + fr * (2 * p0 - 5 * p1 + 4 * p2 - p3 +
                  fr * (3 * (p1 - p2) + p3 - p0)));
        }
        double env = 1;
        if (i < head) env = (double)i / head;
        if (span - i < tail) env = fmin(env, (double)(span - i) / tail);
        out[2 * (at0 + i)] += (float)(val * env);
        out[2 * (at0 + i) + 1] += (float)(val * env);
    }
    free(mono);
    return 0;
}

#define NATURAL_FORMANT 1.20
#define NATURAL_PIPER_FORMANT 1.10    /* eSpeak f3's formants sit low against the sung pitch; 1.2 tested */

/* Stretch each frame's spectral envelope/aperiodicity along frequency: new[k] = old[k/fw]. */
static void natural_formant(double *sp, double *ap, int frames, int bins, double fw)
{
    if (fabs(fw - 1) < 1e-6) return;
    double *rs = malloc((size_t)bins * sizeof *rs), *ra = malloc((size_t)bins * sizeof *ra);
    if (!rs || !ra) { free(rs); free(ra); return; }
    for (int f = 0; f < frames; f++) {
        for (int k = 0; k < bins; k++) {
            double src = k / fw;
            int i = (int)src;
            double fr = src - i;
            if (i >= bins - 1) { rs[k] = sp[(size_t)f * bins + bins - 1]; ra[k] = ap[(size_t)f * bins + bins - 1]; }
            else if (i < 0) { rs[k] = sp[(size_t)f * bins]; ra[k] = ap[(size_t)f * bins]; }
            else {
                rs[k] = sp[(size_t)f * bins + i] * (1 - fr) + sp[(size_t)f * bins + i + 1] * fr;
                ra[k] = ap[(size_t)f * bins + i] * (1 - fr) + ap[(size_t)f * bins + i + 1] * fr;
            }
        }
        memcpy(sp + (size_t)f * bins, rs, (size_t)bins * sizeof *rs);
        memcpy(ap + (size_t)f * bins, ra, (size_t)bins * sizeof *ra);
    }
    free(rs); free(ra);
}

/* The Natural singer: the wsing.py prototype ported to C.  One eSpeak word per word, WORLD
 * harvest/cheaptrick/d4c, split the word at its energy dips, keep consonants natural, repeat/skip
 * the vowel to fill the note, put the vowel on the beat, and synthesize the whole song at once. */
typedef struct { WorldFrames base, view; int na, nb; int note, line, own; } NSeg;

static double nframe_energy(const WorldFrames *w, int f)
{
    double e = 0;
    for (int b = 0; b < w->bins; b++) e += w->sp[(size_t)f * w->bins + b];
    return sqrt(e / w->bins);
}

static int nsplit(const double *e, int n, int want, int *cuts)
{
    if (want <= 0) return -1;
    cuts[want] = n;
    if (want == 1) return 0;
    double *s = malloc((size_t)n * sizeof *s);
    int *pk = malloc((size_t)n * sizeof *pk);
    if (!s || !pk) { free(s); free(pk); return -1; }
    const double hann[9] = {0.0043,0.0345,0.1179,0.2380,0.3107,0.2380,0.1179,0.0345,0.0043};
    for (int i = 0; i < n; i++) {
        double v = 0;
        for (int k = -4; k <= 4; k++) if (i + k >= 0 && i + k < n) v += e[i + k] * hann[k + 4];
        s[i] = v;
    }
    int np = 0;
    for (int i = 1; i + 1 < n; i++) if (s[i] >= s[i - 1] && s[i] > s[i + 1]) pk[np++] = i;
    for (int i = 0; i < np; i++) for (int j = i + 1; j < np; j++) if (s[pk[j]] > s[pk[i]]) { int t = pk[i]; pk[i] = pk[j]; pk[j] = t; }
    int keep[VOCAL_NOTES], nk = 0;
    for (int i = 0; i < np && nk < want; i++) {
        int ok = 1;
        for (int j = 0; j < nk; j++) if (abs(pk[i] - keep[j]) <= 12) ok = 0;
        if (ok) keep[nk++] = pk[i];
    }
    if (nk < want) {
        for (int k = 1; k < want; k++) cuts[k] = n * k / want;
        free(s); free(pk); return 0;
    }
    for (int i = 0; i < nk; i++) for (int j = i + 1; j < nk; j++) if (keep[j] < keep[i]) { int t = keep[i]; keep[i] = keep[j]; keep[j] = t; }
    for (int k = 1; k < want; k++) {
        int a = keep[k - 1], b = keep[k], best = a;
        for (int i = a; i < b; i++) if (s[i] < s[best]) best = i;
        cuts[k] = best;
    }
    cuts[want] = n;
    free(s); free(pk); return 0;
}

static void nnucleus(const double *f0, const double *e, int n, int *a, int *b)
{
    double mx = 0;
    for (int i = 0; i < n; i++) mx = fmax(mx, e[i]);
    int p = -1;
    for (int i = 0; i < n; i++)
        if (f0[i] > 0 && e[i] > mx * 0.5 && (p < 0 || e[i] > e[p])) p = i;
    if (p < 0) { *a = n / 3; *b = fmax(*a + 1, 2 * n / 3); return; }
    *a = *b = p;
    while (*a > 0 && f0[*a - 1] > 0 && e[*a - 1] > mx * 0.5) (*a)--;
    while (*b < n && f0[*b] > 0 && e[*b] > mx * 0.5) (*b)++;
}

static float *natural_render(const VocalSpec *v, long *frames, char *err, size_t errlen)
{
    char syl[VOCAL_NOTES][40];
    int rest[VOCAL_NOTES], word_of[VOCAL_NOTES];
    int n = vocal_parse(v->words, syl, rest, word_of, VOCAL_NOTES);
    if (n <= 0 || v->nnotes <= 0) { snprintf(err, errlen, "no words to sing"); return NULL; }
    if (n > v->nnotes) n = v->nnotes;
    if (n > VOCAL_NOTES) n = VOCAL_NOTES;
    int lang = v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0;
    char voice[32];
    snprintf(voice, sizeof voice, "%s+f3", VOCAL_LANGS[lang][1]);
    NSeg segs[VOCAL_NOTES];
    memset(segs, 0, sizeof segs);
    int ns = 0;
    double bpm = v->bpm > 0 ? v->bpm : 120, spb = 60.0 / bpm;
    char pwhy[300];
    int piper_on = piper_program[0] && piper_voice[0] && piper_status(pwhy, sizeof pwhy) == 1;
    int line = 0;
    for (int i = 0; i < n;) {
        int j = i, count = 1;
        while (j + 1 < n && word_of[j + 1] == word_of[i]) { j++; count++; }
        if (rest[i] > 0) line++;
        char word[256] = "";
        size_t wl = 0;
        for (int q = i; q <= j; q++) {
            size_t l = strlen(syl[q]);
            if (wl + l + 1 >= sizeof word) break;
            memcpy(word + wl, syl[q], l); wl += l; word[wl] = 0;
        }
        const Spoken *sp = speak_at(word, voice, -1, 130, 0.0, 1, 0, 1, err, errlen);
        if (!sp) { for (int q = 0; q < ns; q++) if (segs[q].own) world_frames_free(&segs[q].base); return NULL; }
        WorldFrames w;
        memset(&w, 0, sizeof w);
        if (world_analyze(sp->data, (int)sp->n, sp->rate, &w) != 0) {
            snprintf(err, errlen, "WORLD could not analyse \"%s\"", word);
            for (int q = 0; q < ns; q++) if (segs[q].own) world_frames_free(&segs[q].base);
            return NULL;
        }
        int fr = w.frames;
        double *e = malloc((size_t)fr * sizeof *e);
        for (int f = 0; f < fr; f++) e[f] = nframe_energy(&w, f);
        double mx = 0;
        for (int f = 0; f < fr; f++) mx = fmax(mx, e[f]);
        int a = 0, b = fr;
        while (a < fr && e[a] <= mx * 0.03) a++;
        while (b > a && e[b - 1] <= mx * 0.03) b--;
        if (b - a < 8) { a = 0; b = fr; }
        WorldFrames view = w;
        view.f0 = w.f0 + a;
        view.sp = w.sp + (size_t)a * w.bins;
        view.ap = w.ap + (size_t)a * w.bins;
        view.frames = b - a;
        int cuts[VOCAL_NOTES + 1];
        cuts[0] = 0;
        if (nsplit(e + a, view.frames, count, cuts) != 0) {
            free(e); world_frames_free(&w);
            for (int q = 0; q < ns; q++) if (segs[q].own) world_frames_free(&segs[q].base);
            snprintf(err, errlen, "out of memory"); return NULL;
        }
        /* Every syllable needs real WORLD frames; one bad cut is worse than an uneven split. */
        for (int k = 1; k < count; k++) if (cuts[k] - cuts[k - 1] < 8) cuts[k] = cuts[k - 1] + 8;
        if (cuts[count] < cuts[count - 1] + 8) cuts[count - 1] = fmax(0, cuts[count] - 8);
        int take = count;
        if (i + take > n) take = n - i;

        for (int k = 0; k < take; k++) {
            NSeg *sg = &segs[ns];
            sg->base = w;
            sg->own = k == 0;
            sg->view = view;
            int aa = cuts[k], bb = cuts[k + 1];
            if (bb > view.frames) bb = view.frames;
            sg->view.f0 = view.f0 + aa;
            sg->view.sp = view.sp + (size_t)aa * view.bins;
            sg->view.ap = view.ap + (size_t)aa * view.bins;
            sg->view.frames = bb - aa;
            double *ee = malloc((size_t)sg->view.frames * sizeof *ee);
            for (int f = 0; f < sg->view.frames; f++) ee[f] = nframe_energy(&sg->view, f);
            nnucleus(sg->view.f0, ee, sg->view.frames, &sg->na, &sg->nb);

            free(ee);
            sg->note = i + k;
            sg->line = line;
            ns++;
        }
        free(e);
        i += count;
    }
    vocal_natural_min_frames = 1 << 30;
    for (int q = 0; q < ns; q++) if (segs[q].view.frames < vocal_natural_min_frames) vocal_natural_min_frames = segs[q].view.frames;
    int rate = segs[0].view.rate, bins = segs[0].view.bins, fft = segs[0].view.fft_size;
    double end = 0;
    for (int q = 0; q < n; q++) end = fmax(end, v->notes[q].start + v->notes[q].len);
    long total = (long)ceil((end * spb + 0.25) * 1000.0 / 5.0);
    if (total < 2) total = 2;
    double *f0 = calloc((size_t)total, sizeof *f0);
    double *sp = malloc((size_t)total * bins * sizeof *sp);
    double *ap = malloc((size_t)total * bins * sizeof *ap);
    if (!f0 || !sp || !ap) {
        free(f0); free(sp); free(ap);
        for (int q = 0; q < ns; q++) if (segs[q].own) world_frames_free(&segs[q].base);
        snprintf(err, errlen, "out of memory"); return NULL;
    }
    for (long f = 0; f < total * bins; f++) { sp[f] = 1e-12; ap[f] = 1; }
    double base = v->a4 > 0 ? v->a4 : 440.0;
    for (int q = 0; q < ns; q++) {
        NSeg *sg = &segs[q];
        const VocalNote *nt = &v->notes[sg->note];
        int on = (int)lround(nt->start * spb * 1000.0 / 5.0);
        int nxt = -1;
        for (int r = q + 1; r < ns; r++) if (segs[r].line == sg->line) { nxt = r; break; }
        int endf;
        if (nxt >= 0) {
            const VocalNote *nn = &v->notes[segs[nxt].note];
            endf = (int)lround(nn->start * spb * 1000.0 / 5.0) - segs[nxt].na;
        } else endf = (int)lround((nt->start + nt->len) * spb * 1000.0 / 5.0);
        int tail = sg->view.frames - sg->nb;
        int vow = endf - on - tail;
        if (vow < 4) { tail = endf - on - 4; if (tail < 0) tail = 0; vow = endf - on - tail; }
        if (vow < 1) continue;
        int pos = on - sg->na;
        if (piper_on && pos < 0) pos = 0;        /* keep Piper's first consonant */
        int cnt = sg->na + vow + tail;

        double hz = base * pow(2.0, (nt->note - 69) / 12.0);
        for (int k = 0; k < cnt; k++) {
            int src;
            if (k < sg->na) src = k;
            else if (k < sg->na + vow) src = sg->na + (int)lround((double)(k - sg->na) * (sg->nb - sg->na - 1) / (vow > 1 ? vow - 1 : 1));
            else src = sg->nb + (k - sg->na - vow);
            if (src < 0 || src >= sg->view.frames) continue;
            int dst = pos + k;
            if (dst < 0 || dst >= total) continue;
            memcpy(sp + (size_t)dst * bins, sg->view.sp + (size_t)src * bins, (size_t)bins * sizeof *sp);
            memcpy(ap + (size_t)dst * bins, sg->view.ap + (size_t)src * bins, (size_t)bins * sizeof *ap);
            if (sg->view.f0[src] > 0) {
                double tt = (double)(k - sg->na) * 5.0 / 1000.0;
                double vib = 1 + 0.018 * fmin(1, fmax(0, (tt - 0.3) / 0.3)) * sin(2 * PI * 5.5 * tt);
                f0[dst] = hz * vib;
            } else f0[dst] = 0;
        }
    }
    /* 75 ms log-domain glide over voiced frames */
    double *num = calloc((size_t)total, sizeof *num), *den = calloc((size_t)total, sizeof *den);
    const int K = 7;
    for (int k = -K; k <= K; k++) {
        double wgt = 0.5 + 0.5 * cos(PI * (k + K) / K);
        for (long f = 0; f < total; f++) {
            long g = f + k;
            if (g < 0 || g >= total) continue;
            if (f0[g] > 0) { num[f] += log(f0[g]) * wgt; den[f] += wgt; }
        }
    }
    for (long f = 0; f < total; f++) if (f0[f] > 0 && den[f] > 1e-9) f0[f] = exp(num[f] / den[f]);
    free(num); free(den);
    natural_formant(sp, ap, (int)total, bins, piper_on ? NATURAL_PIPER_FORMANT : NATURAL_FORMANT);
    float *mono = NULL;
    int got = world_synthesize(f0, (int)total, sp, ap, bins, fft, rate, &mono);
    for (int q = 0; q < ns; q++) if (segs[q].own) world_frames_free(&segs[q].base);
    free(f0); free(sp); free(ap);
    if (got <= 0 || !mono) { free(mono); snprintf(err, errlen, "WORLD synthesis failed"); return NULL; }
    long want = (long)((end * spb + 0.25) * SR);
    float *out = calloc((size_t)want * 2, sizeof *out);
    if (!out) { free(mono); return NULL; }
    double step = (double)rate / SR;
    for (long i = 0; i < want; i++) {
        double pos = i * step;
        long k = (long)pos;
        double fr = pos - k;
        double v;
        if (k < 1 || k + 2 >= got) v = (k >= 0 && k < got) ? mono[k] : 0;
        else v = mono[k] + 0.5 * fr * (mono[k + 1] - mono[k - 1] +
                 fr * (2 * mono[k - 1] - 5 * mono[k] + 4 * mono[k + 1] - mono[k + 2]));
        out[2 * i] = out[2 * i + 1] = (float)v;
    }
    free(mono);
    double pk = 0;
    for (long i = 0; i < want * 2; i++) pk = fmax(pk, fabs(out[i]));
    if (pk > 1e-9) for (long i = 0; i < want * 2; i++) out[i] *= 0.8 / pk;
    *frames = want;
    return out;
}

/* Whole-word Natural: one WORLD pass per spoken word, placed from its first note's start to its
 * last note's end, with the note pitch track.  Keeps a word's consonants together and its onset
 * at the note, with no splitting. */
static __attribute__((unused)) float *natural_words(const VocalSpec *v, long *frames, char *err, size_t errlen)
{
    char syl[VOCAL_NOTES][40];
    int rest[VOCAL_NOTES], word_of[VOCAL_NOTES];
    int n = vocal_parse(v->words, syl, rest, word_of, VOCAL_NOTES);
    if (n <= 0 || v->nnotes <= 0) return NULL;
    if (n > v->nnotes) n = v->nnotes;
    int lang = v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0;
    char voice[32];
    snprintf(voice, sizeof voice, "%s+f3", VOCAL_LANGS[lang][1]);
    double bpm = v->bpm > 0 ? v->bpm : 120, spb = 60.0 / bpm;
    double end = 0;
    for (int q = 0; q < n; q++) end = fmax(end, v->notes[q].start + v->notes[q].len);
    long total = (long)((end * spb + 0.25) * SR);
    float *out = calloc((size_t)total * 2, sizeof *out);
    if (!out) return NULL;
    for (int i = 0; i < n;) {
        int j = i, count = 1;
        while (j + 1 < n && word_of[j + 1] == word_of[i]) { j++; count++; }
        char word[256] = "";
        size_t wl = 0;
        for (int q = i; q <= j; q++) {
            size_t l = strlen(syl[q]);
            if (wl + l + 1 >= sizeof word) break;
            memcpy(word + wl, syl[q], l); wl += l; word[wl] = 0;
        }
        (void)count;
        const Spoken *s = speak_at(word, voice, -1, 130, 0.02, 1, 0, 1, err, errlen);
        if (!s) continue;
        double on = v->notes[i].start, off = v->notes[j].start + v->notes[j].len;
        long oframes = (long)lround((off - on) * spb * 1000.0 / 5.0);
        if (oframes < 4) oframes = 4;
        double *target = malloc((size_t)oframes * sizeof *target);
        if (!target) continue;
        world_pitch_track(v, on, spb, (long)(SR * 5 / 1000), (int)oframes, target);
        float *mono = NULL;
        int got = world_sing(s->data, (int)s->n, s->rate, target, (int)oframes, &mono);
        free(target);
        if (got <= 0 || !mono) { free(mono); continue; }
        long at = (long)lround(on * spb * SR);
        double step = (double)s->rate / SR;
        for (long k = 0; k < got; k++) {
            long dst = at + (long)(k / step);
            if (dst < 0 || dst >= total) continue;
            out[2 * dst] += (float)mono[k];
            out[2 * dst + 1] += (float)mono[k];
        }
        free(mono);
        i += count;
    }
    double pk = 0;
    for (long k = 0; k < total * 2; k++) pk = fmax(pk, fabs(out[k]));
    if (pk > 1e-9) for (long k = 0; k < total * 2; k++) out[k] *= (float)(0.8 / pk);
    *frames = total;
    return out;
}

float *render_vocal(const VocalSpec *v, long *frames, char *err, size_t errlen)
{
    if (v->style == VS_NATURAL) piper_prepare_note();
    else piper_note_clear();
    char syl[VOCAL_NOTES][40];
    int word_of[VOCAL_NOTES], n = vocal_parse(v->words, syl, NULL, word_of, VOCAL_NOTES);
    if (n == 0) {
        snprintf(err, errlen, "no words to sing");
        return NULL;
    }
    if (v->nnotes == 0) {
        snprintf(err, errlen, "no notes to sing on");
        return NULL;
    }
    if (n > v->nnotes) n = v->nnotes;
    if (v->style == VS_NATURAL) {
        float *nword = natural_render(v, frames, err, errlen);
        if (nword) return nword;
        fprintf(stderr, "NATFAIL %s\n", err);
        int lang0 = v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0;
        char nvoice[32], phrase[1024];
        snprintf(nvoice, sizeof nvoice, "%s+f3", VOCAL_LANGS[lang0][1]);
        line_text(v, phrase, sizeof phrase);
        const Spoken *whole = speak_piper(phrase, nvoice, -1, err, errlen);
        double e0 = 0;
        for (int q = 0; q < v->nnotes; q++) e0 = fmax(e0, v->notes[q].start + v->notes[q].len);
        long t0 = (long)((e0 * (60.0 / (v->bpm > 0 ? v->bpm : 120)) + 0.25) * SR);
        if (t0 < 16) t0 = 16;
        float *nw = calloc((size_t)t0 * 2, sizeof *nw);
        if (whole && nw && add_world_line(whole, v, t0, nw) == 0) {
            double pk = 0;
            for (long i = 0; i < t0 * 2; i++) pk = fmax(pk, fabs(nw[i]));
            if (pk > 1e-9) for (long i = 0; i < t0 * 2; i++) nw[i] *= (float)(0.8 / pk);
            *frames = t0;
            return nw;
        }
        free(nw);
        return natural_render(v, frames, err, errlen);
    }
    double bpm = v->bpm > 0 ? v->bpm : 120, spb = 60.0 / bpm;
    double end = 0;
    for (int i = 0; i < n; i++) end = fmax(end, v->notes[i].start + v->notes[i].len);
    long total = (long)((end * spb + 0.25) * SR);
    float *out = calloc((size_t)total * 2, sizeof(float));
    if (!out) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    int lang = v->lang >= 0 && v->lang < NVOCAL_LANGS ? v->lang : 0;
    char voice[32];
    int clear = v->style == VS_CLEAR;
    /* A and B are off for Clear: A's consonant pre-roll doubles/overlaps the previous Clear
     * syllable, and even B's level shifts cost the Clear words in listening tests.  E still
     * generates their rhythm; D's same-word crossfade is safe. */
    int proto = clear ? (vocal_proto & ~(VOCAL_A | VOCAL_B | VOCAL_D)) : vocal_proto;
    const ClearSinger *cs = &CLEAR_SINGERS[v->singer >= 0 && v->singer < NCLEAR_SINGERS ? v->singer : 0];
    if (clear) snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[lang][1], cs->variant);
    else snprintf(voice, sizeof voice, "%s+%s", VOCAL_LANGS[lang][1], v->high ? "f3" : "m3");
    signed char stress[VOCAL_NOTES];
    memset(stress, 0, sizeof stress);
    if (proto & VOCAL_B) vocal_stress((const char (*)[40])syl, word_of, n, voice, stress);
    Spoken *pieces = NULL;
    int world_line = clear && (vocal_proto & VOCAL_WORLD);
    if (!world_line && (vocal_proto & VOCAL_W)) pieces = speak_line_parts(v, n, syl, voice, err, errlen);
    int world_done = 0;
    if (world_line) {                            /* Stage 2: one WORLD pass for the whole phrase */
        char phrase[1024];
        line_text(v, phrase, sizeof phrase);
        const Spoken *whole = speak(phrase, voice, -1, err, errlen);
        if (whole && add_world_line(whole, v, total, out) == 0) world_done = 1;
        else if (vocal_proto & VOCAL_W) pieces = speak_line_parts(v, n, syl, voice, err, errlen);
    }
    uint32_t rng = 0x1234567u;
    long prev_end = 0;
    if (!world_done) for (int i = 0; i < n; i++) {
        const VocalNote *cn = &v->notes[i];
        double hz = (v->a4 > 0 ? v->a4 : 440.0) * pow(2.0, (cn->note - 69) / 12.0);
        const Spoken *s = pieces ? &pieces[i] :
            speak(syl[i], voice, clear ? pitch_for(voice, hz) : -1, err, errlen);
        if (!s) {
            if (pieces) { for (int q = 0; q < n; q++) free(pieces[q].data); free(pieces); }
            free(out);
            return NULL;
        }
        const VocalNote *nt = &v->notes[i];
        long at = (long)(nt->start * spb * SR), len = (long)(nt->len * spb * SR);
        Analysis a;
        memset(&a, 0, sizeof a);
        if (analyse(s, &a) != 0) {
            free(a.env);
            free(a.uv);
            free(out);
            snprintf(err, errlen, "out of memory");
            return NULL;
        }
        double gain = stress[i] > 0 ? 1.08 : stress[i] < 0 ? 0.95 : 1.0;   /* B: a subtle stress */
        double vscale = 1.0;                                             /* B: level only; vowel retime hurt words */
        int join_prev = 0, join_next = 0;
        if (proto & VOCAL_D) {                   /* D: legato only inside one word */
            join_prev = i > 0 && word_of[i] == word_of[i - 1] &&
                        fabs(v->notes[i - 1].start + v->notes[i - 1].len - nt->start) < 0.01;
            join_next = i + 1 < n && word_of[i + 1] == word_of[i] &&
                        fabs(nt->start + nt->len - v->notes[i + 1].start) < 0.01;
        }
        if (clear && (vocal_proto & VOCAL_S)) {  /* 1b: a line is one phrase */
            join_prev = i > 0 && fabs(v->notes[i - 1].start + v->notes[i - 1].len - nt->start) < 0.01;
            join_next = i + 1 < n && fabs(nt->start + nt->len - v->notes[i + 1].start) < 0.01;
        }
        long lead = 0;
        if (proto & VOCAL_A) {                   /* the vowel lands on the beat; the consonant comes early */
            lead = (long)(a.v0 * HOP_S * SR);
            long max_lead = SR * 120 / 1000, room = at - prev_end;
            if (room < 0) room = 0;
            if (lead > max_lead) lead = max_lead;
            if (lead > room) lead = room;
        }
        if (clear) {
            double gap = cn->start - (v->notes[i - 1 >= 0 ? i - 1 : 0].start + v->notes[i - 1 >= 0 ? i - 1 : 0].len);
            int cprev = i > 0 && gap > -0.01 && gap < 0.15 ? v->notes[i - 1].note : 0;   /* joined notes glide */
            sing_clear(s, v, cn->note, cprev, at - lead, len, out, total, gain, vscale, join_prev, join_next);
            prev_end = at + len;
            free(a.env);
            free(a.uv);
            continue;
        }
        int prev = i > 0 && fabs(v->notes[i - 1].start + v->notes[i - 1].len - nt->start) < 0.01 ? v->notes[i - 1].note : 0;
        sing(&a, v, nt->note, prev, at - lead, len, out, total, &rng, gain, vscale, join_prev, join_next);
        prev_end = at + len;
        free(a.env);
        free(a.uv);
    }
    if (pieces) { for (int q = 0; q < n; q++) free(pieces[q].data); free(pieces); }
    float pk = 0;
    for (long i = 0; i < 2 * total; i++) pk = fmaxf(pk, fabsf(out[i]));
    if (pk > 1e-9f) {
        float g = (float)(0.8 * (v->volume > 0 ? fmin(1, v->volume) : 0.8) / pk);
        for (long i = 0; i < 2 * total; i++) out[i] *= g;
    }
    *frames = total;
    return out;
}

int vocal_resing(Project *p)
{
    int done = 0;
    for (int i = 0; i < p->nsamples; i++) {
        Sample *s = &p->samples[i];
        if (!s->vocal) continue;
        char err[200] = "";
        long n = 0;
        if (vocal_proto & VOCAL_E) vocal_rhythm(&s->voc, vocal_feel);
        vocal_tune(&s->voc, p);
        float *d = render_vocal(&s->voc, &n, err, sizeof err);
        if (!d) continue;
        free(s->data);
        s->data = d;
        s->frames = n;
        free(s->peak_min);
        free(s->peak_max);
        s->peak_min = s->peak_max = NULL;
        s->npeaks = 0;
        done++;
    }
    return done;
}

int sample_generate_vocal(Project *p, const VocalSpec *v, const char *name, char *err, size_t errlen)
{
    long n = 0;
    float *d = render_vocal(v, &n, err, errlen);
    if (!d) {                                    /* keep the recipe, as silence of the right length */
        double end = 0;
        for (int i = 0; i < v->nnotes; i++) end = fmax(end, v->notes[i].start + v->notes[i].len);
        n = (long)((end * 60.0 / (v->bpm > 0 ? v->bpm : 120) + 0.25) * SR);
        if (n < 16) n = 16;
        d = calloc((size_t)n * 2, sizeof(float));
        if (!d) return -1;
    }
    int idx = sample_add(p, name, d, n);
    if (idx >= 0) {
        p->samples[idx].vocal = 1;
        p->samples[idx].voc = *v;
    }
    return idx;
}
