/* SPDX-License-Identifier: MIT */
/* tinydaw: heartbeat/watchdog, memory autosave writer, hung marker, and the crash emergency save. */
#ifndef RECOVERY_H
#define RECOVERY_H
#include <stddef.h>
#include <stdint.h>

void recovery_init(void);
void recovery_shutdown(void);
int recovery_startup(void);                 /* 1 if a hung marker was waiting */
void recovery_main_heartbeat(void);
void recovery_audio_heartbeat(void);
void recovery_set_activity(const char *what);
void recovery_pause(const char *what);
void recovery_resume(void);
void recovery_submit_autosave(unsigned char *buf, size_t len, unsigned gen);
int recovery_take_autosave_error(void);
int recovery_atomic_write(const char *path, const unsigned char *data, size_t len);
const char *recovery_autosave_file(void);
const char *recovery_emergency_file(void);
void recovery_install_crash_handler(void);
void recovery_use_paths(const char *autosave, const char *emergency, const char *hung);
void recovery_set_latest(const unsigned char *buf, size_t len);
void recovery_test_crash(void);
int recovery_test_watchdog(uint32_t now, uint32_t main_hb, int paused, uint32_t since);
#endif
