/*
 * The sound output: a queue of blocks, each as long as what was pushed, in place of libdragon's audio_*.
 *
 *     so_init(hz);                         // once; the rate it gets: so_rate()
 *     so_silence(samples);                 // the queue's first level
 *     int16_t *b = so_begin();             // the next block: room for SO_BLOCK stereo samples, cached memory, 16-byte aligned
 *     ... made there ...
 *     so_end(n);                           // queued: n samples, even, at most SO_BLOCK
 *
 * libdragon's blocks are a 50th of a second (640 samples), and only whole ones play: of what audio_push had taken, up to 20 ms lay in
 * a block not yet full, so the queue had to be that much deeper to be as safe, and the sound that much later behind the picture.
 * Here all that is queued plays, and a slice is made in the block it is played from: no copies.
 *
 * so_level: the samples queued and not yet played, exact to the hardware's own count (AI_LEN).
 */
#ifndef SNES64_N64_SNDOUT_H
#define SNES64_N64_SNDOUT_H

#include <stdbool.h>
#include <stdint.h>

#define SO_BLOCK 536
#define SO_BLOCKS 8

void so_init(int hz);
int so_rate(void);
int16_t *so_begin(void);
void so_end(int n);
void so_silence(int n);
int so_level(void);
/* Is the hardware out of sound? Interrupts off. Its busy flag can read 0 for an instant as it goes on to the next
 * block, so it is idle only if it still is 4 us later; so_blinks counts the rest. */
bool so_idle(void);
extern uint32_t so_blinks;
#define SO_CAPACITY (SO_BLOCK * (SO_BLOCKS - 1))

#endif
