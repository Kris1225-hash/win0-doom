/*
 * Host-side tests for native/music-synth.c (Linux/gcc; the synth itself is
 * platform-free, so the same translation unit runs here and inside the
 * Windows client). Build and run with native/build-music-synth-test.sh.
 *
 * The tests check what the VM evidence cannot isolate: exact pitch per
 * note, attack/release envelopes, drum decay lengths, polyphony, and that
 * the panic paths free every voice. They also write listenable WAVs into
 * the build directory (A440 tone, drum pattern, a short arpeggio song with
 * vibrato) so a human can sanity-check the timbre.
 *
 * Frequency checks use Goertzel power at the expected frequency versus
 * deliberately off-harmonic controls; the FM sidebands make exact spectral
 * shape tests brittle, pitch presence does not.
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "music-synth.h"

#define SAMPLE_RATE ((int)MUSIC_SYNTH_SAMPLE_RATE)
#define MAX_FRAMES 11025 /* one second of stereo = 88 KB of statics, fine */

static int failures;

static void check(int condition, const char *test, const char *what,
                  const char *fmt, ...)
{
    va_list args;

    if (condition) {
        printf("PASS %s: %s\n", test, what);
        return;
    }
    ++failures;
    printf("FAIL %s: %s | ", test, what);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
}

/* --- event packing (mirrors PureDOOM I_TickSong output) --- */

static unsigned long ev_note_on(int channel, int note, int velocity)
{
    return (0x90UL | (unsigned)channel) | ((unsigned long)note << 8) |
        ((unsigned long)velocity << 16);
}

static unsigned long ev_note_off(int channel, int note)
{
    return (0x80UL | (unsigned)channel) | ((unsigned long)note << 8);
}

static unsigned long ev_cc(int channel, int controller, int value)
{
    return (0xB0UL | (unsigned)channel) | ((unsigned long)controller << 8) |
        ((unsigned long)value << 16);
}

static unsigned long ev_program(int channel, int program)
{
    return (0xC0UL | (unsigned)channel) | ((unsigned long)program << 8);
}

/* --- rendering helpers --- */

static short stereo[MAX_FRAMES * 2];

static void render(int frames)
{
    int done = 0;

    while (done < frames) {
        int chunk = frames - done;

        if (chunk > 512) {
            chunk = 512;
        }
        music_synth_render(stereo + done * 2, chunk);
        done += chunk;
    }
}

static int max_abs_range(const short *samples, int from, int to)
{
    int index;
    int peak = 0;

    for (index = from; index < to; ++index) {
        int value = samples[index] < 0 ? -samples[index] : samples[index];

        if (value > peak) {
            peak = value;
        }
    }
    return peak;
}

/* Goertzel power of the left channel at frequency hz over [from, to). */
static double goertzel_left(int from, int to, double hz)
{
    double coefficient = 2.0 * cos(2.0 * M_PI * hz / SAMPLE_RATE);
    double first = 0.0;
    double second = 0.0;
    int index;

    for (index = from; index < to; ++index) {
        double input = stereo[index * 2];
        double third = coefficient * second - first + input;

        first = second;
        second = third;
    }
    return second * second + first * first - coefficient * second * first;
}

static double note_hz(int note)
{
    return 440.0 * pow(2.0, (note - 69) / 12.0);
}

/* --- WAV output (host tests may use stdio) --- */

static void put_u32(FILE *file, unsigned value)
{
    fputc((int)(value & 0xff), file);
    fputc((int)((value >> 8) & 0xff), file);
    fputc((int)((value >> 16) & 0xff), file);
    fputc((int)((value >> 24) & 0xff), file);
}

static void write_wav(const char *path, const short *samples, int frames)
{
    FILE *file = fopen(path, "wb");
    unsigned data_bytes = (unsigned)(frames * 2 * 2);

    if (!file) {
        printf("note: could not write %s\n", path);
        return;
    }
    fwrite("RIFF", 1, 4, file);
    put_u32(file, 36 + data_bytes);
    fwrite("WAVE", 1, 4, file);
    fwrite("fmt ", 1, 4, file);
    put_u32(file, 16);
    put_u32(file, 1); /* PCM */
    put_u32(file, 2); /* channels */
    put_u32(file, SAMPLE_RATE);
    put_u32(file, (unsigned)(SAMPLE_RATE * 4));
    put_u32(file, 4);
    put_u32(file, 16);
    fwrite("data", 1, 4, file);
    put_u32(file, data_bytes);
    fwrite(samples, 2, (size_t)data_bytes / 2, file);
    fclose(file);
    printf("note: wrote %s (%.2f s)\n", path, frames / (double)SAMPLE_RATE);
}

/* --- tests --- */

static void test_pitch_and_envelope(const char *outdir)
{
    char path[256];
    static short saved[MAX_FRAMES * 2];
    int tone_frames = SAMPLE_RATE * 4 / 10;   /* 0.4 s sounding tone */
    int release_frames = SAMPLE_RATE / 2;     /* 0.5 s after note-off */
    int total_frames = tone_frames + release_frames;
    int steady_from = SAMPLE_RATE / 10;       /* 0.1 s: past the attack */
    double fundamental;
    double control_a;
    double control_b;
    double control_c;
    double control_d;
    double control_e;
    int peak;
    int attack_peak;
    int release_peak;

    music_synth_init();
    music_synth_event(ev_note_on(0, 69, 127));
    render(tone_frames);

    fundamental = goertzel_left(steady_from, tone_frames, note_hz(69));
    control_a = goertzel_left(steady_from, tone_frames, 220.0);
    control_b = goertzel_left(steady_from, tone_frames, 330.0);
    control_c = goertzel_left(steady_from, tone_frames, 550.0);
    control_d = goertzel_left(steady_from, tone_frames, 660.0);
    control_e = goertzel_left(steady_from, tone_frames, 1000.0);
    peak = max_abs_range(stereo, steady_from * 2, tone_frames * 2);
    attack_peak = max_abs_range(stereo, 0, SAMPLE_RATE / 1000); /* 1 ms */

    check(fundamental > 10.0 * control_a && fundamental > 10.0 * control_b &&
              fundamental > 10.0 * control_c && fundamental > 10.0 * control_d &&
              fundamental > 10.0 * control_e,
          "pitch", "A4 (440 Hz) dominates off-harmonic controls",
          "440=%.3g controls=%.3g/%.3g/%.3g/%.3g/%.3g",
          fundamental, control_a, control_b, control_c, control_d, control_e);
    check(peak > 3000, "pitch", "note reaches an audible level",
          "peak=%d", peak);
    check(attack_peak * 2 < peak, "envelope", "1 ms attack ramps up from zero",
          "attack_peak=%d steady_peak=%d", attack_peak, peak);

    /* keep the tone, then render the release over the scratch buffer */
    memcpy(saved, stereo, (size_t)tone_frames * 2 * sizeof(short));
    music_synth_event(ev_note_off(0, 69));
    render(release_frames);
    release_peak = max_abs_range(stereo,
        (release_frames - SAMPLE_RATE / 20) * 2, release_frames * 2);
    check(release_peak * 30 < peak, "envelope",
          "release fades to near silence within 500 ms",
          "release_peak=%d steady_peak=%d", release_peak, peak);

    /* splice tone + release for the listenable WAV */
    memcpy(saved + tone_frames * 2, stereo,
           (size_t)release_frames * 2 * sizeof(short));
    snprintf(path, sizeof(path), "%s/music-test-a440.wav", outdir);
    write_wav(path, saved, total_frames);
}

static void test_note_mapping(void)
{
    static const int notes[] = { 60, 64, 67, 76, 84 };
    int index;

    for (index = 0; index < (int)(sizeof(notes) / sizeof(notes[0])); ++index) {
        int note = notes[index];
        double hz = note_hz(note);
        double power;
        double control_low;
        double control_high;
        double control_fifth;

        music_synth_init();
        music_synth_event(ev_note_on(1, note, 110));
        render(SAMPLE_RATE * 3 / 10);
        power = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10, hz);
        control_low = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10,
                                    hz / 2.0);
        control_high = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10,
                                     hz * 2.0);
        control_fifth = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10,
                                      hz * 1.5);
        check(power > 8.0 * control_low && power > 8.0 * control_high &&
                  power > 8.0 * control_fifth,
              "mapping", "note 60-84 lands on its equal-tempered frequency",
              "note=%d hz=%.1f power=%.3g controls=%.3g/%.3g/%.3g",
              note, hz, power, control_low, control_high, control_fifth);
    }

    /* A program change must retune the timbre without moving the pitch. */
    {
        double power;
        double control;

        music_synth_init();
        music_synth_event(ev_program(0, 3)); /* ratio 3.0, index 12 */
        music_synth_event(ev_note_on(0, 69, 120));
        render(SAMPLE_RATE * 3 / 10);
        power = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10,
                              note_hz(69));
        control = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 3 / 10, 300.0);
        check(power > 8.0 * control, "mapping",
              "program change keeps the pitch at 440 Hz",
              "power=%.3g control=%.3g", power, control);
    }
}

static void test_polyphony(void)
{
    double c4 = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 4 / 10,
                              note_hz(60));
    double g4 = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 4 / 10,
                              note_hz(67));
    double off = goertzel_left(SAMPLE_RATE / 10, SAMPLE_RATE * 4 / 10, 300.0);

    music_synth_init();
    music_synth_event(ev_note_on(0, 60, 120));
    music_synth_event(ev_note_on(2, 67, 120));
    render(SAMPLE_RATE * 4 / 10);
    check(music_synth_active_voices() == 2, "polyphony", "two voices allocated",
          "active=%d", music_synth_active_voices());
    check(c4 > 8.0 * off && g4 > 8.0 * off, "polyphony",
          "both notes sound simultaneously over a 300 Hz control",
          "c4=%.3g g4=%.3g off=%.3g", c4, g4, off);
}

static void test_drums(const char *outdir)
{
    char path[256];
    int kick_peak;
    int kick_tail;
    int hat_peak;
    int hat_tail;
    int crash_peak;
    int crash_tail;
    int snare_peak;

    music_synth_init();
    music_synth_event(ev_note_on(9, 36, 127)); /* GM bass drum 1 */
    render(SAMPLE_RATE * 4 / 10);
    kick_peak = max_abs_range(stereo, 0, SAMPLE_RATE * 3 / 100);
    kick_tail = max_abs_range(stereo, SAMPLE_RATE * 3 / 10,
                              SAMPLE_RATE * 4 / 10);
    check(kick_peak > 2000, "drums", "kick hits hard",
          "peak=%d", kick_peak);
    check(kick_tail * 20 < kick_peak, "drums", "kick decays to silence in 400 ms",
          "tail=%d peak=%d", kick_tail, kick_peak);

    music_synth_init();
    music_synth_event(ev_note_on(9, 42, 127)); /* GM closed hi-hat */
    render(SAMPLE_RATE / 5);
    hat_peak = max_abs_range(stereo, 0, SAMPLE_RATE * 2 / 100);
    hat_tail = max_abs_range(stereo, SAMPLE_RATE * 15 / 100,
                             SAMPLE_RATE * 20 / 100);
    check(hat_tail * 20 < hat_peak, "drums", "hi-hat is short (~200 ms)",
          "tail=%d peak=%d", hat_tail, hat_peak);

    music_synth_init();
    music_synth_event(ev_note_on(9, 49, 127)); /* GM crash */
    render(SAMPLE_RATE * 4 / 10);
    crash_peak = max_abs_range(stereo, 0, SAMPLE_RATE * 2 / 100);
    crash_tail = max_abs_range(stereo, SAMPLE_RATE * 3 / 10,
                               SAMPLE_RATE * 4 / 10);
    check(crash_tail * 20 > crash_peak, "drums", "crash still rings at 400 ms",
          "tail=%d peak=%d", crash_tail, crash_peak);

    music_synth_init();
    music_synth_event(ev_note_on(9, 38, 127)); /* GM acoustic snare */
    render(SAMPLE_RATE * 3 / 10);
    snare_peak = max_abs_range(stereo, 0, SAMPLE_RATE * 2 / 100);
    check(snare_peak > 1500, "drums", "snare hits with tone+noise",
          "peak=%d", snare_peak);

    /* drum pattern WAV: kick on the beat, hat off the beat, 2 s at 140 BPM */
    {
        static short pattern[MAX_FRAMES * 2 * 2]; /* 2 s */
        int beat_frames = SAMPLE_RATE * 14 / 100; /* ~140 BPM eighth grid */
        int frame;

        music_synth_init();
        for (frame = 0; frame < beat_frames * 8; ++frame) {
            if (frame % beat_frames == 0) {
                music_synth_event(ev_note_on(9, 36, 127));
            }
            if (frame % beat_frames == beat_frames / 2) {
                music_synth_event(ev_note_on(9, 42, 110));
            }
            if (frame % (beat_frames * 2) == beat_frames) {
                music_synth_event(ev_note_on(9, 38, 120));
            }
            music_synth_render(pattern + frame * 2, 1);
        }
        snprintf(path, sizeof(path), "%s/music-test-drums.wav", outdir);
        write_wav(path, pattern, beat_frames * 8);
    }
}

static void test_panic_paths(void)
{
    music_synth_init();
    music_synth_event(ev_note_on(0, 60, 127));
    music_synth_event(ev_note_on(1, 64, 127));
    music_synth_event(ev_note_on(2, 67, 127));
    render(SAMPLE_RATE / 5);
    check(music_synth_active_voices() == 3, "panic", "three voices before CC123",
          "active=%d", music_synth_active_voices());

    music_synth_event(ev_cc(0, 123, 0));
    music_synth_event(ev_cc(1, 123, 0));
    music_synth_event(ev_cc(2, 123, 0));
    render(SAMPLE_RATE / 2);
    check(music_synth_active_voices() == 0, "panic",
          "CC123 (all notes off) releases every voice",
          "active=%d", music_synth_active_voices());

    music_synth_event(ev_note_on(0, 60, 127));
    music_synth_event(ev_note_on(1, 64, 127));
    render(SAMPLE_RATE / 10);
    music_synth_event(ev_cc(0, 121, 0));
    music_synth_event(ev_cc(1, 121, 0));
    render(SAMPLE_RATE / 10);
    check(music_synth_active_voices() == 0, "panic",
          "CC121 (reset all controllers) kills voices immediately",
          "active=%d", music_synth_active_voices());

    music_synth_event(ev_note_on(3, 72, 127));
    render(SAMPLE_RATE / 10);
    music_synth_all_off();
    check(music_synth_active_voices() == 0, "panic",
          "music_synth_all_off() kills every voice",
          "active=%d", music_synth_active_voices());
}

static void test_stress(void)
{
    unsigned seed = 12345;
    int fed = 0;
    int index;

    music_synth_init();
    for (index = 0; index < 20000; ++index) {
        unsigned long event;
        int status;
        int channel;
        int data1;
        int data2;

        seed = seed * 1103515245 + 12345;
        status = (int)((seed >> 16) & 3);
        channel = (int)((seed >> 4) & 15);
        data1 = (int)((seed >> 8) & 0x7f);
        data2 = (int)((seed >> 2) & 0x7f);
        switch (status) {
        case 0: event = ev_note_on(channel, data1, data2 ? data2 : 1); break;
        case 1: event = ev_note_off(channel, data1); break;
        case 2: event = ev_cc(channel, data1, data2); break;
        default: event = ev_note_on(channel, 60 + (data1 & 15), 100); break;
        }
        music_synth_event(event);
        ++fed;
        if ((index & 63) == 0) {
            render(64);
        }
    }
    check(music_synth_events_seen() == (unsigned long)fed, "stress",
          "20k random events all accounted for",
          "seen=%lu fed=%d", music_synth_events_seen(), fed);

    /* GM panic on every channel must drain the pool even mid-chaos. */
    for (index = 0; index < 16; ++index) {
        music_synth_event(ev_cc(index, 121, 0));
    }
    render(SAMPLE_RATE);
    check(music_synth_active_voices() == 0, "stress",
          "CC121 on all channels drains the voice pool after chaos",
          "active=%d", music_synth_active_voices());
}

static void test_song_wav(const char *outdir)
{
    /*
     * A listenable 4-second sketch: C-E-G-C arpeggio with vibrato on the
     * melody channel, a kick every 0.5 s and a hat halfway between. The
     * event grid mimics the real stream's shape; the client paces
     * doom_tick_midi() at 140 Hz itself.
     */
    static short song[MAX_FRAMES * 4 * 2];
    static const int arpeggio[] = { 60, 64, 67, 72, 67, 64, 60, 64 };
    const int arpeggio_len = (int)(sizeof(arpeggio) / sizeof(arpeggio[0]));
    int total_frames = SAMPLE_RATE * 4;
    int note_frames = SAMPLE_RATE / 4;  /* a note every 0.25 s */
    int kick_frames = SAMPLE_RATE / 2;  /* kick every 0.5 s */
    int frame;
    int previous_note = -1;
    int next_note = 0;
    int notes_done = 0;

    music_synth_init();
    music_synth_event(ev_cc(0, 1, 90)); /* vibrato */
    for (frame = 0; frame < total_frames; ++frame) {
        if (frame % note_frames == 0 && !notes_done) {
            if (next_note < arpeggio_len) {
                int note = arpeggio[next_note];

                ++next_note;
                if (previous_note >= 0) {
                    music_synth_event(ev_note_off(0, previous_note));
                }
                music_synth_event(ev_note_on(0, note, 120));
                previous_note = note;
            } else {
                if (previous_note >= 0) {
                    music_synth_event(ev_note_off(0, previous_note));
                    previous_note = -1;
                }
                notes_done = 1;
            }
        }
        if (frame % kick_frames == 0) {
            music_synth_event(ev_note_on(9, 36, 127));
        }
        if (frame % kick_frames == kick_frames / 2) {
            music_synth_event(ev_note_on(9, 42, 100));
        }
        music_synth_render(song + frame * 2, 1);
    }
    {
        char path[256];

        snprintf(path, sizeof(path), "%s/music-test-song.wav", outdir);
        write_wav(path, song, total_frames);
    }
}

int main(int argc, char **argv)
{
    const char *outdir = argc > 1 ? argv[1] : ".";

    test_pitch_and_envelope(outdir);
    test_note_mapping();
    test_polyphony();
    test_drums(outdir);
    test_panic_paths();
    test_stress();
    test_song_wav(outdir);

    printf("%s (%d failure%s)\n", failures ? "FAILED" : "ALL TESTS PASSED",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
