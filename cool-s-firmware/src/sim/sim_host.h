/* Runs outside of Zephyr, with the host's C library */
#ifndef SIM_HOST_H
#define SIM_HOST_H

/* When a file was last changed, in nanoseconds. Negative if it cannot be read. */
long long sim_host_changed(const char *path);

/* Reads up to max bytes of a file, returns the number or -1 */
long sim_host_read(const char *path, void *out, unsigned long max);

/* Real time in microseconds, for measuring */
long long sim_host_time(void);

/* Random bytes that differ between runs */
void sim_host_random(void *out, unsigned long len);

/* Title and place of the window with the LEDs, which must be open. Badges count from 1. */
void sim_host_window(int number);

#endif
