/* Doom's achievements, watched from outside the engine (achieve.c). */
#ifndef DOOM_ACHIEVE_H
#define DOOM_ACHIEVE_H

void achieve_init(void);                /* once, at the start */
void achieve_tick(void);                /* each frame */
void achieve_key(unsigned char key);    /* each key that goes down */

#endif
