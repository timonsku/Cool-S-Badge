/* Media files and conversion between PNG and LED pixels */
#ifndef MEDIA_FILES_H
#define MEDIA_FILES_H

#include <stddef.h>
#include <stdint.h>
#include <zephyr/drivers/led_strip.h>

#define MEDIA_ROOT "/lfs1"
/* raw pixels, written by firmware up to v0.6 */
#define LEGACY_DAT_PATH MEDIA_ROOT "/default.dat"

#define MEDIA_PATH_MAX 64

/* limited by the heap */
#define PNG_MAX_FILE_SIZE (16 * 1024)
#define PNG_MAX_PIXELS 1024

/* Number of files in MEDIA_ROOT/<dir> */
int media_count(const char *dir);

/* Path of the index-th file (1-based) in MEDIA_ROOT/<dir> */
int media_path(const char *dir, int index, char *out, size_t len);

/* Index (1-based) of the file in MEDIA_ROOT/<dir>, 0 or an error if it is not there */
int media_index(const char *dir, const char *path);

/*
 * Use around deleting, renaming or replacing a file or folder, which closes it
 * if it is being displayed. Implemented in main.c.
 */
void display_files_lock(const char *path);
void display_files_unlock(void);

/* Replaces path with data atomically, using the temporary file tmp */
int file_write_replace(const char *path, const char *tmp, const void *data, size_t len);

/* Decodes a PNG into n pixels, padded with black. out is unchanged on errors. */
int png_to_pixels(const uint8_t *png, size_t len, struct led_rgb *out, size_t n);
int png_file_to_pixels(const char *path, struct led_rgb *out, size_t n);

/* Saves n pixels as an n x 1 RGB PNG */
int pixels_to_png_file(const struct led_rgb *pixels, size_t n, const char *path, const char *tmp);

/* Restarts and erases all storage, as it cannot be erased while in use */
void storage_format_request(void);
/* Call before mounting */
void storage_format_if_requested(uint8_t partition_id);

#endif
