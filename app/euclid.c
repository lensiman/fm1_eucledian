/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "euclid.h"
#include <string.h>

/* Control-task code: optimise for Flash size, like the other panel units (-Oz). */
#define SMALL __attribute__((minsize))

enum { UNKNOWN = 255 };
struct ring {
    uint8_t managed, running, dirty, size, last_play, next_step;
    uint32_t played, written;              /* absolute grid steps since the wheel started */
    uint8_t cell_step[EUCLID_MAX_STEPS];   /* wheel step stored in each grid cell */
};
static struct euclid_shape active[GROOVE_TRACKS], pending[GROOVE_TRACKS];
static uint8_t notes[GROOVE_TRACKS][EUCLID_MAX_STEPS];
static struct ring rings[GROOVE_TRACKS];
static unsigned root, scale = 1, ready;
static uint32_t coin = 0x9e3779b9U;

/* Twelve-bit pitch-class masks, bit 0 = root. */
static const uint16_t scale_masks[EUCLID_SCALES] = {
    0xab5, /* major      1 2 3 4 5 6 7 */
    0x5ad, /* minor      1 2 b3 4 5 b6 b7 */
    0x6ad, /* dorian     1 2 b3 4 5 6 b7 */
    0x5ab, /* phrygian   1 b2 b3 4 5 b6 b7 */
    0xad5, /* lydian     1 2 3 #4 5 6 7 */
    0x6b5, /* mixolydian 1 2 3 4 5 6 b7 */
    0x295, /* major pentatonic */
    0x4a9, /* minor pentatonic */
    0x9ad, /* harmonic minor */
};
static const char *const scale_names[EUCLID_SCALES] = {
    "MAJOR", "MINOR", "DORIAN", "PHRYGIAN", "LYDIAN", "MIXOLYD", "MAJ PENT", "MIN PENT", "HARM MIN"};

SMALL static void defaults(void)
{
    if (ready) return;
    ready = 1;
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t) {
        active[t].length = pending[t].length = 16;
        memset(notes[t], 60, sizeof notes[t]);
        memset(rings[t].cell_step, UNKNOWN, sizeof rings[t].cell_step);
    }
}
SMALL static unsigned in_key(unsigned note)
{
    return (scale_masks[scale] >> ((note + 12U - root) % 12U)) & 1U;
}
SMALL static int adjust(int value, int delta, int low, int high)
{
    value += delta;
    return value < low ? low : value > high ? high : value;
}
SMALL static unsigned pad_of(unsigned track, unsigned step, unsigned pads)
{
    return notes[track][step] < pads ? notes[track][step] : 0;
}
SMALL static void mark_all_dirty(void)
{
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t) rings[t].dirty = 1;
}

SMALL unsigned euclid_hit(const struct euclid_shape *s, unsigned step)
{
    if (!s->length || !s->hits || step >= s->length) return 0;
    /* Bresenham spacing: maximally even, first hit on the top. */
    unsigned at = (step + s->length - s->rotation % s->length) % s->length;
    return (at * s->hits) % s->length < s->hits;
}

/* ---- Ring writer ------------------------------------------------------ */

SMALL static struct groove_step cell_for(unsigned track, unsigned step, unsigned hit)
{
    struct groove_step cell = {0};
    unsigned pads = groove_pad_count(track);
    if (pads) {
        /* Drum cells: pad mask; note holds probability (0 = always). */
        cell.velocity = 100;
        cell.drums = hit ? (uint16_t)(1U << pad_of(track, step, pads)) : 0;
    } else {
        /* Melodic cells: velocity 0 is a rest; drums 0 = single note, 50% gate. */
        cell.note = notes[track][step];
        cell.velocity = hit ? 100 : 0;
    }
    return cell;
}
/* Write the next `count` wheel steps from absolute grid step `written`. */
SMALL static void write_ahead(unsigned track, unsigned count)
{
    struct ring *r = &rings[track];
    struct groove_step cells[EUCLID_MAX_STEPS];
    unsigned first = r->written % r->size, n = 0;
    while (count--) {
        if (r->next_step == 0) active[track] = pending[track]; /* the wheel's top */
        unsigned step = r->next_step;
        if (step >= active[track].length) step = 0;
        cells[n++] = cell_for(track, step, euclid_hit(&active[track], step));
        r->cell_step[r->written % r->size] = (uint8_t)step;
        r->next_step = (uint8_t)((step + 1U) % active[track].length);
        ++r->written;
        if (r->written % r->size == 0) { /* flush at the ring's end */
            groove_sequence_replace(track, first, cells, n);
            first = 0; n = 0;
        }
    }
    if (n) groove_sequence_replace(track, first, cells, n);
}
/* Stopped: playback restarts at grid cell 0 with every wheel at its top. */
SMALL static void prepare(unsigned track, unsigned size)
{
    struct ring *r = &rings[track];
    r->size = (uint8_t)size;
    r->played = r->written = 0;
    r->last_play = 0;
    r->next_step = 0;
    r->running = r->dirty = 0;
    memset(r->cell_step, UNKNOWN, sizeof r->cell_step);
    write_ahead(track, EUCLID_LOOKAHEAD + 1U);
}
/* Playing: rewrite notes already queued ahead after a pitch edit. */
SMALL static void refresh_ahead(unsigned track)
{
    struct ring *r = &rings[track];
    for (uint32_t k = r->played + 1U; k < r->written; ++k) {
        unsigned at = k % r->size, step = r->cell_step[at];
        if (step == UNKNOWN) continue;
        struct groove_step old, cell;
        groove_sequence_read(track, at, &old, 1);
        unsigned pads = groove_pad_count(track);
        cell = cell_for(track, step, pads ? old.drums != 0 : old.velocity != 0);
        if (memcmp(&old, &cell, sizeof cell)) groove_sequence_replace(track, at, &cell, 1);
    }
    r->dirty = 0;
}
SMALL void euclid_poll(void)
{
    defaults();
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t) {
        struct ring *r = &rings[t];
        if (!r->managed) {
            if (!pending[t].hits && !active[t].hits) continue;
            r->managed = 1;
            r->size = 0;
        }
        if (groove_track_role(t) != GROOVE_TRACK_NORMAL) continue;
        struct groove_view v = {0};
        groove_sequence_view(t, 0, &v);
        unsigned size = v.sequence_length;
        if (size < EUCLID_LOOKAHEAD + 2U || size > EUCLID_MAX_STEPS) continue;
        if (!v.playing) {
            if (r->running || r->dirty || r->size != size) prepare(t, size);
            continue;
        }
        if (r->size != size) { /* grid length changed under us: restart from here */
            r->size = (uint8_t)size;
            r->written = r->played + 1U;
        }
        if (!r->running) { r->running = 1; r->last_play = 0; r->played = 0; }
        unsigned play = v.play_step % size;
        r->played += (play + size - r->last_play) % size;
        r->last_play = (uint8_t)play;
        if (r->written <= r->played) {
            /* Fell behind (long Flash write, external Continue): resume after
             * the step that is sounding now. */
            unsigned now = r->cell_step[play];
            r->next_step = now == UNKNOWN ? 0 : (uint8_t)((now + 1U) % active[t].length);
            r->written = r->played + 1U;
        }
        if (r->dirty) refresh_ahead(t);
        unsigned ahead = r->written - r->played - 1U;
        if (ahead < EUCLID_LOOKAHEAD) write_ahead(t, EUCLID_LOOKAHEAD - ahead);
    }
}
SMALL unsigned euclid_any(void)
{
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t)
        if (rings[t].managed && (active[t].hits || pending[t].hits)) return 1;
    return 0;
}
SMALL unsigned euclid_position(unsigned track)
{
    if (track >= GROOVE_TRACKS || !rings[track].managed || !rings[track].running || !rings[track].size) return UNKNOWN;
    return rings[track].cell_step[rings[track].last_play % rings[track].size];
}

/* ---- Editing ---------------------------------------------------------- */

SMALL void euclid_shape_get(unsigned track, struct euclid_shape *a, struct euclid_shape *n)
{
    defaults();
    if (track >= GROOVE_TRACKS) return;
    if (a) *a = active[track];
    if (n) *n = pending[track];
}
SMALL void euclid_shape_edit(unsigned track, unsigned parameter, int delta)
{
    defaults();
    if (track >= GROOVE_TRACKS || !delta) return;
    struct euclid_shape s = pending[track];
    if (parameter == EUCLID_LENGTH) {
        s.length = (uint8_t)adjust(s.length, delta, 1, EUCLID_MAX_STEPS);
        if (s.hits > s.length) s.hits = s.length;
        s.rotation %= s.length;
    } else if (parameter == EUCLID_HITS)
        s.hits = (uint8_t)adjust(s.hits, delta, 0, s.length);
    else if (parameter == EUCLID_ROTATION)
        s.rotation = (uint8_t)(((int)s.rotation + delta % s.length + s.length) % s.length);
    else return;
    pending[track] = s;
    if (!rings[track].running) { active[track] = s; rings[track].dirty = 1; }
}
SMALL unsigned euclid_note(unsigned track, unsigned step)
{
    defaults();
    if (track >= GROOVE_TRACKS || step >= EUCLID_MAX_STEPS) return 0;
    unsigned pads = groove_pad_count(track);
    return pads ? pad_of(track, step, pads) : notes[track][step];
}
SMALL void euclid_note_move(unsigned track, unsigned step, int degrees)
{
    defaults();
    if (track >= GROOVE_TRACKS || step >= EUCLID_MAX_STEPS || !degrees) return;
    unsigned pads = groove_pad_count(track);
    if (pads) {
        notes[track][step] = (uint8_t)adjust((int)pad_of(track, step, pads), degrees, 0, (int)pads - 1);
    } else {
        int note = notes[track][step], direction = degrees > 0 ? 1 : -1;
        for (int n = degrees * direction; n > 0; --n) {
            int next = note + direction;
            while (next >= 0 && next <= 127 && !in_key((unsigned)next)) next += direction;
            if (next < 0 || next > 127) break;
            note = next;
        }
        notes[track][step] = (uint8_t)note;
    }
    rings[track].dirty = 1;
}
SMALL unsigned euclid_root(void) { return root; }
SMALL unsigned euclid_scale(void) { return scale; }
const char *euclid_scale_name(unsigned s) { return s < EUCLID_SCALES ? scale_names[s] : ""; }
SMALL void euclid_key_edit(int root_delta, int scale_delta)
{
    defaults();
    if (!root_delta && !scale_delta) return;
    root = (unsigned)(((int)root + root_delta % 12 + 12) % 12);
    scale = (unsigned)(((int)scale + scale_delta % EUCLID_SCALES + EUCLID_SCALES) % EUCLID_SCALES);
    for (unsigned t = 0; t < GROOVE_TRACKS; ++t) {
        if (groove_pad_count(t)) continue;
        for (unsigned s = 0; s < EUCLID_MAX_STEPS; ++s) {
            int note = notes[t][s];
            if (in_key((unsigned)note)) continue;
            int up = note, down = note;
            while (up < 127 && !in_key((unsigned)up)) ++up;
            while (down > 0 && !in_key((unsigned)down)) --down;
            unsigned up_ok = in_key((unsigned)up), down_ok = in_key((unsigned)down);
            int pick;
            if (up_ok && down_ok && up - note == note - down) {
                coin ^= coin << 13; coin ^= coin >> 17; coin ^= coin << 5;
                pick = coin & 1U ? up : down; /* Exactly between: flip a coin. */
            } else if (up_ok && (!down_ok || up - note < note - down)) pick = up;
            else pick = down;
            notes[t][s] = (uint8_t)pick;
        }
    }
    mark_all_dirty();
}
