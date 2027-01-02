#define _GNU_SOURCE
#include "sim_host.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/shm.h>

#include <SDL.h>

void sim_host_window(int number)
{
	/* there is only one */
	SDL_Window *window = SDL_GetWindowFromID(1);
	char title[16];
	int x, y, width;

	snprintf(title, sizeof(title), "Cool S %d", number);
	SDL_SetWindowTitle(window, title);

	if (getenv("SSH_CONNECTION")) {
		/* XQuartz opens all in the middle, this puts them to its right and left by turns */
		SDL_GetWindowPosition(window, &x, &y);
		SDL_GetWindowSize(window, &width, NULL);
		x += (number % 2 ? -1 : 1) * (number / 2) * (width + 20);
		SDL_SetWindowPosition(window, x, y);
	}
}

/* Used by SDL, which exits if an X server at the other end of ssh refuses the memory */
int shmget(key_t key, size_t size, int flags)
{
	if (getenv("SSH_CONNECTION")) {
		errno = ENOSYS;
		return -1;
	}
	int (*next)(key_t, size_t, int) = dlsym(RTLD_NEXT, "shmget");

	return next(key, size, flags);
}
