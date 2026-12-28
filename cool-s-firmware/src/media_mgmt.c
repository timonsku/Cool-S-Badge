/*
 * SMP command group for the media folders, settings and battery, on top of the
 * stock file system group.
 *
 * Group 64, "dir" is always "gif", "png", "lua" or "py" (rev2 only):
 *
 *  id op     request              response
 *   0 read   {}                   {block, blocks, free}        (free is in blocks)
 *   1 read   {dir, skip}          {files: [name, size, ...], next?}
 *   2 write  {dir}                {}  create the folder, drop any stale upload
 *   3 write  {dir, name, size}    {}  move the finished upload into the folder
 *   4 write  {dir, name}          {}  delete a file
 *   5 write  {off, data, len?}    {off}  preview a GIF from RAM, len with off 0
 *   5 write  {len: 0}             {}  end the preview, its frame stays up
 *   6 read   {path, skip}         {entries: [name, is_dir, size, ...], next?}
 *   7 write  {path, size}         {}  move the finished upload to path, making its folders
 *   8 write  {dir, name}          {}  run that script now, as if picked with the buttons
 *   9 read   {}                   {running, path, error}  the last script started, error ""
 *                                     unless it failed
 *  10 write  {}                   {}  restart and erase all storage, settings included
 *  11 read   {}                   {brightness, name, default, max, default_file, path_max,
 *                                     accel?, accel_rate?, beat?, fast_charging?,
 *                                     charging_led?, chaos_comm?, receive_scripts?}
 *  12 write  {brightness?, name?, default_file?, accel?, beat?, fast_charging?,
 *             charging_led?, chaos_comm?, receive_scripts?}
 *                                 {}  any of them, see badge_settings.h
 *  13 read   {}                   {usb, mv?, percent?}  the battery, see battery.h; mv and
 *                                     percent only off USB, once there is a reading
 *  14 write  {path}               {}  create a folder
 *  15 write  {path}               {}  delete a file, or a folder once it is empty
 *  16 write  {from, to}           {}  rename or move a file or folder; to must not exist
 *  17 read   {skip}               {scripts: [name, hash, ...], next?}  the blocked scripts
 *  18 write  {name, hash}         {}  block a script, replaces the oldest one if there are 10
 *  19 write  {hash}               {}  unblock it
 *
 * brightness is in percent, name is the Bluetooth name after "LED_BLE_" and
 * accel as in accel.h, beat as in beat.h. Those and name reset to their default if empty.
 * default_file is relative to the root, "" for the first file there is.
 * fast_charging and charging_led are booleans, on rev2 only. chaos_comm and
 * receive_scripts are too, on rev2 and rev1's large firmware, as are 17 to 19.
 * hash is the SHA-256 of the script as 32 bytes.
 * 6, 7 and 14 to 16 take a full path such as "/lfs1/settings.cbor". Hidden
 * files are neither listed nor accepted.
 *
 * To upload a file, use 2, a stock file upload to UPLOAD_PATH, then 3 or 7.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/fs/fs.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/handlers.h>
#include <zephyr/mgmt/mcumgr/smp/smp.h>

#include <zcbor_common.h>
#include <zcbor_decode.h>
#include <zcbor_encode.h>
#include <mgmt/mcumgr/util/zcbor_bulk.h>

#include "media_files.h"
#include "preview.h"
#include "script.h"
#include "badge_settings.h"
#include "battery.h"

#define MEDIA_GROUP_ID	MGMT_GROUP_ID_PERUSER
#define MOUNT_POINT	"/lfs1"
#define UPLOAD_PATH	MOUNT_POINT "/.upload"
#define LIST_PAGE	6

static const char *const media_dirs[] = {
	"gif",
	"png",
	"lua",
#ifdef CONFIG_BADGE_PYTHON
	"py",
#endif
};

struct media_req {
	const char *dir; /* one of media_dirs */
	const char *name; /* in path */
	char path[CONFIG_MCUMGR_GRP_FS_PATH_LEN + 1];
	uint32_t skip;
	uint32_t size;
};

/* too large for the stack */
static struct fs_dirent entry;

static int to_mgmt_err(int rc)
{
	switch (rc) {
	case 0:
		return MGMT_ERR_EOK;
	case -ENOENT:
		return MGMT_ERR_ENOENT;
	case -ENOSPC:
		return MGMT_ERR_ENOMEM;
	case -EEXIST:
	case -ENOTEMPTY:
		return MGMT_ERR_EBADSTATE;
	default:
		return MGMT_ERR_EUNKNOWN;
	}
}

/* builds the path, refusing anything outside the media folders */
static int decode_req(struct smp_streamer *ctxt, struct media_req *req, bool with_name)
{
	struct zcbor_string dir = { 0 };
	struct zcbor_string name = { 0 };
	size_t decoded;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("dir", zcbor_tstr_decode, &dir),
		ZCBOR_MAP_DECODE_KEY_DECODER("name", zcbor_tstr_decode, &name),
		ZCBOR_MAP_DECODE_KEY_DECODER("skip", zcbor_uint32_decode, &req->skip),
		ZCBOR_MAP_DECODE_KEY_DECODER("size", zcbor_uint32_decode, &req->size),
	};

	req->skip = 0;
	req->size = UINT32_MAX;

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded)) {
		return MGMT_ERR_EINVAL;
	}

	req->dir = NULL;
	for (size_t i = 0; i < ARRAY_SIZE(media_dirs); i++) {
		if (dir.len == strlen(media_dirs[i]) && !memcmp(dir.value, media_dirs[i], dir.len)) {
			req->dir = media_dirs[i];
		}
	}
	if (!req->dir) {
		return MGMT_ERR_EINVAL;
	}

	size_t dir_len = snprintk(req->path, sizeof(req->path), MOUNT_POINT "/%s", req->dir);

	if (!with_name) {
		return MGMT_ERR_EOK;
	}

	if (name.len == 0 || name.len > sizeof(req->path) - dir_len - 2 ||
	    name.value[0] == '.' || memchr(name.value, '/', name.len) ||
	    memchr(name.value, '\0', name.len)) {
		return MGMT_ERR_EINVAL;
	}

	req->path[dir_len] = '/';
	memcpy(&req->path[dir_len + 1], name.value, name.len);
	req->path[dir_len + 1 + name.len] = '\0';
	req->name = &req->path[dir_len + 1];

	return MGMT_ERR_EOK;
}

/* checks that the path is below the mount point without hidden or empty parts */
static int check_path(const struct zcbor_string *path, char *out, size_t size, bool root_ok)
{
	const size_t mount_len = sizeof(MOUNT_POINT) - 1;

	if (!path->value || path->len < mount_len || path->len >= size ||
	    memcmp(path->value, MOUNT_POINT, mount_len) || memchr(path->value, '\0', path->len)) {
		return MGMT_ERR_EINVAL;
	}

	memcpy(out, path->value, path->len);
	out[path->len] = '\0';

	if (path->len == mount_len) {
		return root_ok ? MGMT_ERR_EOK : MGMT_ERR_EINVAL;
	}
	if (out[mount_len] != '/') {
		return MGMT_ERR_EINVAL;
	}
	for (const char *s = &out[mount_len]; *s; s++) {
		if (*s == '/' && (s[1] == '\0' || s[1] == '/' || s[1] == '.')) {
			return MGMT_ERR_EINVAL;
		}
	}

	return MGMT_ERR_EOK;
}

/* {path, skip/size} */
static int decode_path_req(struct smp_streamer *ctxt, struct media_req *req, bool root_ok)
{
	struct zcbor_string path = { 0 };
	size_t decoded;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("path", zcbor_tstr_decode, &path),
		ZCBOR_MAP_DECODE_KEY_DECODER("skip", zcbor_uint32_decode, &req->skip),
		ZCBOR_MAP_DECODE_KEY_DECODER("size", zcbor_uint32_decode, &req->size),
	};

	req->skip = 0;
	req->size = UINT32_MAX;

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded)) {
		return MGMT_ERR_EINVAL;
	}
	return check_path(&path, req->path, sizeof(req->path), root_ok);
}

/* path relative to the mount point */
static const char *relative(const char *path)
{
	return &path[sizeof(MOUNT_POINT)];
}

/* Moves a file or folder and updates the settings, deletes from if to is NULL */
static int move_path(const char *from, const char *to)
{
	display_files_lock(from);
	int rc = to ? fs_rename(from, to) : fs_unlink(from);
	display_files_unlock();
	if (rc == 0) {
		badge_settings_path_moved(relative(from), to ? relative(to) : NULL);
	}
	return rc;
}

static int commit_upload(const char *to)
{
	display_files_lock(to);
	int rc = fs_rename(UPLOAD_PATH, to);
	display_files_unlock();
	return rc;
}

static int media_info(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct fs_statvfs st;
	int rc = fs_statvfs(MOUNT_POINT, &st);
	bool ok;

	if (rc) {
		return to_mgmt_err(rc);
	}

	/* littlefs may count blocks twice, so f_bfree could be wrapped */
	if (st.f_bfree > st.f_blocks) {
		st.f_bfree = 0;
	}

	ok = zcbor_tstr_put_lit(zse, "block") && zcbor_uint32_put(zse, st.f_frsize) &&
	     zcbor_tstr_put_lit(zse, "blocks") && zcbor_uint32_put(zse, st.f_blocks) &&
	     zcbor_tstr_put_lit(zse, "free") && zcbor_uint32_put(zse, st.f_bfree);

	return MGMT_RETURN_CHECK(ok);
}

static int media_list(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct media_req req;
	struct fs_dir_t dir;
	uint32_t index = 0;
	bool more = false;
	bool ok;
	int rc = decode_req(ctxt, &req, false);

	if (rc) {
		return rc;
	}

	ok = zcbor_tstr_put_lit(zse, "files") && zcbor_list_start_encode(zse, 2 * LIST_PAGE);

	fs_dir_t_init(&dir);
	rc = fs_opendir(&dir, req.path);
	if (rc == 0) {
		while (ok && (rc = fs_readdir(&dir, &entry)) == 0 && entry.name[0]) {
			if (entry.type != FS_DIR_ENTRY_FILE || index++ < req.skip) {
				continue;
			}
			if (index > req.skip + LIST_PAGE) {
				more = true;
				break;
			}
			ok = zcbor_tstr_put_term(zse, entry.name, sizeof(entry.name)) &&
			     zcbor_uint32_put(zse, entry.size);
		}
		(void)fs_closedir(&dir);
	}

	if (rc && rc != -ENOENT) {
		return to_mgmt_err(rc);
	}

	ok = ok && zcbor_list_end_encode(zse, 2 * LIST_PAGE);
	if (more) {
		ok = ok && zcbor_tstr_put_lit(zse, "next") &&
		     zcbor_uint32_put(zse, req.skip + LIST_PAGE);
	}

	return MGMT_RETURN_CHECK(ok);
}

static int media_prepare(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_req(ctxt, &req, false);

	if (rc) {
		return rc;
	}

	rc = fs_unlink(UPLOAD_PATH);
	if (rc && rc != -ENOENT) {
		return to_mgmt_err(rc);
	}

	rc = fs_stat(req.path, &entry);
	if (rc == -ENOENT) {
		rc = fs_mkdir(req.path);
	}

	return to_mgmt_err(rc);
}

static int media_commit(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_req(ctxt, &req, true);

	if (rc) {
		return rc;
	}

	rc = fs_stat(UPLOAD_PATH, &entry);
	if (rc) {
		return to_mgmt_err(rc);
	}

	/* detects a full disk, the stock group ignores errors on close */
	if (entry.size != req.size) {
		return MGMT_ERR_EBADSTATE;
	}

	return to_mgmt_err(commit_upload(req.path));
}

static int media_walk(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct media_req req;
	struct fs_dir_t dir;
	uint32_t index = 0;
	bool more = false;
	bool ok;
	int rc = decode_path_req(ctxt, &req, true);

	if (rc) {
		return rc;
	}

	ok = zcbor_tstr_put_lit(zse, "entries") && zcbor_list_start_encode(zse, 3 * LIST_PAGE);

	fs_dir_t_init(&dir);
	rc = fs_opendir(&dir, req.path);
	if (rc == 0) {
		while (ok && (rc = fs_readdir(&dir, &entry)) == 0 && entry.name[0]) {
			if (entry.name[0] == '.' || index++ < req.skip) {
				continue;
			}
			if (index > req.skip + LIST_PAGE) {
				more = true;
				break;
			}
			ok = zcbor_tstr_put_term(zse, entry.name, sizeof(entry.name)) &&
			     zcbor_bool_put(zse, entry.type == FS_DIR_ENTRY_DIR) &&
			     zcbor_uint32_put(zse, entry.size);
		}
		(void)fs_closedir(&dir);
	}

	if (rc) {
		return to_mgmt_err(rc);
	}

	ok = ok && zcbor_list_end_encode(zse, 3 * LIST_PAGE);
	if (more) {
		ok = ok && zcbor_tstr_put_lit(zse, "next") &&
		     zcbor_uint32_put(zse, req.skip + LIST_PAGE);
	}

	return MGMT_RETURN_CHECK(ok);
}

static int media_put(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_path_req(ctxt, &req, false);

	if (rc) {
		return rc;
	}

	rc = fs_stat(UPLOAD_PATH, &entry);
	if (rc) {
		return to_mgmt_err(rc);
	}
	if (entry.size != req.size) {
		return MGMT_ERR_EBADSTATE;
	}

	/* create missing parent folders */
	for (char *s = &req.path[sizeof(MOUNT_POINT)]; (s = strchr(s, '/')) != NULL; s++) {
		*s = '\0';
		rc = fs_mkdir(req.path);
		*s = '/';
		if (rc && rc != -EEXIST) {
			return to_mgmt_err(rc);
		}
	}

	rc = fs_stat(req.path, &entry);
	if (rc == 0 && entry.type == FS_DIR_ENTRY_DIR) {
		return MGMT_ERR_EBADSTATE;
	}

	return to_mgmt_err(commit_upload(req.path));
}

static int media_delete(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_req(ctxt, &req, true);

	return rc ? rc : to_mgmt_err(move_path(req.path, NULL));
}

static int media_mkdir(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_path_req(ctxt, &req, false);

	return rc ? rc : to_mgmt_err(fs_mkdir(req.path));
}

static int media_remove(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_path_req(ctxt, &req, false);

	return rc ? rc : to_mgmt_err(move_path(req.path, NULL));
}

static int media_rename(struct smp_streamer *ctxt)
{
	struct zcbor_string from_str = { 0 };
	struct zcbor_string to_str = { 0 };
	char from[CONFIG_MCUMGR_GRP_FS_PATH_LEN + 1];
	char to[CONFIG_MCUMGR_GRP_FS_PATH_LEN + 1];
	size_t decoded;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("from", zcbor_tstr_decode, &from_str),
		ZCBOR_MAP_DECODE_KEY_DECODER("to", zcbor_tstr_decode, &to_str),
	};

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded) ||
	    check_path(&from_str, from, sizeof(from), false) ||
	    check_path(&to_str, to, sizeof(to), false)) {
		return MGMT_ERR_EINVAL;
	}

	size_t from_len = strlen(from);
	/* a folder cannot be moved into itself */
	if (strncmp(to, from, from_len) == 0 && (to[from_len] == '/' || to[from_len] == '\0')) {
		return MGMT_ERR_EINVAL;
	}
	/* littlefs would silently overwrite an existing file */
	int rc = fs_stat(to, &entry);
	if (rc == 0) {
		return MGMT_ERR_EBADSTATE;
	}
	if (rc != -ENOENT) {
		return to_mgmt_err(rc);
	}

	return to_mgmt_err(move_path(from, to));
}

static int media_preview(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct zcbor_string data = { 0 };
	uint32_t off = UINT32_MAX;
	uint32_t len = UINT32_MAX;
	size_t decoded;
	int rc;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("off", zcbor_uint32_decode, &off),
		ZCBOR_MAP_DECODE_KEY_DECODER("len", zcbor_uint32_decode, &len),
		ZCBOR_MAP_DECODE_KEY_DECODER("data", zcbor_bstr_decode, &data),
	};

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded)) {
		return MGMT_ERR_EINVAL;
	}

	if (len == 0) {
		preview_end();
		return MGMT_ERR_EOK;
	}

	rc = preview_receive(off, len, data.value, data.len);
	if (rc < 0) {
		return rc == -EFBIG ? MGMT_ERR_ENOMEM :
		       rc == -EBUSY ? MGMT_ERR_EBUSY : MGMT_ERR_EINVAL;
	}

	return MGMT_RETURN_CHECK(zcbor_tstr_put_lit(zse, "off") && zcbor_uint32_put(zse, rc));
}

static int media_run(struct smp_streamer *ctxt)
{
	struct media_req req;
	int rc = decode_req(ctxt, &req, true);

	if (rc) {
		return rc;
	}
	rc = display_run_script(req.dir, req.name);
	return rc == -EINVAL ? MGMT_ERR_EINVAL : to_mgmt_err(rc);
}

static int media_script_status(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	char path[64];
	char error[160];
	bool running = script_status(path, sizeof(path), error, sizeof(error));
	bool ok;

	ok = zcbor_tstr_put_lit(zse, "running") && zcbor_bool_put(zse, running) &&
	     zcbor_tstr_put_lit(zse, "path") && zcbor_tstr_put_term(zse, path, sizeof(path)) &&
	     zcbor_tstr_put_lit(zse, "error") && zcbor_tstr_put_term(zse, error, sizeof(error));

	return MGMT_RETURN_CHECK(ok);
}

static int media_format(struct smp_streamer *ctxt)
{
	ARG_UNUSED(ctxt);
	/* The restart would revert an update that is still on trial */
	if (!IS_ENABLED(CONFIG_MCUBOOT_BOOTLOADER_MODE_FIRMWARE_UPDATER) && !boot_is_img_confirmed()) {
		return MGMT_ERR_EBUSY;
	}
	storage_format_request();
	return MGMT_ERR_EOK;
}

static int media_settings(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct badge_settings s;
	char name[BADGE_NAME_MAX + 1];
	bool ok;

	badge_settings_get(&s);
	bluetooth_default_name(name, sizeof(name));
	ok = zcbor_tstr_put_lit(zse, "brightness") && zcbor_uint32_put(zse, s.brightness) &&
	     zcbor_tstr_put_lit(zse, "name") && zcbor_tstr_put_term(zse, s.name, sizeof(s.name)) &&
	     zcbor_tstr_put_lit(zse, "default") && zcbor_tstr_put_term(zse, name, sizeof(name)) &&
	     zcbor_tstr_put_lit(zse, "max") && zcbor_uint32_put(zse, BADGE_NAME_MAX) &&
	     zcbor_tstr_put_lit(zse, "default_file") &&
	     zcbor_tstr_put_term(zse, s.default_file, sizeof(s.default_file)) &&
	     zcbor_tstr_put_lit(zse, "path_max") && zcbor_uint32_put(zse, BADGE_PATH_MAX);
#ifdef CONFIG_BADGE_ACCEL
	ok = ok && zcbor_tstr_put_lit(zse, "accel") &&
	     zcbor_bstr_encode_ptr(zse, (const char *)s.accel, sizeof(s.accel)) &&
	     zcbor_tstr_put_lit(zse, "accel_rate") && zcbor_uint32_put(zse, accel_rate()) &&
	     zcbor_tstr_put_lit(zse, "beat") &&
	     zcbor_bstr_encode_ptr(zse, (const char *)s.beat, sizeof(s.beat));
#endif
#ifdef CONFIG_BADGE_FUEL_GAUGE
	ok = ok && zcbor_tstr_put_lit(zse, "fast_charging") && zcbor_bool_put(zse, s.fast_charging) &&
	     zcbor_tstr_put_lit(zse, "charging_led") && zcbor_bool_put(zse, s.charging_led);
#endif
#ifdef CONFIG_BADGE_CHAOS_COMM
	ok = ok && zcbor_tstr_put_lit(zse, "chaos_comm") && zcbor_bool_put(zse, s.chaos_comm) &&
	     zcbor_tstr_put_lit(zse, "receive_scripts") && zcbor_bool_put(zse, s.receive_scripts);
#endif

	return MGMT_RETURN_CHECK(ok);
}

static int media_settings_set(struct smp_streamer *ctxt)
{
	struct zcbor_string name = { 0 };
	struct zcbor_string file = { 0 };
	struct zcbor_string accel = { 0 };
	struct zcbor_string beat = { 0 };
	uint32_t brightness = 0;
	bool fast_charging = false;
	bool charging_led = false;
	bool chaos_comm = false;
	bool receive_scripts = false;
	size_t decoded;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("brightness", zcbor_uint32_decode, &brightness),
		ZCBOR_MAP_DECODE_KEY_DECODER("name", zcbor_tstr_decode, &name),
		ZCBOR_MAP_DECODE_KEY_DECODER("default_file", zcbor_tstr_decode, &file),
		ZCBOR_MAP_DECODE_KEY_DECODER("accel", zcbor_bstr_decode, &accel),
		ZCBOR_MAP_DECODE_KEY_DECODER("fast_charging", zcbor_bool_decode, &fast_charging),
		ZCBOR_MAP_DECODE_KEY_DECODER("charging_led", zcbor_bool_decode, &charging_led),
		ZCBOR_MAP_DECODE_KEY_DECODER("chaos_comm", zcbor_bool_decode, &chaos_comm),
		ZCBOR_MAP_DECODE_KEY_DECODER("receive_scripts", zcbor_bool_decode,
					     &receive_scripts),
		ZCBOR_MAP_DECODE_KEY_DECODER("beat", zcbor_bstr_decode, &beat),
	};

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded)) {
		return MGMT_ERR_EINVAL;
	}
	/* check everything before changing anything */
	if ((fields[0].found && brightness > 100) ||
	    (fields[1].found && !badge_name_valid(name.value, name.len)) ||
	    (fields[2].found && !badge_path_valid(file.value, file.len))) {
		return MGMT_ERR_EINVAL;
	}
	if ((fields[3].found || fields[8].found) && !IS_ENABLED(CONFIG_BADGE_ACCEL)) {
		return MGMT_ERR_ENOTSUP;
	}
	if ((fields[4].found || fields[5].found) && !IS_ENABLED(CONFIG_BADGE_FUEL_GAUGE)) {
		return MGMT_ERR_ENOTSUP;
	}
	if ((fields[6].found || fields[7].found) && !IS_ENABLED(CONFIG_BADGE_CHAOS_COMM)) {
		return MGMT_ERR_ENOTSUP;
	}
	if ((fields[3].found && !badge_accel_valid(accel.value, accel.len)) ||
	    (fields[8].found && !badge_beat_valid(beat.value, beat.len))) {
		return MGMT_ERR_EINVAL;
	}
	if (fields[0].found) {
		badge_settings_set_brightness(brightness);
	}
	if (fields[1].found) {
		badge_settings_set_name(name.value, name.len);
	}
	if (fields[2].found) {
		badge_settings_set_default(file.value, file.len);
	}
	if (fields[3].found) {
		badge_settings_set_accel(accel.value, accel.len);
	}
	if (fields[4].found) {
		badge_settings_set_fast_charging(fast_charging);
	}
	if (fields[5].found) {
		badge_settings_set_charging_led(charging_led);
	}
	if (fields[6].found) {
		badge_settings_set_chaos_comm(chaos_comm);
	}
#ifdef CONFIG_BADGE_CHAOS_COMM
	if (fields[7].found) {
		badge_settings_set_receive_scripts(receive_scripts);
	}
#endif
	if (fields[8].found) {
		badge_settings_set_beat(beat.value, beat.len);
	}

	return MGMT_ERR_EOK;
}

static int media_battery(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct battery_state battery;
	bool ok;

	battery_get(&battery);
	ok = zcbor_tstr_put_lit(zse, "usb") && zcbor_bool_put(zse, battery.usb);
	if (battery.valid) {
		ok = ok && zcbor_tstr_put_lit(zse, "mv") && zcbor_uint32_put(zse, battery.mv) &&
		     zcbor_tstr_put_lit(zse, "percent") && zcbor_uint32_put(zse, battery.percent);
	}
	if (battery.valid && battery.usb) {
		ok = ok && zcbor_tstr_put_lit(zse, "charging") && zcbor_bool_put(zse, battery.charging);
	}

	return MGMT_RETURN_CHECK(ok);
}

#ifdef CONFIG_BADGE_CHAOS_COMM

static int media_blocked(struct smp_streamer *ctxt)
{
	zcbor_state_t *zse = ctxt->writer->zs;
	struct blocked_script script;
	uint32_t skip = 0;
	size_t decoded;
	bool ok;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("skip", zcbor_uint32_decode, &skip),
	};

	if (zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded)) {
		return MGMT_ERR_EINVAL;
	}

	ok = zcbor_tstr_put_lit(zse, "scripts") && zcbor_list_start_encode(zse, 2 * LIST_PAGE);
	for (size_t i = 0; ok && i < LIST_PAGE && badge_settings_blocked_script(skip + i, &script);
	     i++) {
		ok = zcbor_tstr_put_term(zse, script.name, sizeof(script.name)) &&
		     zcbor_bstr_encode_ptr(zse, (const char *)script.hash, sizeof(script.hash));
	}
	ok = ok && zcbor_list_end_encode(zse, 2 * LIST_PAGE);
	if (badge_settings_blocked_script(skip + LIST_PAGE, &script)) {
		ok = ok && zcbor_tstr_put_lit(zse, "next") && zcbor_uint32_put(zse, skip + LIST_PAGE);
	}

	return MGMT_RETURN_CHECK(ok);
}

/* {name, hash}, with name NULL only {hash} */
static bool decode_script(struct smp_streamer *ctxt, struct zcbor_string *name,
			  struct zcbor_string *hash)
{
	struct zcbor_string unused = { 0 };
	size_t decoded;

	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("hash", zcbor_bstr_decode, hash),
		ZCBOR_MAP_DECODE_KEY_DECODER("name", zcbor_tstr_decode, name ? name : &unused),
	};

	return !zcbor_map_decode_bulk(ctxt->reader->zs, fields, ARRAY_SIZE(fields), &decoded) &&
	       hash->len == SCRIPT_HASH_LEN && (!name || name->len);
}

static int media_block(struct smp_streamer *ctxt)
{
	struct zcbor_string name = { 0 };
	struct zcbor_string hash = { 0 };

	if (!decode_script(ctxt, &name, &hash) ||
	    badge_settings_block_script(name.value, name.len, hash.value)) {
		return MGMT_ERR_EINVAL;
	}
	return MGMT_ERR_EOK;
}

static int media_unblock(struct smp_streamer *ctxt)
{
	struct zcbor_string hash = { 0 };

	if (!decode_script(ctxt, NULL, &hash)) {
		return MGMT_ERR_EINVAL;
	}
	return to_mgmt_err(badge_settings_unblock_script(hash.value));
}

#endif

static const struct mgmt_handler media_handlers[] = {
	{ .mh_read = media_info },
	{ .mh_read = media_list },
	{ .mh_write = media_prepare },
	{ .mh_write = media_commit },
	{ .mh_write = media_delete },
	{ .mh_write = media_preview },
	{ .mh_read = media_walk },
	{ .mh_write = media_put },
	{ .mh_write = media_run },
	{ .mh_read = media_script_status },
	{ .mh_write = media_format },
	{ .mh_read = media_settings },
	{ .mh_write = media_settings_set },
	{ .mh_read = media_battery },
	{ .mh_write = media_mkdir },
	{ .mh_write = media_remove },
	{ .mh_write = media_rename },
#ifdef CONFIG_BADGE_CHAOS_COMM
	{ .mh_read = media_blocked },
	{ .mh_write = media_block },
	{ .mh_write = media_unblock },
#endif
};

static struct mgmt_group media_group = {
	.mg_handlers = media_handlers,
	.mg_handlers_count = ARRAY_SIZE(media_handlers),
	.mg_group_id = MEDIA_GROUP_ID,
};

static void media_mgmt_register(void)
{
	mgmt_register_group(&media_group);
}

MCUMGR_HANDLER_DEFINE(media_mgmt, media_mgmt_register);
