/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef FM1_EUCLID_H
#define FM1_EUCLID_H
#include <stdint.h>
#include "instrument.h"

/* Euclidean wheels: one per track, built only on the public instrument API.
 *
 * The SDK sequencer stays in charge of timing. A track whose wheel has been
 * used hands its 16..64-step grid over as a ring buffer: euclid_poll writes
 * the wheel's upcoming steps a few cells ahead of the playhead, and the
 * engine plays them sample-accurately. The wheel keeps its own position, so
 * any length 1..64 runs against the grid without resetting.
 *
 * Pitches live on the 64 wheel steps underneath the pattern: length, hits and
 * rotation only choose which steps sound. Shape edits while playing take
 * effect at that wheel's next top. Starting from Stop restarts every wheel at
 * its top. All functions belong to the control task.
 * Session state only: not saved with projects yet. */
enum { EUCLID_MAX_STEPS = 64, EUCLID_SCALES = 9, EUCLID_LOOKAHEAD = 4 };
enum { EUCLID_LENGTH, EUCLID_HITS, EUCLID_ROTATION };
struct euclid_shape { uint8_t length, hits, rotation; };

/* Call once per control cycle, before drawing. */
void euclid_poll(void);
/* Nonzero when any track is driven by a wheel: PLAY should start from the top. */
unsigned euclid_any(void);
/* Audible wheel step while playing, otherwise 255. */
unsigned euclid_position(unsigned track);

void euclid_shape_get(unsigned track, struct euclid_shape *active, struct euclid_shape *next);
void euclid_shape_edit(unsigned track, unsigned parameter, int delta);
unsigned euclid_note(unsigned track, unsigned step);       /* MIDI note, or pad index on drum tracks */
void euclid_note_move(unsigned track, unsigned step, int degrees);
unsigned euclid_root(void);
unsigned euclid_scale(void);
const char *euclid_scale_name(unsigned scale);
void euclid_key_edit(int root_delta, int scale_delta);   /* Snaps every placed pitch into the new key. */

/* Pure: does step sound under this shape? */
unsigned euclid_hit(const struct euclid_shape *shape, unsigned step);
#endif
