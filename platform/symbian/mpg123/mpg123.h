#ifndef LOVE_SYMBIAN_MPG123_H
#define LOVE_SYMBIAN_MPG123_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mpg123_handle_struct mpg123_handle;

struct mpg123_frameinfo
{
	int version;
	int layer;
	long bitrate;
	long samplerate;
	int mode;
	int mode_ext;
	int framesize;
	int vbr;
	int stereo;
};

enum {
	MPG123_OK = 0,
	MPG123_DONE = -12,
	MPG123_NEW_FORMAT = -11,
	MPG123_NEED_MORE = -10,
	MPG123_ERR = -1
};

enum {
	MPG123_MONO = 1,
	MPG123_STEREO = 2
};

enum {
	MPG123_FLAGS = 1,
	MPG123_ADD_FLAGS = 2,
	MPG123_QUIET = 0x20,
	MPG123_FORCE_STEREO = 0x40,
	MPG123_MONO_MIX = 0x80,
	MPG123_ENC_SIGNED_16 = 0x91
};

typedef ssize_t (*mpg123_read_cb)(void *udata, void *buffer, size_t count);
typedef off_t (*mpg123_seek_cb)(void *udata, off_t offset, int whence);
typedef void (*mpg123_cleanup_cb)(void *udata);

int mpg123_init(void);
void mpg123_exit(void);
mpg123_handle *mpg123_new(const char *decoder, int *error);
void mpg123_delete(mpg123_handle *mh);
int mpg123_param(mpg123_handle *mh, int type, long value, double fvalue);
int mpg123_replace_reader_handle(mpg123_handle *mh, mpg123_read_cb read_cb, mpg123_seek_cb seek_cb, mpg123_cleanup_cb cleanup_cb);
int mpg123_open_handle(mpg123_handle *mh, void *udata);
int mpg123_getformat(mpg123_handle *mh, long *rate, int *channels, int *encoding);
int mpg123_format_none(mpg123_handle *mh);
int mpg123_format(mpg123_handle *mh, long rate, int channels, int encodings);
int mpg123_read(mpg123_handle *mh, unsigned char *outmemory, size_t outmemsize, size_t *done);
int mpg123_info(mpg123_handle *mh, struct mpg123_frameinfo *info);
off_t mpg123_seek(mpg123_handle *mh, off_t sampleoff, int whence);
off_t mpg123_length(mpg123_handle *mh);
int mpg123_scan(mpg123_handle *mh);
const char *mpg123_strerror(mpg123_handle *mh);

#ifdef __cplusplus
}
#endif

#endif
