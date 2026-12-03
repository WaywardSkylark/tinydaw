/* SPDX-License-Identifier: MIT */
/* tinydaw: checking every host<->plugin call against docs/plugin-contract.md (a debug build: make TRACE=1).
 * TR() goes before a call into a plugin, TR_IN() at the top of a call into tinydaw. Each call is logged
 * (lock-free, so the audio thread can log too) and checked: on the right thread, in the right state. */
#ifndef PLUG_TRACE_H
#define PLUG_TRACE_H

enum {                          /* threads a call may come on */
    T_MAIN = 1, T_AUDIO = 2, T_ANY = 3,
    T_FLUSH = 4,                /* clap params.flush: the audio thread while active, else the main thread */
    T_NOT_AUDIO = 8,            /* thread-safe, but not the audio thread */
};
enum {                          /* states it needs (zero: any) */
    S_ACTIVE = 1, S_INACTIVE = 2, S_PROC = 4, S_NOT_PROC = 8, S_SETUP = 16,
};

#ifdef PLUG_TRACE
struct PlugInst;
void plug_trace(struct PlugInst *pi, const char *fn, int into_tinydaw, int threads, int states);
#define TR(pi, fn, threads, states) plug_trace((pi), (fn), 0, (threads), (states))
#define TR_IN(pi, fn, threads) plug_trace((pi), (fn), 1, (threads), 0)
#else
#define TR(pi, fn, threads, states) ((void)(pi))
#define TR_IN(pi, fn, threads) ((void)(pi))
#endif

#endif
