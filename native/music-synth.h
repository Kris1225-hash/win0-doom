#ifndef MUSIC_SYNTH_H
#define MUSIC_SYNTH_H

/*
 * Software music synthesizer for the win0 doom native client.
 *
 * PureDOOM decodes MUS lump data into packed MIDI events (I_TickSong,
 * exposed as doom_tick_midi()): one event per call, with the score's
 * delay bytes counted in 140 Hz ticks. Nothing in the client consumed
 * those events, so the soundtrack was silent while sound effects worked.
 * This synth takes the events and renders interleaved stereo S16LE
 * frames at MUSIC_SYNTH_SAMPLE_RATE so the client can mix them with the
 * PureDOOM sound-effect block and submit one PCM block to the driver's
 * SB16 ring, exactly like the sound-effect path.
 *
 * Event encoding (PureDOOM i_sound.c I_TickSong):
 *   0x80|ch | note<<8               note off
 *   0x90|ch | note<<8 | vel<<16     note on (vel 0 means note off)
 *   0xB0|ch | cc<<8 | value<<16     channel message; cc numbers below
 *   0xC0|ch | program<<8            program change
 *   0xE0|ch | lsb<<8 | msb<<16      pitch bend (best effort, see .c)
 *
 * Channel numbers arrive after PureDOOM's MUS->GM swap, so channel 9
 * carries percussion. The synth is deliberately approximate: two-operator
 * FM with a decaying index for melodic voices, noise/sine classes for
 * drums, one-pole releases. It is not an OPL2/OPL3 emulator; see NEXT.md
 * for what was rejected and why.
 *
 * The implementation uses no platform headers and no libm (the client
 * links against nothing but ntdll and its own tiny CRT), so the same
 * translation unit compiles into the Windows client and into the host
 * test binary (native/build-music-synth-test.sh).
 */

#define MUSIC_SYNTH_SAMPLE_RATE 11025UL

/* Reset all voices and channels to their power-on state. */
void music_synth_init(void);

/* Consume one packed MIDI event (see the encoding above). 0 is a no-op. */
void music_synth_event(unsigned long event);

/*
 * Render frame_count interleaved stereo S16LE frames into stereo_frames.
 * Music is additive: the caller mixes the result with the sound-effect
 * block. Voices that finish their release are freed inside this call.
 */
void music_synth_render(short *stereo_frames, int frame_count);

/* Kill every voice immediately and reset channel state (panic button). */
void music_synth_all_off(void);

/* Diagnostics for tests and logging. */
int music_synth_active_voices(void);
unsigned long music_synth_events_seen(void);

#endif /* MUSIC_SYNTH_H */
