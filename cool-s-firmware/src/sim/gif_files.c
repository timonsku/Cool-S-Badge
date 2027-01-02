/* The C library's file functions are the host's, gifdec.c gets these instead */
#include <sys/types.h>

#include <zephyr/fs/fs.h>
#include <zephyr/sys/util.h>

/* .mp is NULL when closed */
static struct fs_file_t files[4];

int sim_open(const char *path, int flags, ...)
{
	ARG_UNUSED(flags);
	for (int i = 0; i < ARRAY_SIZE(files); i++) {
		if (!files[i].mp) {
			fs_file_t_init(&files[i]);
			return fs_open(&files[i], path, FS_O_READ) ? -1 : i;
		}
	}
	return -1;
}

ssize_t sim_read(int file, void *buffer, size_t count)
{
	return fs_read(&files[file], buffer, count);
}

off_t sim_lseek(int file, off_t offset, int whence)
{
	/* SEEK_SET, SEEK_CUR and SEEK_END have the same values */
	return fs_seek(&files[file], offset, whence) ? -1 : fs_tell(&files[file]);
}

int sim_close(int file)
{
	return fs_close(&files[file]) ? -1 : 0;
}
