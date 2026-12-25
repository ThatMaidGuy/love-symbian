// Minimal mpg123 API subset implemented on top of the single-header dr_mp3
// decoder.  Used by LÖVE's Mpg123Decoder for MP3 playback on Symbian.

#include "mpg123.h"

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vector>

struct mpg123_handle_struct
{
	drmp3 mp3;
	bool inited = false;
	bool dataOwned = false;
	std::vector<unsigned char> data;
	std::vector<int16_t> temp;
	int nativeChannels = 1;
	int outChannels = 1;
	long sampleRate = 44100;
	bool eof = false;
	int lastError = MPG123_OK;
	mpg123_read_cb readCb = nullptr;
	mpg123_seek_cb seekCb = nullptr;
	mpg123_cleanup_cb cleanupCb = nullptr;
	void *udata = nullptr;
};

extern "C" {

int mpg123_init(void) { return MPG123_OK; }
void mpg123_exit(void) {}

mpg123_handle *mpg123_new(const char * /*decoder*/, int *error)
{
	mpg123_handle *mh = new mpg123_handle();
	if (error)
		*error = MPG123_OK;
	return mh;
}

void mpg123_delete(mpg123_handle *mh)
{
	if (!mh)
		return;
	if (mh->inited)
		drmp3_uninit(&mh->mp3);
	delete mh;
}

int mpg123_param(mpg123_handle * /*mh*/, int /*type*/, long /*value*/, double /*fvalue*/)
{
	return MPG123_OK;
}

int mpg123_replace_reader_handle(mpg123_handle *mh, mpg123_read_cb read_cb, mpg123_seek_cb seek_cb, mpg123_cleanup_cb cleanup_cb)
{
	if (!mh)
		return MPG123_ERR;
	mh->readCb = read_cb;
	mh->seekCb = seek_cb;
	mh->cleanupCb = cleanup_cb;
	return MPG123_OK;
}

int mpg123_open_handle(mpg123_handle *mh, void *udata)
{
	if (!mh || !mh->readCb || !mh->seekCb)
		return MPG123_ERR;
	mh->udata = udata;

	// The LÖVE DecoderFile is memory-backed. Pull all compressed bytes via
	// the callbacks so dr_mp3 can operate on a contiguous memory block.
	if (mh->seekCb(udata, 0, SEEK_SET) < 0)
		return MPG123_ERR;
	unsigned char chunk[4096];
	mh->data.clear();
	while (true)
	{
		ssize_t n = mh->readCb(udata, chunk, sizeof(chunk));
		if (n < 0)
			return MPG123_ERR;
		if (n == 0)
			break;
		mh->data.insert(mh->data.end(), chunk, chunk + n);
		if (mh->data.size() > 128u * 1024u * 1024u)
			return MPG123_ERR;
	}
	if (mh->data.empty())
		return MPG123_ERR;

	if (!drmp3_init_memory(&mh->mp3, &mh->data[0], mh->data.size(), nullptr))
		return MPG123_ERR;
	mh->inited = true;
	mh->dataOwned = false;
	mh->nativeChannels = (int) mh->mp3.channels;
	if (mh->nativeChannels < 1)
		mh->nativeChannels = 1;
	mh->outChannels = mh->nativeChannels;
	mh->sampleRate = (long) mh->mp3.sampleRate;
	if (mh->sampleRate <= 0)
		mh->sampleRate = 44100;
	// Probe the stream to ensure channel/sample-rate metadata is populated.
	if (mh->mp3.channels == 0)
	{
		int16_t probe[64];
		drmp3_read_pcm_frames_s16(&mh->mp3, 1, probe);
		mh->nativeChannels = (int) mh->mp3.channels;
		if (mh->nativeChannels < 1)
			mh->nativeChannels = 1;
		mh->outChannels = mh->nativeChannels;
		mh->sampleRate = (long) mh->mp3.sampleRate;
		drmp3_seek_to_pcm_frame(&mh->mp3, 0);
	}
	mh->eof = false;
	return MPG123_OK;
}

int mpg123_getformat(mpg123_handle *mh, long *rate, int *channels, int *encoding)
{
	if (!mh || !mh->inited)
		return MPG123_ERR;
	if (rate)
		*rate = mh->sampleRate;
	if (channels)
		*channels = mh->nativeChannels;
	if (encoding)
		*encoding = MPG123_ENC_SIGNED_16;
	return MPG123_OK;
}

int mpg123_format_none(mpg123_handle *mh)
{
	return mh ? MPG123_OK : MPG123_ERR;
}

int mpg123_format(mpg123_handle *mh, long /*rate*/, int channels, int /*encodings*/)
{
	if (!mh)
		return MPG123_ERR;
	if (channels == 1 || channels == 2)
		mh->outChannels = channels;
	return MPG123_OK;
}

int mpg123_read(mpg123_handle *mh, unsigned char *outmemory, size_t outmemsize, size_t *done)
{
	if (done)
		*done = 0;
	if (!mh || !mh->inited || !outmemory || outmemsize < 2)
		return MPG123_ERR;

	int outCh = mh->outChannels;
	if (outCh < 1)
		outCh = 1;
	size_t bytesPerFrame = (size_t) outCh * 2;
	size_t framesWanted = outmemsize / bytesPerFrame;
	if (framesWanted == 0)
		return MPG123_OK;

	size_t framesRead = 0;
	if (outCh == mh->nativeChannels)
	{
		framesRead = (size_t) drmp3_read_pcm_frames_s16(&mh->mp3, (drmp3_uint64) framesWanted, (drmp3_int16 *) outmemory);
	}
	else
	{
		// Convert mono<->stereo while reading.
		int nativeCh = mh->nativeChannels;
		mh->temp.resize(framesWanted * (size_t) nativeCh);
		size_t rawFrames = (size_t) drmp3_read_pcm_frames_s16(&mh->mp3, (drmp3_uint64) framesWanted, &mh->temp[0]);
		framesRead = rawFrames;
		int16_t *dst = (int16_t *) outmemory;
		if (nativeCh == 1 && outCh == 2)
		{
			for (size_t i = 0; i < rawFrames; i++)
			{
				int16_t v = mh->temp[i];
				dst[i * 2] = v;
				dst[i * 2 + 1] = v;
			}
		}
		else if (nativeCh >= 2 && outCh == 1)
		{
			for (size_t i = 0; i < rawFrames; i++)
			{
				int32_t sum = 0;
				for (int c = 0; c < nativeCh; c++)
					sum += mh->temp[i * nativeCh + c];
				dst[i] = (int16_t) (sum / nativeCh);
			}
		}
		else
		{
			framesRead = 0;
		}
	}

	size_t bytes = framesRead * bytesPerFrame;
	if (done)
		*done = bytes;

	if (framesRead == 0)
		return MPG123_DONE;
	if (framesRead < (size_t) framesWanted)
	{
		mh->eof = true;
		return MPG123_DONE;
	}
	return MPG123_OK;
}

int mpg123_info(mpg123_handle *mh, struct mpg123_frameinfo *info)
{
	if (!mh || !info)
		return MPG123_ERR;
	memset(info, 0, sizeof(*info));
	info->samplerate = mh->sampleRate;
	info->stereo = (mh->nativeChannels == 2) ? 1 : 0;
	return MPG123_OK;
}

off_t mpg123_seek(mpg123_handle *mh, off_t sampleoff, int whence)
{
	if (!mh || !mh->inited || sampleoff < 0)
		return MPG123_ERR;
	if (whence != SEEK_SET)
		return MPG123_ERR;
	drmp3_uint64 target = (drmp3_uint64) sampleoff;
	if (!drmp3_seek_to_pcm_frame(&mh->mp3, target))
		return MPG123_ERR;
	mh->eof = false;
	return (off_t) target;
}

off_t mpg123_length(mpg123_handle *mh)
{
	if (!mh || !mh->inited)
		return MPG123_ERR;
	drmp3_uint64 n = drmp3_get_pcm_frame_count(&mh->mp3);
	if (n == 0)
		return MPG123_ERR;
	return (off_t) n;
}

int mpg123_scan(mpg123_handle *mh)
{
	return (mh && mh->inited) ? MPG123_OK : MPG123_ERR;
}

const char *mpg123_strerror(mpg123_handle * /*mh*/)
{
	return "mpg123 error";
}

} // extern "C"
