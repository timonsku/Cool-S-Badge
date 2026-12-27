/*
 * Compresses scripts for sending, as raw deflate (RFC 1951) with the fixed codes.
 * Both work in place, with the longer data at the end of the buffer.
 */
#ifndef DEFLATE_H
#define DEFLATE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Compresses the last len bytes of the buffer to its start. Returns the new
 * length, or 0 if that saves nothing or cannot be unpacked in a buffer of the
 * same size. The data is lost then. Not reentrant, size is at most 64 KB.
 */
size_t deflate_pack(uint8_t *buffer, size_t size, size_t len);

/* Unpacks the last len bytes of the buffer to its start. Returns the new length, 0 if invalid. */
size_t deflate_unpack(uint8_t *buffer, size_t size, size_t len);

#endif
