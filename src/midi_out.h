/* SPDX-License-Identifier: MIT */
/* tinydaw: MIDI output to an ALSA sequencer or winmm port. */
#ifndef MIDI_OUT_H
#define MIDI_OUT_H

#define MIDI_OUT_MAX_PORTS 64

int midi_out_start(void);              /* create the output port and sender thread; 0 = ready */
void midi_out_stop(void);              /* all notes off, then stop */
const char *midi_out_error(void);
int midi_out_ports(char names[][64], int max);   /* destination ports, for the picker */
int midi_out_has_port(const char *name);
void midi_out_note(const char *port, int channel, int note, int velocity, int on, double offset_sec);
void midi_out_all_notes_off(void);
void midi_out_set_clock(int on);
void midi_out_set_bpm(double bpm);
void midi_out_set_transport(int playing);
void midi_out_begin_block(long frame);  /* audio callback: the block's frame and wall-clock origin */
void midi_out_note_frame(const char *port, int channel, int note, int velocity, int on, long frame);
void midi_out_set_live(int live);       /* 0 turns all sending off (tests) */
int midi_out_live(void);

/* tests: these are the producer/consumer boundary, without a real port */
void midi_out_test_clear(void);
int midi_out_test_take(int *kind, char *port, int *channel, int *note, int *velocity, double *at);
#endif
