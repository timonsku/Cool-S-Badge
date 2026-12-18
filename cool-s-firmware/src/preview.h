/* Plays a GIF from RAM without saving it to flash */
#ifndef PREVIEW_H
#define PREVIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* about 300 frames of 30 x 1 */
#define PREVIEW_MAX (16 * 1024)

/*
 * Receives a piece, off 0 starts a new preview of len bytes. Returns the number
 * of bytes received so far or a negative errno. The last piece starts playback.
 */
int preview_receive(uint32_t off, uint32_t len, const uint8_t *data, size_t n);

/* Stops the preview, its last frame stays */
void preview_end(void);

/* The buffer must not be played while this is true */
bool preview_receiving(void);
const uint8_t *preview_data(size_t *len);

/* Implemented in main.c */
void display_preview_play(void);
void display_preview_end(void);

#endif
