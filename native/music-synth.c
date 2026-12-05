#include "music-synth.h"

#include <stdint.h>
#include <stddef.h>

/*
 * Voice model (see music-synth.h for the event encoding and the overall
 * rationale):
 *
 * - 24-voice pool shared by all channels; note-on steals the oldest voice
 *   on the same channel, or the globally oldest voice when every voice is
 *   busy. DOOM's MUS scores are mostly monophonic lines with occasional
 *   chords, so this is enough headroom.
 * - Melodic voices are two-operator FM: a sine carrier phase-modulated by
 *   a sine modulator (fixed ratio from the program-change table) with an
 *   index that decays to a quarter of its start value over ~330 ms, plus
 *   an optional 6 Hz vibrato from the mod wheel. This is an approximation
 *   of the AdLib sound DOOM's scores were written for, not an OPL
 *   emulator.
 * - Channel 9 (PureDOOM's MUS->GM percussion swap) uses drum classes:
 *   kick (gliding sine), snare (180 Hz body + noise), tom (low-passed
 *   noise), hi-hat (short noise) and crash (long noise), each with its
 *   own one-pole decay length. Note-to-class mapping is coarse GM.
 * - Amplitudes are Q8 (0..32512 = 0..127 * 256); a voice at maximum
 *   amplitude peaks at half scale so two or three voices plus sound
 *   effects stay inside int16 after the client's mix clamp.
 * - Everything is integer math at MUSIC_SYNTH_SAMPLE_RATE; no libm, no
 *   platform headers.
 */

#define MUSIC_SYNTH_VOICES 24
#define MUSIC_SYNTH_CHANNELS 16

/* Sine table: 256 entries plus a repeat of entry 0 so linear interpolation
 * can wrap. Generated offline: round(32767 * sin(2 * pi * i / 256)). */
static const int16_t music_sine[257] = {
          0, 804, 1608, 2410, 3212, 4011, 4808, 5602,
       6393, 7179, 7962, 8739, 9512, 10278, 11039, 11793,
      12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
      18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
      23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
      27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
      30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
      32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
      32767, 32757, 32728, 32678, 32609, 32521, 32412, 32285,
      32137, 31971, 31785, 31580, 31356, 31113, 30852, 30571,
      30273, 29956, 29621, 29268, 28898, 28510, 28105, 27683,
      27245, 26790, 26319, 25832, 25329, 24811, 24279, 23731,
      23170, 22594, 22005, 21403, 20787, 20159, 19519, 18868,
      18204, 17530, 16846, 16151, 15446, 14732, 14010, 13279,
      12539, 11793, 11039, 10278, 9512, 8739, 7962, 7179,
       6393, 5602, 4808, 4011, 3212, 2410, 1608, 804,
          0, -804, -1608, -2410, -3212, -4011, -4808, -5602,
      -6393, -7179, -7962, -8739, -9512, -10278, -11039, -11793,
     -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530,
     -18204, -18868, -19519, -20159, -20787, -21403, -22005, -22594,
     -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
     -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956,
     -30273, -30571, -30852, -31113, -31356, -31580, -31785, -31971,
     -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
     -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285,
     -32137, -31971, -31785, -31580, -31356, -31113, -30852, -30571,
     -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
     -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731,
     -23170, -22594, -22005, -21403, -20787, -20159, -19519, -18868,
     -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
     -12539, -11793, -11039, -10278, -9512, -8739, -7962, -7179,
      -6393, -5602, -4808, -4011, -3212, -2410, -1608, -804,
          0
};

/*
 * Phase step per note: step = f * 2^32 / 11025 with f = 440 * 2^((n-69)/12)
 * (equal temperament, A440). Notes 126/127 would need steps >= 2^32 (the
 * 32-bit accumulator wraps once per sample above ~11 kHz), so they clamp to
 * note 125's step. DOOM's scores stay below note 108.
 */
static const uint32_t music_note_step[128] = {
    3185015, 3374406, 3575058, 3787642, 4012867, 4251485, 4504291, 4772130,
    5055896, 5356535, 5675051, 6012507, 6370030, 6748811, 7150117, 7575285,
    8025735, 8502970, 9008582, 9544261, 10111792, 10713070, 11350103, 12025015,
    12740059, 13497623, 14300233, 15150569, 16051469, 17005939, 18017165, 19088521,
    20223584, 21426141, 22700205, 24050030, 25480119, 26995246, 28600467, 30301139,
    32102938, 34011878, 36034330, 38177043, 40447168, 42852281, 45400411, 48100060,
    50960238, 53990491, 57200933, 60602278, 64205876, 68023757, 72068660, 76354085,
    80894335, 85704563, 90800821, 96200119, 101920476, 107980983, 114401866, 121204555,
    128411753, 136047513, 144137319, 152708170, 161788671, 171409126, 181601643, 192400238,
    203840952, 215961966, 228803732, 242409110, 256823506, 272095026, 288274639, 305416341,
    323577341, 342818251, 363203285, 384800477, 407681904, 431923931, 457607465, 484818220,
    513647012, 544190053, 576549277, 610832681, 647154683, 685636503, 726406571, 769600953,
    815363807, 863847862, 915214929, 969636441, 1027294024, 1088380105, 1153098554, 1221665363,
    1294309365, 1371273005, 1452813141, 1539201906, 1630727614, 1727695724, 1830429858, 1939272882,
    2054588048, 2176760211, 2306197109, 2443330725, 2588618730, 2742546010, 2905626283, 3078403812,
    3261455229, 3455391449, 3660859716, 3878545763, 4109176096, 4294967295, 4294967295, 4294967295
};

/* 6 Hz vibrato LFO step at 11025 Hz. */
#define MUSIC_LFO_STEP 2337397UL

/* Kick drum glide: 150 Hz down to 45 Hz over 60 ms. */
#define MUSIC_KICK_START_STEP 58434929UL
#define MUSIC_KICK_END_STEP 17530479UL
#define MUSIC_KICK_GLIDE_SAMPLES 661

/* Snare body tone: 180 Hz. */
#define MUSIC_SNARE_TONE_STEP 70121915UL

/* Envelope shapes, in samples at 11025 Hz. */
#define MUSIC_ATTACK_SAMPLES 44       /* 4 ms linear attack */
#define MUSIC_RELEASE_SHIFT 8         /* one-pole release, ~107 ms to 1% */
#define MUSIC_RELEASE_HOLD_CAP 5512   /* 500 ms: sustain pedal cannot hold forever */

/* Per-frame output peak limiter (see music_synth_render). */
#define MUSIC_OUTPUT_LIMIT 24000      /* ~0.73 of full scale */

/*
 * Program change -> (modulator ratio Q8, starting FM index). DOOM's MUS
 * scores use few program changes; the table only adds timbre variety and
 * is deliberately approximate rather than a GM map. The index units are
 * chosen so the peak FM modulation index stays in the 1.0-2.0 radian
 * range (J0 stays well away from its nulls, so the carrier survives);
 * the render decays each index to a quarter of its start value.
 */
static const int music_program_ratio[8] = {
    512, 384, 256, 512, 768, 640, 256, 512   /* 2.0, 1.5, 1.0, 2.0, 3.0, 2.5, 1.0, 2.0 */
};
static const int music_program_index[8] = {
    16, 12, 20, 12, 16, 14, 10, 18
};

/* Percussion one-pole decay shift per drum class (bigger = faster decay). */
static const int music_drum_decay_shift[6] = { 0, 8, 8, 8, 6, 9 };

typedef struct {
    int active;
    int channel;          /* 0..15 */
    int note;             /* 0..127 */
    int drum_class;       /* 0 melodic, 1 kick, 2 snare, 3 tom, 4 hat, 5 crash */
    uint32_t carrier_phase;
    uint32_t mod_phase;
    uint32_t lfo_phase;
    uint32_t carrier_step;
    uint32_t mod_step;
    int amplitude;        /* Q8 envelope amplitude */
    int target_amplitude; /* Q8 target: velocity * channel volume * expression */
    int envelope;         /* 0 attack, 1 sustain, 2 release */
    int age;              /* samples since note-on */
    int fm_index;         /* current FM index, decays toward fm_index_base >> 2 */
    int fm_index_base;
    int mod_ratio;        /* Q8 modulator:carrier frequency ratio */
    uint32_t noise;       /* xorshift LFSR state (drums) */
    int tom_state;        /* one-pole low-pass state (toms) */
} music_voice_t;

typedef struct {
    int volume;      /* 0..127 (CC7; PureDOOM already scales by mus_volume) */
    int expression;  /* 0..127 (CC11) */
    int pan;         /* 0..127 (CC10), 64 = center */
    int program;     /* last program change */
    int mod_wheel;   /* 0..127 (CC1) vibrato depth */
    int sustain;     /* CC64 >= 64 holds releases open */
    int bend_cents;  /* pitch bend offset, +/- ~200 cents */
} music_channel_t;

static music_voice_t music_voices[MUSIC_SYNTH_VOICES];
static music_channel_t music_channels[MUSIC_SYNTH_CHANNELS];
static unsigned long music_events_seen;

static int music_clamp16(int value)
{
    if (value > 32767) {
        return 32767;
    }
    if (value < -32768) {
        return -32768;
    }
    return value;
}

/* Sine table lookup with linear interpolation; phase is 32-bit, 2^32 = 1 cycle. */
static int music_lookup(uint32_t phase)
{
    unsigned index = phase >> 24;
    unsigned fraction = (phase >> 16) & 0xff;
    int low = music_sine[index];
    int high = music_sine[index + 1];

    return low + (((high - low) * (int)fraction) >> 8);
}

/*
 * Phase step for a note with pitch bend applied. bend_cents is the offset
 * in cents; 578 ppm per cent approximates 2^(cents/1200) (max +/-200 cents
 * = +/-11.6%, true value +/-12.2%).
 */
static uint32_t music_step_for(int note, int bend_cents)
{
    uint64_t scaled;

    if (note > 125) {
        note = 125;
    }
    scaled = (uint64_t)music_note_step[note] *
        (uint64_t)(1000000 + bend_cents * 578);
    return (uint32_t)(scaled / 1000000);
}

/* Coarse GM percussion mapping for channel 9 note numbers. Hi-hats
 * (42/44/46) and crashes (49/57) are pulled out of the tom band first;
 * rides and the remaining cymbal family (51-59) share the crash class. */
static int music_drum_class(int note)
{
    if (note <= 37) {
        return 1; /* kick / bass drum family (GM 35-37) */
    }
    if (note <= 40) {
        return 2; /* snare family (GM 38-40) */
    }
    if (note == 42 || note == 44 || note == 46) {
        return 4; /* hi-hats (GM closed/pedal/open) */
    }
    if (note == 49 || note == 57) {
        return 5; /* crashes (GM 49/57) */
    }
    if (note <= 50) {
        return 3; /* toms (GM 41/43/45/47/48/50) */
    }
    if (note <= 59) {
        return 5; /* rides and cymbal family (GM 51-59) */
    }
    if (note <= 81) {
        return 4; /* other percussion: short noise */
    }
    return 5;
}

static void music_note_off(int channel, int note)
{
    int index;

    for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
        music_voice_t *voice = &music_voices[index];

        if (voice->active && voice->channel == channel &&
            voice->note == note && voice->envelope != 2) {
            voice->envelope = 2;
        }
    }
}

static music_voice_t *music_allocate_voice(int channel)
{
    music_voice_t *voice = NULL;
    music_voice_t *channel_oldest = NULL;
    music_voice_t *global_oldest = NULL;
    int index;

    for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
        voice = &music_voices[index];
        if (!voice->active) {
            return voice;
        }
        if (voice->channel == channel &&
            (channel_oldest == NULL || voice->age > channel_oldest->age)) {
            channel_oldest = voice;
        }
        if (global_oldest == NULL || voice->age > global_oldest->age) {
            global_oldest = voice;
        }
    }
    /* Every voice is busy: steal the oldest on this channel, else the
     * globally oldest. Drums are short, so they rarely starve melodies. */
    return channel_oldest != NULL ? channel_oldest : global_oldest;
}

static void music_note_on(int channel, int note, int velocity)
{
    music_channel_t *channel_state = &music_channels[channel];
    music_voice_t *voice;
    int program_slot;

    if (velocity == 0) {
        music_note_off(channel, note);
        return;
    }
    if (note > 127) {
        note = 127;
    }

    voice = music_allocate_voice(channel);
    voice->active = 1;
    voice->channel = channel;
    voice->note = note;
    voice->age = 0;
    voice->amplitude = 0;
    voice->envelope = 0; /* attack */
    voice->carrier_phase = 0;
    voice->mod_phase = 0;
    voice->lfo_phase = 0;
    voice->tom_state = 0;
    /* Deterministic non-zero seed per note (xorshift has 0 as a fixed point). */
    voice->noise = 0x9e3779b9UL ^ ((uint32_t)note * 2654435761UL);

    /*
     * Q8 target amplitude: velocity * channel volume * expression, scaled
     * to 0..32512. The 64-bit intermediate keeps 127^3 * 256 (524 M) away
     * from int32 overflow on any platform.
     */
    voice->target_amplitude = (int)(((int64_t)velocity * channel_state->volume *
        channel_state->expression * 256) / (127 * 127));

    if (channel == 9) {
        voice->drum_class = music_drum_class(note);
        voice->mod_ratio = 256;
        voice->fm_index = 0;
        voice->fm_index_base = 0;
        voice->carrier_step = music_note_step[note > 125 ? 125 : note];
        voice->mod_step = 0;
        if (voice->drum_class == 1) {
            voice->carrier_step = MUSIC_KICK_START_STEP; /* glides down in render */
        }
        if (voice->drum_class == 2) {
            voice->mod_step = MUSIC_SNARE_TONE_STEP; /* 180 Hz body on mod_phase */
        }
        return;
    }

    program_slot = channel_state->program & 7;
    voice->drum_class = 0;
    voice->mod_ratio = music_program_ratio[program_slot];
    voice->fm_index_base = music_program_index[program_slot];
    voice->fm_index = voice->fm_index_base;
    voice->carrier_step = music_step_for(note, channel_state->bend_cents);
    voice->mod_step =
        (uint32_t)(((uint64_t)voice->carrier_step * (uint64_t)voice->mod_ratio) / 256);
}

static void music_channel_message(int channel, int controller, int value)
{
    music_channel_t *channel_state = &music_channels[channel];
    int index;

    switch (controller) {
    case 0:
    case 32:
        /* Bank select LSB/MSB: DOOM's scores never switch banks. */
        break;
    case 1:
        channel_state->mod_wheel = value;
        break;
    case 7:
        channel_state->volume = value;
        break;
    case 10:
        channel_state->pan = value;
        break;
    case 11:
        channel_state->expression = value;
        break;
    case 64:
        channel_state->sustain = value >= 64;
        break;
    case 67:
        /* Soft pedal: ignored (no damper model). */
        break;
    case 91:
    case 93:
        /* Reverb/chorus sends: nothing to send to. */
        break;
    case 120: /* All sound off: kill this channel's voices immediately. */
        for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
            if (music_voices[index].active &&
                music_voices[index].channel == channel) {
                music_voices[index].active = 0;
            }
        }
        break;
    case 121: /* Reset all controllers (GM panic); also silences. */
        channel_state->volume = 100;
        channel_state->expression = 127;
        channel_state->pan = 64;
        channel_state->mod_wheel = 0;
        channel_state->sustain = 0;
        channel_state->bend_cents = 0;
        for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
            if (music_voices[index].active &&
                music_voices[index].channel == channel) {
                music_voices[index].active = 0;
            }
        }
        break;
    case 123: /* All notes off: release this channel's voices. */
        for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
            music_voice_t *voice = &music_voices[index];

            if (voice->active && voice->channel == channel &&
                voice->envelope != 2) {
                voice->envelope = 2;
            }
        }
        break;
    default:
        /* Other controllers (portamento, data entry, ...): ignored. */
        break;
    }
}

/*
 * PureDOOM packs the MUS bend byte as byte * 64, so the 14-bit value can
 * only take multiples of 64 in 0..8128 and the true MIDI center (8192) is
 * unreachable. Assume the midpoint of the representable range (4096) is
 * center and map +/- ~200 cents. DOOM's scores use pitch bends rarely;
 * this is best effort and documented as such.
 */
static void music_pitch_bend(int channel, int lsb, int msb)
{
    music_channel_t *channel_state = &music_channels[channel];
    int value = lsb | (msb << 7);
    int signed_value = value - 4096;
    int cents = (signed_value * 25) / 512;
    int index;

    channel_state->bend_cents = cents;
    for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
        music_voice_t *voice = &music_voices[index];

        if (voice->active && voice->channel == channel &&
            voice->drum_class == 0) {
            voice->carrier_step = music_step_for(voice->note, cents);
            voice->mod_step =
                (uint32_t)(((uint64_t)voice->carrier_step *
                (uint64_t)voice->mod_ratio) / 256);
        }
    }
}

static int music_noise_sample(music_voice_t *voice)
{
    voice->noise ^= voice->noise << 13;
    voice->noise ^= voice->noise >> 17;
    voice->noise ^= voice->noise << 5;
    return (int)(int32_t)(voice->noise >> 16) - 32768;
}

void music_synth_event(unsigned long event)
{
    unsigned status;
    unsigned channel;
    unsigned data1;
    unsigned data2;

    if (event == 0) {
        return;
    }
    ++music_events_seen;
    status = (unsigned)(event & 0xff);
    channel = status & 0x0f;
    data1 = (unsigned)((event >> 8) & 0xff);
    data2 = (unsigned)((event >> 16) & 0xff);

    switch (status & 0xf0) {
    case 0x80:
        music_note_off((int)channel, (int)data1);
        break;
    case 0x90:
        music_note_on((int)channel, (int)data1, (int)data2);
        break;
    case 0xb0:
        music_channel_message((int)channel, (int)data1, (int)data2);
        break;
    case 0xc0:
        music_channels[channel].program = (int)(data1 & 127);
        break;
    case 0xe0:
        music_pitch_bend((int)channel, (int)data1, (int)data2);
        break;
    default:
        /* Channel aftertouch (0xa0/0xd0) and friends: ignored. */
        break;
    }
}

void music_synth_render(short *stereo_frames, int frame_count)
{
    int frame;

    for (frame = 0; frame < frame_count; ++frame) {
        int left = 0;
        int right = 0;
        int voice_index;

        for (voice_index = 0; voice_index < MUSIC_SYNTH_VOICES; ++voice_index) {
            music_voice_t *voice = &music_voices[voice_index];
            music_channel_t *channel_state;
            int sample = 0;
            int pan_left;
            int pan_right;
            uint32_t phase;

            if (!voice->active) {
                continue;
            }
            channel_state = &music_channels[voice->channel];

            /* --- envelope --- */
            if (voice->envelope == 0) { /* attack */
                voice->amplitude =
                    (voice->target_amplitude * voice->age) / MUSIC_ATTACK_SAMPLES;
                if (voice->age >= MUSIC_ATTACK_SAMPLES - 1) {
                    voice->amplitude = voice->target_amplitude;
                    voice->envelope = 1;
                }
            } else if (voice->envelope == 1) { /* sustain */
                if (voice->drum_class != 0) {
                    /* Percussion decays for its whole life. The integer
                     * one-pole freezes below 2^shift (amp >> shift == 0),
                     * so finish the tail linearly or the voice never dies
                     * and the pool leaks. */
                    int shift = music_drum_decay_shift[voice->drum_class];

                    if (voice->amplitude >= (1 << shift)) {
                        voice->amplitude -= voice->amplitude >> shift;
                    } else {
                        voice->amplitude -= 8;
                        if (voice->amplitude < 0) {
                            voice->amplitude = 0;
                        }
                    }
                    if (voice->amplitude == 0) {
                        voice->active = 0;
                        continue;
                    }
                }
            } else { /* release */
                if (channel_state->sustain &&
                    voice->age < MUSIC_RELEASE_HOLD_CAP) {
                    /* Sustain pedal holds the release open (capped). */
                } else {
                    /* Same one-pole-with-linear-tail as the drum decay. */
                    if (voice->amplitude >= (1 << MUSIC_RELEASE_SHIFT)) {
                        voice->amplitude -=
                            voice->amplitude >> MUSIC_RELEASE_SHIFT;
                    } else {
                        voice->amplitude -= 8;
                        if (voice->amplitude < 0) {
                            voice->amplitude = 0;
                        }
                    }
                    if (voice->amplitude == 0 ||
                        voice->age > MUSIC_RELEASE_HOLD_CAP * 4) {
                        voice->active = 0;
                        continue;
                    }
                }
            }

            if (voice->drum_class == 0) {
                /* FM index decay: *61/64 every 128 samples down to base/4. */
                if (voice->age > 128 && (voice->age & 127) == 0 &&
                    voice->fm_index > (voice->fm_index_base >> 2)) {
                    voice->fm_index = (voice->fm_index * 61) >> 6;
                }

                /* Two-operator FM with optional 6 Hz vibrato from the mod
                 * wheel. fm_offset peaks at ~2 radians of modulation for
                 * the largest index (carrier kept alive, see the table
                 * comment). The vibrato offset is step * wheel * 35 * lfo /
                 * 32768000 phase units: about +/-1 Hz of frequency
                 * deviation (~0.25%) at A440 with the wheel full up. DOOM's
                 * scores carry their wobble in pitch bends instead, so the
                 * wheel is a garnish. */
                {
                    int mod_sample = music_lookup(voice->mod_phase);
                    int fm_offset = (mod_sample * voice->fm_index) << 3;
                    int vibrato = 0;

                    if (channel_state->mod_wheel != 0) {
                        int lfo_sample = music_lookup(voice->lfo_phase);

                        vibrato = (int)(((int64_t)voice->carrier_step *
                            (int)channel_state->mod_wheel * 35 * lfo_sample) /
                            32768000);
                    }
                    phase = voice->carrier_phase + (uint32_t)fm_offset +
                        (uint32_t)vibrato;
                    sample = (music_lookup(phase) * voice->amplitude) >> 16;
                }
            } else if (voice->drum_class == 1) {
                /* Kick: sine gliding 150 -> 45 Hz over the first 60 ms. */
                if (voice->age < MUSIC_KICK_GLIDE_SAMPLES) {
                    voice->carrier_step = (uint32_t)((int64_t)MUSIC_KICK_START_STEP +
                        (((int64_t)MUSIC_KICK_END_STEP -
                        (int64_t)MUSIC_KICK_START_STEP) * voice->age) /
                        MUSIC_KICK_GLIDE_SAMPLES);
                }
                sample = (music_lookup(voice->carrier_phase) * voice->amplitude) >> 16;
            } else if (voice->drum_class == 2) {
                /* Snare: 25% tone body + 50% noise. */
                int tone = music_lookup(voice->mod_phase);
                int noise = music_noise_sample(voice);
                int mixed = (tone + noise * 2) >> 2;

                sample = (mixed * voice->amplitude) >> 16;
            } else if (voice->drum_class == 3) {
                /* Tom: one-pole low-passed noise (darker than a hat). */
                int noise = music_noise_sample(voice);

                voice->tom_state += (noise - voice->tom_state) >> 3;
                sample = (voice->tom_state * voice->amplitude) >> 16;
            } else {
                /* Hat (short) / crash (long): raw noise. */
                int noise = music_noise_sample(voice);

                sample = (noise * voice->amplitude) >> 16;
            }

            /* Pan: 0..127 with 64 = center, Q8 gains. */
            pan_left = (128 - channel_state->pan) * 2;
            pan_right = channel_state->pan * 2;
            left += (sample * pan_left) >> 8;
            right += (sample * pan_right) >> 8;

            /* --- advance oscillators --- */
            voice->carrier_phase += voice->carrier_step;
            voice->mod_phase += voice->mod_step;
            voice->lfo_phase += MUSIC_LFO_STEP;
            ++voice->age;
        }

        /*
         * Per-frame peak limiter at ~0.73 full scale. The unscaled synth
         * sums past full scale when voices stack: D_INTRO's subsonic drones
         * (13-24 Hz notes) hard-clipped at 1.0 and D_E1M1 peaked at 0.90.
         * Clipping inaudible drones intermodulates into the audible band,
         * so duck the whole frame instead. Typical passages stay below the
         * threshold and are untouched; the limited music still sits above
         * the sound effects in the client mix (0.73 * 50% > sfx peak).
         */
        {
            int peak = left > right ? left : -left;
            int right_abs = right > -right ? right : -right;

            if (right_abs > peak) {
                peak = right_abs;
            }
            if (peak > MUSIC_OUTPUT_LIMIT) {
                left = (int)(((int64_t)left * MUSIC_OUTPUT_LIMIT) / peak);
                right = (int)(((int64_t)right * MUSIC_OUTPUT_LIMIT) / peak);
            }
        }
        stereo_frames[frame * 2] = (short)music_clamp16(left);
        stereo_frames[frame * 2 + 1] = (short)music_clamp16(right);
    }
}

void music_synth_init(void)
{
    music_synth_all_off();
}

void music_synth_all_off(void)
{
    int index;

    for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
        music_voices[index].active = 0;
    }
    for (index = 0; index < MUSIC_SYNTH_CHANNELS; ++index) {
        music_channels[index].volume = 100;
        music_channels[index].expression = 127;
        music_channels[index].pan = 64;
        music_channels[index].program = 0;
        music_channels[index].mod_wheel = 0;
        music_channels[index].sustain = 0;
        music_channels[index].bend_cents = 0;
    }
    music_events_seen = 0;
}

int music_synth_active_voices(void)
{
    int index;
    int count = 0;

    for (index = 0; index < MUSIC_SYNTH_VOICES; ++index) {
        if (music_voices[index].active) {
            ++count;
        }
    }
    return count;
}

unsigned long music_synth_events_seen(void)
{
    return music_events_seen;
}
