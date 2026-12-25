// Minimal OpenAL 1.1 + ALC implementation for LÖVE's OpenAL audio backend
// on Symbian^3, backed by CMdaAudioOutputStream and a small software mixer.
//
// Supported: mono/stereo 8/16-bit PCM buffers, static + streaming/queueable
// sources, pitch (linear resampling), gain, looping, pause/resume/stop, seek
// and sample offset queries, basic distance attenuation.  EFX effects
// (reverb, chorus, distortion, echo, flanger, ring modulator, compressor,
// equalizer) and filters (lowpass/highpass/bandpass) are approximated in the
// software mixer.  Capture devices are emulated via CMdaAudioInputStream.

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#include <e32base.h>
#include <e32std.h>
#include <mdaaudiooutputstream.h>
#include <mdaaudioinputstream.h>
#include <mda/common/audio.h>
#include <mmf/common/mmfutilities.h>

#include <pthread.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vector>

extern "C" void al_mix(int16_t *out, int frames);

namespace
{

const int OUT_RATE = 44100;
const int OUT_CHANNELS = 2;
const float PI_F = 3.14159265358979323846f;
const int MAX_SENDS = 4;
const int MAX_SLOTS = 64;
const int REV_COMBS = 4;
const int REV_ALLPASS = 2;

pthread_mutex_t g_al_lock;
bool g_al_lock_ready = false;

void ensure_lock()
{
	if (!g_al_lock_ready)
	{
		pthread_mutex_init(&g_al_lock, nullptr);
		g_al_lock_ready = true;
	}
}

void al_lock() { ensure_lock(); pthread_mutex_lock(&g_al_lock); }
void al_unlock() { pthread_mutex_unlock(&g_al_lock); }

ALenum g_al_error = AL_NO_ERROR;
ALCenum g_alc_error = ALC_NO_ERROR;

void set_al_error(ALenum err)
{
	if (g_al_error == AL_NO_ERROR)
		g_al_error = err;
}

struct ALBuffer
{
	bool used = false;
	ALenum format = 0;
	int freq = 0;
	int channels = 0;
	int bits = 0;
	int frames = 0;
	std::vector<unsigned char> data;
};

struct ALSend
{
	ALuint slot = 0;   // auxiliary effect slot ID (0 = disabled)
	ALuint filter = 0; // send filter ID (0 = none)
};

struct ALSource
{
	bool used = false;
	ALuint state = AL_INITIAL;
	ALuint buffer = 0; // static single buffer (0 for queueing sources)
	std::vector<ALuint> queue;
	size_t processed = 0; // number of fully consumed buffers at queue front
	double pos = 0.0;     // position in frames inside current buffer

	ALfloat pitch = 1.0f;
	ALfloat gain = 1.0f;
	ALfloat minGain = 0.0f;
	ALfloat maxGain = 1.0f;
	ALfloat referenceDistance = 1.0f;
	ALfloat rolloffFactor = 1.0f;
	ALfloat maxDistance = 1.0e30f;
	ALfloat coneOuterGain = 0.0f;
	ALfloat position[3] = {0.0f, 0.0f, 0.0f};
	ALfloat velocity[3] = {0.0f, 0.0f, 0.0f};
	ALfloat direction[3] = {0.0f, 0.0f, 0.0f};
	bool looping = false;
	bool relative = false;

	ALuint directFilter = 0;
	ALSend sends[MAX_SENDS];
	float directState[2][4] = {{0.0f}};
	float sendState[MAX_SENDS][2][4] = {{{0.0f}}};
};

std::vector<ALBuffer> g_buffers;
std::vector<ALSource> g_sources;

struct ALFilter
{
	bool used = false;
	ALenum type = AL_FILTER_NULL;
	float gain = 1.0f;
	float gainhf = 1.0f;
	float gainlf = 1.0f;
	// Precomputed one-pole sections (lowpass at 5 kHz, highpass at 250 Hz).
	float lp_b0 = 1.0f, lp_b1 = 0.0f, lp_a1 = 0.0f;
	float hp_b0 = 0.0f, hp_b1 = 0.0f, hp_a1 = 0.0f;
};

struct ALEffect
{
	bool used = false;
	ALenum type = AL_EFFECT_NULL;
	float params[16] = {0.0f};
	unsigned rev = 1;
};

struct SlotDSP;

struct ALSlot
{
	bool used = false;
	ALuint effect = 0;
	float gain = 1.0f;
	SlotDSP *dsp = nullptr;
};

std::vector<ALFilter> g_filters;
std::vector<ALEffect> g_effects;
std::vector<ALSlot> g_slots;

ALFilter *get_filter(ALuint id)
{
	if (id == 0 || id > g_filters.size())
		return nullptr;
	ALFilter &f = g_filters[id - 1];
	return f.used ? &f : nullptr;
}

ALEffect *get_effect(ALuint id)
{
	if (id == 0 || id > g_effects.size())
		return nullptr;
	ALEffect &e = g_effects[id - 1];
	return e.used ? &e : nullptr;
}

ALSlot *get_slot(ALuint id)
{
	if (id == 0 || id > g_slots.size())
		return nullptr;
	ALSlot &sl = g_slots[id - 1];
	return sl.used ? &sl : nullptr;
}

// Lowpass: DC gain = gain, HF gain = gainhf.
// Highpass: DC gain = gainlf, HF gain = gain.
static void filter_update(ALFilter &f)
{
	const float lpFc = 5000.0f;
	const float hpFc = 250.0f;
	float t = tanf(PI_F * lpFc / (float) OUT_RATE);
	float den = t + 1.0f;
	f.lp_b0 = (f.gain * t + f.gainhf) / den;
	f.lp_b1 = (f.gain * t - f.gainhf) / den;
	f.lp_a1 = (t - 1.0f) / den;
	t = tanf(PI_F * hpFc / (float) OUT_RATE);
	den = t + 1.0f;
	f.hp_b0 = (f.gainlf * t + f.gain) / den;
	f.hp_b1 = (f.gainlf * t - f.gain) / den;
	f.hp_a1 = (t - 1.0f) / den;
}

static inline float filter_process(const ALFilter &f, float state[4], float x)
{
	if (f.type == AL_FILTER_LOWPASS)
	{
		float y = f.lp_b0 * x + f.lp_b1 * state[0] - f.lp_a1 * state[1];
		state[0] = x;
		state[1] = y;
		return y;
	}
	if (f.type == AL_FILTER_HIGHPASS)
	{
		float y = f.hp_b0 * x + f.hp_b1 * state[0] - f.hp_a1 * state[1];
		state[0] = x;
		state[1] = y;
		return y;
	}
	if (f.type == AL_FILTER_BANDPASS)
	{
		float y1 = f.hp_b0 * x + f.hp_b1 * state[0] - f.hp_a1 * state[1];
		state[0] = x;
		state[1] = y1;
		float y2 = f.lp_b0 * y1 + f.lp_b1 * state[2] - f.lp_a1 * state[3];
		state[2] = y1;
		state[3] = y2;
		return y2;
	}
	return x;
}

struct ALListener
{
	ALfloat gain = 1.0f;
	ALfloat position[3] = {0.0f, 0.0f, 0.0f};
	ALfloat velocity[3] = {0.0f, 0.0f, 0.0f};
	ALfloat orientation[6] = {0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f};
	ALenum distanceModel = AL_INVERSE_DISTANCE_CLAMPED;
	ALfloat dopplerFactor = 1.0f;
};

ALListener g_listener;

ALBuffer *get_buffer(ALuint id)
{
	if (id == 0 || id > g_buffers.size())
		return nullptr;
	ALBuffer &b = g_buffers[id - 1];
	return b.used ? &b : nullptr;
}

ALSource *get_source(ALuint id)
{
	if (id == 0 || id > g_sources.size())
		return nullptr;
	ALSource &s = g_sources[id - 1];
	return s.used ? &s : nullptr;
}

bool get_format_info(ALenum format, int &channels, int &bits)
{
	switch (format)
	{
	case AL_FORMAT_MONO8: channels = 1; bits = 8; return true;
	case AL_FORMAT_MONO16: channels = 1; bits = 16; return true;
	case AL_FORMAT_STEREO8: channels = 2; bits = 8; return true;
	case AL_FORMAT_STEREO16: channels = 2; bits = 16; return true;
	default: return false;
	}
}

int buffer_bytes_per_frame(const ALBuffer &b)
{
	return b.channels * (b.bits / 8);
}

int buffer_total_frames(const ALSource &s)
{
	int total = 0;
	for (size_t i = 0; i < s.processed && i < s.queue.size(); i++)
	{
		ALBuffer *b = get_buffer(s.queue[i]);
		if (b)
			total += b->frames;
	}
	return total;
}

int source_sample_offset(const ALSource &s)
{
	if (s.buffer != 0)
		return (int) s.pos;
	if (s.queue.empty())
		return 0;
	int total = buffer_total_frames(s);
	return total + (int) s.pos;
}

void source_set_sample_offset(ALSource &s, int offset)
{
	if (offset < 0)
		offset = 0;

	if (s.buffer != 0)
	{
		ALBuffer *b = get_buffer(s.buffer);
		if (b)
		{
			if (offset > b->frames)
				offset = b->frames;
			s.pos = (double) offset;
		}
		return;
	}

	// Offset relative to the start of the whole queued stream.
	int remaining = offset;
	s.processed = 0;
	s.pos = 0.0;
	for (size_t i = 0; i < s.queue.size(); i++)
	{
		ALBuffer *b = get_buffer(s.queue[i]);
		if (!b)
			continue;
		if (remaining <= b->frames)
		{
			s.processed = i;
			s.pos = (double) remaining;
			return;
		}
		remaining -= b->frames;
		s.processed = i + 1;
	}
	if (s.processed >= s.queue.size())
	{
		s.processed = s.queue.size();
		s.pos = 0.0;
	}
}

void source_start_playing(ALSource &s)
{
	if (s.state == AL_PAUSED)
	{
		s.state = AL_PLAYING;
		return;
	}
	// Initial / stopped -> restart from the beginning.
	s.state = AL_PLAYING;
	if (s.buffer != 0)
	{
		s.pos = 0.0;
		if (s.pos >= 0.0 && get_buffer(s.buffer) == nullptr)
			s.state = AL_STOPPED;
	}
	else
	{
		if (s.processed >= s.queue.size())
			s.processed = 0;
		s.pos = 0.0;
		if (s.queue.empty())
			s.state = AL_STOPPED;
	}
}

void source_stop(ALSource &s)
{
	s.state = AL_STOPPED;
	s.pos = 0.0;
	if (s.queue.size() > 0)
		s.processed = s.queue.size();
}

// ---------------------------------------------------------------------------
// EFX DSP state and processing (software approximation of OpenAL EFX)
// ---------------------------------------------------------------------------

struct Biquad
{
	float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
	float x1[2] = {0.0f, 0.0f}, x2[2] = {0.0f, 0.0f};
	float y1[2] = {0.0f, 0.0f}, y2[2] = {0.0f, 0.0f};

	void reset()
	{
		x1[0] = x1[1] = x2[0] = x2[1] = 0.0f;
		y1[0] = y1[1] = y2[0] = y2[1] = 0.0f;
	}

	inline float process(int ch, float x)
	{
		float y = b0 * x + b1 * x1[ch] + b2 * x2[ch] - a1 * y1[ch] - a2 * y2[ch];
		x2[ch] = x1[ch];
		x1[ch] = x;
		y2[ch] = y1[ch];
		y1[ch] = y;
		return y;
	}
};

struct SlotDSP
{
	ALenum type = 0;
	unsigned rev = 0;

	std::vector<float> line[2];
	int linePos = 0;
	int echoDelay = 1;
	int echoLr = 1;
	float dampL = 0.0f, dampR = 0.0f;

	float lfoPhase = 0.0f;
	float ringPhase = 0.0f;
	float ringHpAlpha = 1.0f;
	float hpL = 0.0f, hpR = 0.0f;
	float env = 0.0f;
	float compAttack = 0.0f, compRelease = 0.0f;

	Biquad eq[4];
	Biquad bq1, bq2;

	// Reverb
	float revGain = 0.32f, revReflGain = 0.05f, revDamp = 0.17f;
	std::vector<float> combL[REV_COMBS], combR[REV_COMBS];
	int combPosL[REV_COMBS] = {0}, combPosR[REV_COMBS] = {0};
	float combStoreL[REV_COMBS] = {0}, combStoreR[REV_COMBS] = {0};
	float combFb[REV_COMBS] = {0};
	std::vector<float> apL[REV_ALLPASS], apR[REV_ALLPASS];
	int apPosL[REV_ALLPASS] = {0}, apPosR[REV_ALLPASS] = {0};
};

static inline float clampf(float v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static inline float lin_to_db(float g)
{
	if (g < 0.00001f)
		g = 0.00001f;
	return 20.0f * log10f(g);
}

static void bq_normalize(Biquad &b, float b0, float b1, float b2, float a0, float a1, float a2)
{
	float inv = 1.0f / a0;
	b.b0 = b0 * inv;
	b.b1 = b1 * inv;
	b.b2 = b2 * inv;
	b.a1 = a1 * inv;
	b.a2 = a2 * inv;
}

static void bq_identity(Biquad &b)
{
	b.b0 = 1.0f;
	b.b1 = b.b2 = b.a1 = b.a2 = 0.0f;
}

static void bq_lowpass(Biquad &b, float fc, float q)
{
	fc = clampf(fc, 10.0f, (float) OUT_RATE * 0.45f);
	float w0 = 2.0f * PI_F * fc / (float) OUT_RATE;
	float cw = cosf(w0);
	float sw = sinf(w0);
	float alpha = sw / (2.0f * q);
	bq_normalize(b, (1.0f - cw) * 0.5f, 1.0f - cw, (1.0f - cw) * 0.5f, 1.0f + alpha, -2.0f * cw, 1.0f - alpha);
}

static void bq_peaking(Biquad &b, float fc, float q, float gain_db)
{
	fc = clampf(fc, 10.0f, (float) OUT_RATE * 0.45f);
	float A = powf(10.0f, gain_db / 40.0f);
	float w0 = 2.0f * PI_F * fc / (float) OUT_RATE;
	float cw = cosf(w0);
	float sw = sinf(w0);
	float alpha = sw / (2.0f * q);
	bq_normalize(b, 1.0f + alpha * A, -2.0f * cw, 1.0f - alpha * A, 1.0f + alpha / A, -2.0f * cw, 1.0f - alpha / A);
}

static void bq_lowshelf(Biquad &b, float fc, float q, float gain_db)
{
	fc = clampf(fc, 10.0f, (float) OUT_RATE * 0.45f);
	float A = powf(10.0f, gain_db / 40.0f);
	float w0 = 2.0f * PI_F * fc / (float) OUT_RATE;
	float cw = cosf(w0);
	float sw = sinf(w0);
	float alpha = sw / (2.0f * q);
	float beta = 2.0f * sqrtf(A) * alpha;
	float Ap1 = A + 1.0f, Am1 = A - 1.0f;
	bq_normalize(b,
		A * (Ap1 - Am1 * cw + beta),
		2.0f * A * (Am1 - Ap1 * cw),
		A * (Ap1 - Am1 * cw - beta),
		Ap1 + Am1 * cw + beta,
		-2.0f * (Am1 + Ap1 * cw),
		Ap1 + Am1 * cw - beta);
}

static void bq_highshelf(Biquad &b, float fc, float q, float gain_db)
{
	fc = clampf(fc, 10.0f, (float) OUT_RATE * 0.45f);
	float A = powf(10.0f, gain_db / 40.0f);
	float w0 = 2.0f * PI_F * fc / (float) OUT_RATE;
	float cw = cosf(w0);
	float sw = sinf(w0);
	float alpha = sw / (2.0f * q);
	float beta = 2.0f * sqrtf(A) * alpha;
	float Ap1 = A + 1.0f, Am1 = A - 1.0f;
	bq_normalize(b,
		A * (Ap1 + Am1 * cw + beta),
		-2.0f * A * (Am1 + Ap1 * cw),
		A * (Ap1 + Am1 * cw - beta),
		Ap1 - Am1 * cw + beta,
		2.0f * (Am1 - Ap1 * cw),
		Ap1 - Am1 * cw - beta);
}

static void dsp_free_buffers(SlotDSP &d)
{
	for (int c = 0; c < 2; c++)
		std::vector<float>().swap(d.line[c]);
	for (int c = 0; c < REV_COMBS; c++)
	{
		std::vector<float>().swap(d.combL[c]);
		std::vector<float>().swap(d.combR[c]);
	}
	for (int a = 0; a < REV_ALLPASS; a++)
	{
		std::vector<float>().swap(d.apL[a]);
		std::vector<float>().swap(d.apR[a]);
	}
}

static void dsp_reset_state(SlotDSP &d)
{
	for (int c = 0; c < 2; c++)
		for (size_t i = 0; i < d.line[c].size(); i++)
			d.line[c][i] = 0.0f;
	d.linePos = 0;
	d.dampL = d.dampR = 0.0f;
	d.lfoPhase = d.ringPhase = 0.0f;
	d.hpL = d.hpR = 0.0f;
	d.env = 0.0f;
	for (int i = 0; i < 4; i++)
		d.eq[i].reset();
	d.bq1.reset();
	d.bq2.reset();
	for (int c = 0; c < REV_COMBS; c++)
	{
		for (size_t i = 0; i < d.combL[c].size(); i++) d.combL[c][i] = 0.0f;
		for (size_t i = 0; i < d.combR[c].size(); i++) d.combR[c][i] = 0.0f;
		d.combPosL[c] = d.combPosR[c] = 0;
		d.combStoreL[c] = d.combStoreR[c] = 0.0f;
	}
	for (int a = 0; a < REV_ALLPASS; a++)
	{
		for (size_t i = 0; i < d.apL[a].size(); i++) d.apL[a][i] = 0.0f;
		for (size_t i = 0; i < d.apR[a].size(); i++) d.apR[a][i] = 0.0f;
		d.apPosL[a] = d.apPosR[a] = 0;
	}
}

static void ensure_line(SlotDSP &d, int needed)
{
	if (needed < 8)
		needed = 8;
	if ((int) d.line[0].size() != needed || (int) d.line[1].size() != needed)
	{
		d.line[0].assign(needed, 0.0f);
		d.line[1].assign(needed, 0.0f);
		d.linePos = 0;
		d.dampL = d.dampR = 0.0f;
	}
}

static void dsp_sync(SlotDSP &d, const ALEffect &e)
{
	if (d.rev == e.rev && d.type == e.type && d.rev != 0)
		return;

	bool typeChanged = (d.type != e.type);
	if (typeChanged)
	{
		dsp_free_buffers(d);
		dsp_reset_state(d);
	}
	d.type = e.type;
	d.rev = e.rev;

	const float *p = e.params;
	switch (e.type)
	{
	case AL_EFFECT_REVERB:
	{
		d.revGain = clampf(p[3], 0.0f, 1.0f);
		d.revReflGain = clampf(p[7], 0.0f, 3.16f);
		d.revDamp = clampf(1.0f - p[6], 0.0f, 0.9f);
		ensure_line(d, (int) (0.3f * (float) OUT_RATE) + 8);
		static const int combLensL[REV_COMBS] = {1116, 1277, 1422, 1557};
		static const int combLensR[REV_COMBS] = {1139, 1300, 1445, 1580};
		static const int apLensL[REV_ALLPASS] = {556, 441};
		static const int apLensR[REV_ALLPASS] = {579, 464};
		float decay = p[5] > 0.1f ? p[5] : 0.1f;
		for (int c = 0; c < REV_COMBS; c++)
		{
			if ((int) d.combL[c].size() != combLensL[c])
			{
				d.combL[c].assign(combLensL[c], 0.0f);
				d.combPosL[c] = 0;
				d.combStoreL[c] = 0.0f;
			}
			if ((int) d.combR[c].size() != combLensR[c])
			{
				d.combR[c].assign(combLensR[c], 0.0f);
				d.combPosR[c] = 0;
				d.combStoreR[c] = 0.0f;
			}
			float g = powf(10.0f, -(3.0f * (float) combLensL[c]) / (decay * (float) OUT_RATE));
			if (g > 0.9995f)
				g = 0.9995f;
			d.combFb[c] = g;
		}
		for (int a = 0; a < REV_ALLPASS; a++)
		{
			if ((int) d.apL[a].size() != apLensL[a])
			{
				d.apL[a].assign(apLensL[a], 0.0f);
				d.apPosL[a] = 0;
			}
			if ((int) d.apR[a].size() != apLensR[a])
			{
				d.apR[a].assign(apLensR[a], 0.0f);
				d.apPosR[a] = 0;
			}
		}
		break;
	}
	case AL_EFFECT_CHORUS:
	case AL_EFFECT_FLANGER:
		ensure_line(d, 2048);
		break;
	case AL_EFFECT_ECHO:
	{
		float delay = p[1] > 0.0f ? p[1] : 0.0f;
		float lr = p[2] > 0.0f ? p[2] : 0.0f;
		int needed = (int) ((delay + lr) * (float) OUT_RATE + 0.5f) + 4;
		ensure_line(d, needed);
		float lrTotal = (delay + lr) * (float) OUT_RATE;
		d.echoDelay = (int) (delay * (float) OUT_RATE + 0.5f);
		d.echoLr = (int) (lrTotal + 0.5f);
		if (d.echoDelay < 1) d.echoDelay = 1;
		if (d.echoLr < 1) d.echoLr = 1;
		int maxDelay = (int) d.line[0].size() - 1;
		if (d.echoDelay > maxDelay) d.echoDelay = maxDelay;
		if (d.echoLr > maxDelay) d.echoLr = maxDelay;
		break;
	}
	case AL_EFFECT_DISTORTION:
	{
		bq_lowpass(d.bq1, p[3], 0.7071f);
		float bw = p[5] > 1.0f ? p[5] : 1.0f;
		float q = clampf(p[4] / bw, 0.1f, 8.0f);
		bq_peaking(d.bq2, p[4], q, 3.0f);
		break;
	}
	case AL_EFFECT_RING_MODULATOR:
	{
		float fc = p[2];
		float alpha = (fc <= 1.0f) ? 1.0f : expf(-2.0f * PI_F * fc / (float) OUT_RATE);
		d.ringHpAlpha = clampf(alpha, 0.0f, 1.0f);
		break;
	}
	case AL_EFFECT_COMPRESSOR:
	{
		d.compAttack = expf(-1.0f / (0.005f * (float) OUT_RATE));
		d.compRelease = expf(-1.0f / (0.08f * (float) OUT_RATE));
		break;
	}
	case AL_EFFECT_EQUALIZER:
	{
		bq_lowshelf(d.eq[0], p[2], 0.7071f, lin_to_db(p[1]));
		float w1 = p[5] > 0.01f ? p[5] : 0.01f;
		bq_peaking(d.eq[1], p[4], 1.4142f * w1, lin_to_db(p[3]));
		float w2 = p[8] > 0.01f ? p[8] : 0.01f;
		bq_peaking(d.eq[2], p[7], 1.4142f * w2, lin_to_db(p[6]));
		bq_highshelf(d.eq[3], p[10], 0.7071f, lin_to_db(p[9]));
		break;
	}
	default:
		break;
	}
}

static inline float tri_wave(float p)
{
	return 1.0f - 4.0f * fabsf(p - 0.5f);
}

static inline float read_line(const std::vector<float> &v, int size, int pos, float delay)
{
	float rp = (float) pos - delay;
	if (rp < 0.0f)
		rp += (float) size;
	if (rp >= (float) size)
		rp -= (float) size;
	int i0 = (int) rp;
	float frac = rp - (float) i0;
	int i1 = i0 + 1;
	if (i1 >= size)
		i1 -= size;
	return v[i0] + (v[i1] - v[i0]) * frac;
}

static void dsp_process(SlotDSP &d, const ALEffect &e, float inL, float inR, float &outL, float &outR)
{
	const float *p = e.params;

	switch (e.type)
	{
	case AL_EFFECT_REVERB:
	{
		outL = outR = 0.0f;
		int size = (int) d.line[0].size();
		if (size < 8)
			return;

		int reflD = (int) (p[8] * (float) OUT_RATE + 0.5f);
		if (reflD < 1) reflD = 1;
		if (reflD >= size) reflD = size - 1;
		int lateD = (int) (p[10] * (float) OUT_RATE + 0.5f);
		if (lateD < 1) lateD = 1;
		if (lateD >= size) lateD = size - 1;

		float xl = inL * d.revGain;
		float xr = inR * d.revGain;
		d.line[0][d.linePos] = xl;
		d.line[1][d.linePos] = xr;

		int r1 = d.linePos - reflD;
		if (r1 < 0) r1 += size;
		int r2 = d.linePos - lateD;
		if (r2 < 0) r2 += size;

		float earlyL = d.line[0][r1] * d.revReflGain;
		float earlyR = d.line[1][r1] * d.revReflGain;
		float lateL = d.line[0][r2];
		float lateR = d.line[1][r2];

		if (++d.linePos >= size)
			d.linePos = 0;

		float mono = (lateL + lateR) * 0.5f * 0.015f;
		float sumL = 0.0f, sumR = 0.0f;
		float damp = d.revDamp;
		float keep = 1.0f - damp;

		for (int c = 0; c < REV_COMBS; c++)
		{
			int len = (int) d.combL[c].size();
			int pl = d.combPosL[c];
			float o = d.combL[c][pl];
			float st = o * keep + d.combStoreL[c] * damp;
			d.combStoreL[c] = st;
			d.combL[c][pl] = mono + st * d.combFb[c];
			if (++pl >= len) pl = 0;
			d.combPosL[c] = pl;
			sumL += o;

			len = (int) d.combR[c].size();
			int pr = d.combPosR[c];
			o = d.combR[c][pr];
			st = o * keep + d.combStoreR[c] * damp;
			d.combStoreR[c] = st;
			d.combR[c][pr] = mono + st * d.combFb[c];
			if (++pr >= len) pr = 0;
			d.combPosR[c] = pr;
			sumR += o;
		}

		for (int a = 0; a < REV_ALLPASS; a++)
		{
			int len = (int) d.apL[a].size();
			int pp = d.apPosL[a];
			float bufOut = d.apL[a][pp];
			float o = -sumL + bufOut;
			d.apL[a][pp] = sumL + bufOut * 0.5f;
			if (++pp >= len) pp = 0;
			d.apPosL[a] = pp;
			sumL = o;

			len = (int) d.apR[a].size();
			pp = d.apPosR[a];
			bufOut = d.apR[a][pp];
			o = -sumR + bufOut;
			d.apR[a][pp] = sumR + bufOut * 0.5f;
			if (++pp >= len) pp = 0;
			d.apPosR[a] = pp;
			sumR = o;
		}

		float lateGain = p[9];
		outL = earlyL + sumL * lateGain;
		outR = earlyR + sumR * lateGain;
		break;
	}
	case AL_EFFECT_CHORUS:
	case AL_EFFECT_FLANGER:
	{
		int size = (int) d.line[0].size();
		if (size < 8)
		{
			outL = outR = 0.0f;
			return;
		}

		bool chorus = (e.type == AL_EFFECT_CHORUS);
		float phaseDeg = p[2];
		float rate = p[3];
		float depth = p[4];
		float fb = p[5];
		float delay = p[6];
		int wave = (int) p[1];

		float phL = d.lfoPhase;
		float phR = phL + phaseDeg * (1.0f / 360.0f);
		while (phR < 0.0f) phR += 1.0f;
		while (phR >= 1.0f) phR -= 1.0f;

		float lfoL = (wave == 0) ? sinf(2.0f * PI_F * phL) : tri_wave(phL);
		float lfoR = (wave == 0) ? sinf(2.0f * PI_F * phR) : tri_wave(phR);

		d.lfoPhase += rate / (float) OUT_RATE;
		while (d.lfoPhase >= 1.0f) d.lfoPhase -= 1.0f;

		float base = delay * (float) OUT_RATE;
		float mod = depth * (chorus ? 0.012f : 0.0025f) * (float) OUT_RATE;
		float dl = base + mod * (0.5f + 0.5f * lfoL);
		float dr = base + mod * (0.5f + 0.5f * lfoR);
		float maxD = (float) size - 2.0f;
		dl = clampf(dl, 1.0f, maxD);
		dr = clampf(dr, 1.0f, maxD);

		float rl = read_line(d.line[0], size, d.linePos, dl);
		float rr = read_line(d.line[1], size, d.linePos, dr);
		d.line[0][d.linePos] = clampf(inL + rl * fb, -4.0f, 4.0f);
		d.line[1][d.linePos] = clampf(inR + rr * fb, -4.0f, 4.0f);
		if (++d.linePos >= size)
			d.linePos = 0;

		outL = rl;
		outR = rr;
		break;
	}
	case AL_EFFECT_ECHO:
	{
		int size = (int) d.line[0].size();
		if (size < 8)
		{
			outL = outR = 0.0f;
			return;
		}

		int dL = d.echoDelay;
		int dR = d.echoLr;
		if (dL < 1) dL = 1;
		if (dR < 1) dR = 1;
		if (dL >= size) dL = size - 1;
		if (dR >= size) dR = size - 1;

		int rL = d.linePos - dL;
		if (rL < 0) rL += size;
		int rR = d.linePos - dR;
		if (rR < 0) rR += size;

		float tapL = d.line[0][rL];
		float tapR = d.line[1][rR];
		float damping = clampf(p[3], 0.0f, 0.99f);
		float feedback = p[4];
		float s = clampf((p[5] + 1.0f) * 0.5f, 0.0f, 1.0f);

		d.dampL = (1.0f - damping) * tapL + damping * d.dampL;
		d.dampR = (1.0f - damping) * tapR + damping * d.dampR;

		float oL = tapL + (tapR - tapL) * s;
		float oR = tapR + (tapL - tapR) * s;
		float fL = d.dampL + (d.dampR - d.dampL) * s;
		float fR = d.dampR + (d.dampL - d.dampR) * s;

		d.line[0][d.linePos] = clampf(inL + fL * feedback, -8.0f, 8.0f);
		d.line[1][d.linePos] = clampf(inR + fR * feedback, -8.0f, 8.0f);
		if (++d.linePos >= size)
			d.linePos = 0;

		outL = oL;
		outR = oR;
		break;
	}
	case AL_EFFECT_DISTORTION:
	{
		float edge = p[1];
		float gain = p[2];
		float k = 1.0f + gain * 24.0f + edge * 8.0f;
		float xL = inL * k;
		float xR = inR * k;
		xL = xL * (1.0f + 0.25f * edge * xL) / (1.0f + fabsf(xL));
		xR = xR * (1.0f + 0.25f * edge * xR) / (1.0f + fabsf(xR));
		xL *= 0.5f;
		xR *= 0.5f;
		xL = d.bq1.process(0, xL);
		xR = d.bq1.process(1, xR);
		xL = d.bq2.process(0, xL);
		xR = d.bq2.process(1, xR);
		outL = xL;
		outR = xR;
		break;
	}
	case AL_EFFECT_RING_MODULATOR:
	{
		float freq = p[1];
		int wave = (int) p[3];
		float ph = d.ringPhase;
		float m;
		if (wave == AL_RING_MODULATOR_SAWTOOTH)
			m = 2.0f * ph - 1.0f;
		else if (wave == AL_RING_MODULATOR_SQUARE)
			m = ph < 0.5f ? 1.0f : -1.0f;
		else
			m = sinf(2.0f * PI_F * ph);
		d.ringPhase += freq / (float) OUT_RATE;
		while (d.ringPhase >= 1.0f) d.ringPhase -= 1.0f;

		float yl = inL * m;
		float yr = inR * m;
		float a = d.ringHpAlpha;
		d.hpL = a * d.hpL + (1.0f - a) * yl;
		d.hpR = a * d.hpR + (1.0f - a) * yr;
		outL = yl - d.hpL;
		outR = yr - d.hpR;
		break;
	}
	case AL_EFFECT_COMPRESSOR:
	{
		if (p[1] < 0.5f)
		{
			outL = inL;
			outR = inR;
			break;
		}
		float level = fabsf(inL) > fabsf(inR) ? fabsf(inL) : fabsf(inR);
		float coef = (level > d.env) ? d.compAttack : d.compRelease;
		d.env = coef * d.env + (1.0f - coef) * level;
		float gain = 1.0f;
		const float threshold = 0.25f;
		if (d.env > threshold)
		{
			float target = threshold + (d.env - threshold) * 0.25f;
			gain = target / d.env;
		}
		outL = inL * gain;
		outR = inR * gain;
		break;
	}
	case AL_EFFECT_EQUALIZER:
	{
		float l = inL, r = inR;
		for (int b = 0; b < 4; b++)
		{
			l = d.eq[b].process(0, l);
			r = d.eq[b].process(1, r);
		}
		outL = l;
		outR = r;
		break;
	}
	default:
		outL = inL;
		outR = inR;
		break;
	}
}

} // namespace

// ---------------------------------------------------------------------------
// Symbian MDA audio output
// ---------------------------------------------------------------------------

struct CLoveAudioOutput : public MMdaAudioOutputStreamCallback
{
	static const int FRAMES = 1024;
	static const int BYTES_PER_FRAME = OUT_CHANNELS * 2;
	static const int BUF_BYTES = FRAMES * BYTES_PER_FRAME;

	CMdaAudioOutputStream *stream = nullptr;
	TUint8 buffer[BUF_BYTES];
	TPtrC8 bufferPtr;
	bool opened = false;
	bool failed = false;
	bool writePending = false;

	CLoveAudioOutput()
	{
		memset(buffer, 0, sizeof(buffer));
		bufferPtr.Set(buffer, BUF_BYTES);
	}

	~CLoveAudioOutput()
	{
		if (stream)
		{
			TRAPD(err, stream->Stop());
			(void) err;
			delete stream;
			stream = nullptr;
		}
	}

	static void LogError(const char *what, TInt err)
	{
		fprintf(stderr, "[LOVE audio] %s error=%d\n", what, (int) err);
		fflush(stderr);
	}

	void Open()
	{
		TRAPD(err, stream = CMdaAudioOutputStream::NewL(*this));
		if (err != KErrNone || stream == nullptr)
		{
			LogError("MdaAudioOutputStream::NewL", err);
			failed = true;
			return;
		}

		TMdaAudioDataSettings settings;
		settings.iChannels = TMdaAudioDataSettings::EChannelsStereo;
		settings.iSampleRate = TMdaAudioDataSettings::ESampleRate44100Hz;
		settings.iCaps = TMdaAudioDataSettings::ERealTime | TMdaAudioDataSettings::ESampleRateFixed;

		TRAPD(err2, stream->Open(&settings));
		if (err2 != KErrNone)
		{
			LogError("MdaAudioOutputStream::Open", err2);
			failed = true;
		}
	}

	void MaoscOpenComplete(TInt aError) override
	{
		if (aError != KErrNone)
		{
			LogError("MaoscOpenComplete", aError);
			failed = true;
			return;
		}

		TRAPD(err,
			stream->SetVolume(stream->MaxVolume() * 2 / 3);
			stream->SetPriority(EPriorityNormal, EMdaPriorityPreferenceTime);
			stream->SetDataTypeL(KMMFFourCCCodePCM16);
		);
		if (err != KErrNone)
			LogError("audio setup", err);

		opened = true;
		fprintf(stderr, "[LOVE audio] MDA output opened (44100 Hz stereo PCM16)\n");
		fflush(stderr);
		WriteNext();
	}

	void MaoscBufferCopied(TInt aError, const TDesC8 & /*aBuffer*/) override
	{
		writePending = false;
		if (aError != KErrNone)
		{
			LogError("MaoscBufferCopied", aError);
			if (aError == KErrAbort)
				failed = true;
			return;
		}
		// Only one WriteL request is kept outstanding at a time, which is the
		// pattern Symbian's MdaAudioOutputStream expects. Refill immediately
		// in the copy-complete callback.
		WriteNext();
	}

	void MaoscPlayComplete(TInt aError) override
	{
		if (aError != KErrNone)
			LogError("MaoscPlayComplete", aError);
		writePending = false;
	}

	void WriteNext()
	{
		if (!opened || failed || writePending || stream == nullptr)
			return;

		int16_t *out = reinterpret_cast<int16_t *>(buffer);
		al_mix(out, FRAMES);

		writePending = true;
		TRAPD(err, stream->WriteL(bufferPtr));
		if (err != KErrNone)
		{
			writePending = false;
			LogError("MdaAudioOutputStream::WriteL", err);
			// Stop hammering the server on a hard error; KErrInUse shouldn't
			// happen with a single outstanding request.
			if (err != KErrInUse)
				failed = true;
		}
	}
};

static CLoveAudioOutput *g_audio_output = nullptr;

// ---------------------------------------------------------------------------
// Symbian MDA audio input (capture) -> OpenAL ALC capture emulation
// ---------------------------------------------------------------------------

class CLoveAudioCapture : public MMdaAudioInputStreamCallback
{
public:
	CMdaAudioInputStream *stream = nullptr;
	pthread_mutex_t lock;
	bool lockInit = false;
	bool opened = false;
	bool failed = false;
	bool wantStart = false;
	bool reading = false;
	bool stopped = false;

	int requestedRate = 44100;
	int captureRate = 44100;
	int reqChannels = 1;
	int reqBits = 16;

	// Captured mono PCM16 frames at requestedRate (after optional resample).
	std::vector<int16_t> ring;
	size_t ringRead = 0;
	size_t maxFrames = 0;

	unsigned char readBuf[8192];
	TPtr8 readPtr;

	// Linear resampler state (captureRate -> requestedRate).
	float resamplePrev = 0.0f;
	double resamplePos = 0.0;
	bool resampleHave = false;
	bool resampling = false;
	double resampleStep = 1.0;

	CLoveAudioCapture(int rate, int channels, int bits)
		: readPtr(readBuf, (TInt) sizeof(readBuf), (TInt) sizeof(readBuf))
	{
		requestedRate = rate;
		reqChannels = channels;
		reqBits = bits;
		pthread_mutex_init(&lock, nullptr);
		lockInit = true;
	}

	~CLoveAudioCapture()
	{
		Stop();
		if (stream)
		{
			delete stream;
			stream = nullptr;
		}
		if (lockInit)
			pthread_mutex_destroy(&lock);
	}

	static void LogError(const char *what, int err)
	{
		fprintf(stderr, "[LOVE audio] capture %s error=%d\n", what, err);
		fflush(stderr);
	}

	static int nearest_rate(int rate, TInt &flag)
	{
		static const int rates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 96000};
		static const TInt flags[] = {
			TMdaAudioDataSettings::ESampleRate8000Hz,
			TMdaAudioDataSettings::ESampleRate11025Hz,
			TMdaAudioDataSettings::ESampleRate12000Hz,
			TMdaAudioDataSettings::ESampleRate16000Hz,
			TMdaAudioDataSettings::ESampleRate22050Hz,
			TMdaAudioDataSettings::ESampleRate24000Hz,
			TMdaAudioDataSettings::ESampleRate32000Hz,
			TMdaAudioDataSettings::ESampleRate44100Hz,
			TMdaAudioDataSettings::ESampleRate48000Hz,
			TMdaAudioDataSettings::ESampleRate64000Hz,
			TMdaAudioDataSettings::ESampleRate96000Hz
		};
		int n = (int) (sizeof(rates) / sizeof(rates[0]));
		int best = 0;
		int bestDiff = abs(rate - rates[0]);
		for (int i = 1; i < n; i++)
		{
			int d = abs(rate - rates[i]);
			if (d < bestDiff)
			{
				bestDiff = d;
				best = i;
			}
		}
		flag = flags[best];
		return rates[best];
	}

	bool Open()
	{
		TInt rateFlag = 0;
		captureRate = nearest_rate(requestedRate, rateFlag);
		maxFrames = (size_t) requestedRate * 8; // 8 seconds of buffering
		resampling = (captureRate != requestedRate);
		resampleStep = (double) captureRate / (double) requestedRate;
		resamplePos = 0.0;
		resampleHave = false;

		TRAPD(err, stream = CMdaAudioInputStream::NewL(*this));
		if (err != KErrNone || stream == nullptr)
		{
			LogError("MdaAudioInputStream::NewL", err);
			failed = true;
			stream = nullptr;
			return false;
		}

		TMdaAudioDataSettings settings;
		settings.iCaps = TMdaAudioDataSettings::ERealTime | TMdaAudioDataSettings::ESampleRateFixed;
		settings.iChannels = TMdaAudioDataSettings::EChannelsMono;
		settings.iSampleRate = rateFlag;

		TRAPD(err2, stream->Open(&settings));
		if (err2 != KErrNone)
		{
			LogError("MdaAudioInputStream::Open", err2);
			failed = true;
			return false;
		}
		return true;
	}

	void Start()
	{
		pthread_mutex_lock(&lock);
		wantStart = true;
		bool can = opened && !failed && !reading && !stopped;
		pthread_mutex_unlock(&lock);
		if (can)
			IssueRead();
	}

	void Stop()
	{
		pthread_mutex_lock(&lock);
		wantStart = false;
		bool need = opened && stream != nullptr && !stopped;
		if (need)
			stopped = true;
		pthread_mutex_unlock(&lock);
		if (need && stream)
		{
			TRAPD(err, stream->Stop());
			(void) err;
		}
	}

	void IssueRead()
	{
		if (!stream)
			return;
		pthread_mutex_lock(&lock);
		if (reading || failed || stopped)
		{
			pthread_mutex_unlock(&lock);
			return;
		}
		reading = true;
		pthread_mutex_unlock(&lock);
		TRAPD(err, stream->ReadL(readPtr));
		if (err != KErrNone)
		{
			pthread_mutex_lock(&lock);
			reading = false;
			pthread_mutex_unlock(&lock);
			LogError("ReadL", err);
		}
	}

	void AppendPcm16(const unsigned char *data, int len)
	{
		int frames = len / 2;
		if (frames <= 0)
			return;

		pthread_mutex_lock(&lock);
		if (resampling)
		{
			for (int i = 0; i < frames; i++)
			{
				int16_t raw = (int16_t) ((uint16_t) data[i * 2] | ((uint16_t) data[i * 2 + 1] << 8));
				float x = (float) raw;
				if (!resampleHave)
				{
					resamplePrev = x;
					resampleHave = true;
					resamplePos = 0.0;
				}
				while (resamplePos <= 1.0)
				{
					float v = resamplePrev + (x - resamplePrev) * (float) resamplePos;
					if (v > 32767.0f) v = 32767.0f;
					if (v < -32768.0f) v = -32768.0f;
					if (ring.size() - ringRead < maxFrames)
						ring.push_back((int16_t) v);
					resamplePos += resampleStep;
				}
				resamplePos -= 1.0;
				resamplePrev = x;
			}
		}
		else
		{
			size_t avail = ring.size() - ringRead;
			int take = frames;
			if (avail + (size_t) take > maxFrames)
				take = avail < maxFrames ? (int) (maxFrames - avail) : 0;
			for (int i = 0; i < take; i++)
			{
				int16_t sample = (int16_t) ((uint16_t) data[i * 2] | ((uint16_t) data[i * 2 + 1] << 8));
				ring.push_back(sample);
			}
		}
		pthread_mutex_unlock(&lock);
	}

	void CompactLocked()
	{
		if (ringRead > 8192 && ringRead * 2 >= ring.size())
		{
			ring.erase(ring.begin(), ring.begin() + ringRead);
			ringRead = 0;
		}
	}

	int Available()
	{
		pthread_mutex_lock(&lock);
		int avail = (int) (ring.size() - ringRead);
		pthread_mutex_unlock(&lock);
		return avail;
	}

	void Read(void *buffer, int frames)
	{
		if (!buffer || frames <= 0)
			return;

		pthread_mutex_lock(&lock);
		size_t avail = ring.size() - ringRead;
		int n = frames;
		if ((size_t) n > avail)
			n = (int) avail;

		int outCh = reqChannels > 0 ? reqChannels : 1;
		int outBits = reqBits == 16 ? 16 : 8;
		int bytesPerSample = outBits / 8;
		int bytesPerFrame = bytesPerSample * outCh;
		unsigned char *dst = (unsigned char *) buffer;

		for (int i = 0; i < n; i++)
		{
			int16_t s = ring[ringRead + i];
			for (int c = 0; c < outCh; c++)
			{
				if (outBits == 16)
				{
					unsigned char *p = dst + (size_t) i * bytesPerFrame + c * 2;
					p[0] = (unsigned char) (s & 0xFF);
					p[1] = (unsigned char) ((s >> 8) & 0xFF);
				}
				else
				{
					int v = ((int) s >> 8) + 128;
					if (v < 0) v = 0;
					if (v > 255) v = 255;
					dst[(size_t) i * bytesPerFrame + c] = (unsigned char) v;
				}
			}
		}

		ringRead += n;
		if (n < frames)
			memset(dst + (size_t) n * bytesPerFrame, 0, (size_t) (frames - n) * bytesPerFrame);
		CompactLocked();
		pthread_mutex_unlock(&lock);
	}

	// MMdaAudioInputStreamCallback
	void MaiscOpenComplete(TInt aError) override
	{
		if (aError != KErrNone)
		{
			LogError("MaiscOpenComplete", aError);
			pthread_mutex_lock(&lock);
			failed = true;
			pthread_mutex_unlock(&lock);
			return;
		}

		TRAPD(dtErr, stream->SetDataTypeL(KMMFFourCCCodePCM16));
		if (dtErr != KErrNone)
			LogError("SetDataTypeL", dtErr);

		pthread_mutex_lock(&lock);
		opened = true;
		failed = false;
		bool start = wantStart;
		pthread_mutex_unlock(&lock);

		fprintf(stderr, "[LOVE audio] MDA capture opened (%d Hz mono PCM16, requested %d Hz %dch %dbit)\n",
			captureRate, requestedRate, reqChannels, reqBits);
		fflush(stderr);

		if (start)
			IssueRead();
	}

	void MaiscBufferCopied(TInt aError, const TDesC8 &aBuffer) override
	{
		int len = aBuffer.Length();
		if (len > 0 && (aError == KErrNone || aError == KErrAbort))
			AppendPcm16(aBuffer.Ptr(), len);
		if (aError != KErrNone && aError != KErrAbort)
			LogError("MaiscBufferCopied", aError);

		pthread_mutex_lock(&lock);
		reading = false;
		bool again = (aError == KErrNone) && wantStart && opened && !failed && !stopped;
		if (!again)
			reading = false;
		pthread_mutex_unlock(&lock);

		if (again)
			IssueRead();
	}

	void MaiscRecordComplete(TInt aError) override
	{
		pthread_mutex_lock(&lock);
		reading = false;
		pthread_mutex_unlock(&lock);
		if (aError != KErrNone && aError != KErrAbort)
			LogError("MaiscRecordComplete", aError);
	}
};


// ---------------------------------------------------------------------------
// Software mixer
// ---------------------------------------------------------------------------

static inline int16_t clamp16(float v)
{
	int x = (int) (v * 32767.0f);
	if (x > 32767) return 32767;
	if (x < -32768) return -32768;
	return (int16_t) x;
}

static inline float read_sample(const ALBuffer &b, int frame, int channel)
{
	if (frame < 0)
		frame = 0;
	if (frame >= b.frames)
		frame = b.frames - 1;
	int idx = frame * b.channels + channel;
	if (idx >= (int) b.data.size())
		return 0.0f;
	if (b.bits == 16)
	{
		unsigned char lo = b.data[idx * 2];
		unsigned char hi = b.data[idx * 2 + 1];
		int16_t v = (int16_t) ((uint16_t) lo | ((uint16_t) hi << 8));
		return (float) v / 32768.0f;
	}
	else
	{
		int8_t v = (int8_t) b.data[idx];
		return (float) v / 128.0f;
	}
}

static inline float read_sample_interp(const ALBuffer &b, double pos, int channel)
{
	int i0 = (int) pos;
	float frac = (float) (pos - (double) i0);
	int i1 = i0 + 1;
	if (i1 >= b.frames)
		i1 = b.frames - 1;
	float s0 = read_sample(b, i0, channel);
	float s1 = read_sample(b, i1, channel);
	return s0 + (s1 - s0) * frac;
}

static float source_distance_attenuation(const ALSource &s)
{
	if (s.relative)
		return 1.0f;
	float dx = s.position[0] - g_listener.position[0];
	float dy = s.position[1] - g_listener.position[1];
	float dz = s.position[2] - g_listener.position[2];
	float dist = sqrtf(dx * dx + dy * dy + dz * dz);
	float ref = s.referenceDistance > 0.0001f ? s.referenceDistance : 1.0f;
	float roll = s.rolloffFactor;
	float maxd = s.maxDistance;
	if (maxd > 1.0e20f)
		maxd = 1.0e20f;

	ALenum model = g_listener.distanceModel;
	if (model == AL_NONE)
		return 1.0f;

	if (model == AL_INVERSE_DISTANCE_CLAMPED || model == AL_INVERSE_DISTANCE)
	{
		if (dist <= ref)
			return 1.0f;
		float d = dist;
		if (model == AL_INVERSE_DISTANCE_CLAMPED && d > maxd)
			d = maxd;
		return ref / (ref + roll * (d - ref));
	}
	else if (model == AL_LINEAR_DISTANCE_CLAMPED || model == AL_LINEAR_DISTANCE)
	{
		float start = model == AL_LINEAR_DISTANCE_CLAMPED ? ref : maxd;
		float end = model == AL_LINEAR_DISTANCE_CLAMPED ? maxd : ref;
		if (dist <= start)
			return 1.0f;
		if (dist >= end)
			return 0.0f;
		return (1.0f - ((dist - start) / (end - start)) * roll);
	}
	else
	{
		if (dist <= ref)
			return 1.0f;
		float d = model == AL_EXPONENT_DISTANCE_CLAMPED && dist > maxd ? maxd : dist;
		return powf(d / ref, -roll);
	}
}

// Called from the MDA callback (UI thread) with the AL lock held inside.
extern "C" void al_mix(int16_t *out, int frames)
{
	al_lock();

	// Collect active auxiliary effect slots and synchronise their DSP state.
	int activeIds[MAX_SLOTS];
	ALSlot *activeSlots[MAX_SLOTS];
	ALEffect *activeEffects[MAX_SLOTS];
	int activeCount = 0;
	for (size_t i = 0; i < g_slots.size() && activeCount < MAX_SLOTS; i++)
	{
		ALSlot &sl = g_slots[i];
		if (!sl.used || sl.effect == 0 || sl.dsp == nullptr)
			continue;
		ALEffect *ef = get_effect(sl.effect);
		if (!ef || ef->type == AL_EFFECT_NULL)
			continue;
		dsp_sync(*sl.dsp, *ef);
		activeIds[activeCount] = (int) i;
		activeSlots[activeCount] = &sl;
		activeEffects[activeCount] = ef;
		activeCount++;
	}
	int slotToActive[MAX_SLOTS];
	for (int i = 0; i < MAX_SLOTS; i++)
		slotToActive[i] = -1;
	for (int a = 0; a < activeCount; a++)
		slotToActive[activeIds[a]] = a;

	if (g_sources.empty() && activeCount == 0)
	{
		memset(out, 0, sizeof(int16_t) * frames * OUT_CHANNELS);
		al_unlock();
		return;
	}

	float slotInL[MAX_SLOTS];
	float slotInR[MAX_SLOTS];
	const float master = g_listener.gain;
	const double rateScale = 1.0 / (double) OUT_RATE;

	for (int f = 0; f < frames; f++)
	{
		float mixL = 0.0f;
		float mixR = 0.0f;

		for (int a = 0; a < activeCount; a++)
		{
			slotInL[a] = 0.0f;
			slotInR[a] = 0.0f;
		}

		for (size_t si = 0; si < g_sources.size(); si++)
		{
			ALSource &s = g_sources[si];
			if (!s.used || s.state != AL_PLAYING)
				continue;

			const ALBuffer *b = nullptr;
			bool staticBuffer = (s.buffer != 0);

			if (staticBuffer)
			{
				b = get_buffer(s.buffer);
				if (!b || b->frames <= 0)
				{
					s.state = AL_STOPPED;
					continue;
				}
				if (s.pos >= (double) b->frames)
				{
					if (s.looping)
						s.pos = fmod(s.pos, (double) b->frames);
					else
					{
						s.state = AL_STOPPED;
						s.pos = 0.0;
						continue;
					}
				}
			}
			else
			{
				// Drop completed buffers until we find playable data.
				while (s.processed < s.queue.size())
				{
					b = get_buffer(s.queue[s.processed]);
					if (!b || b->frames <= 0)
					{
						s.processed++;
						s.pos = 0.0;
						b = nullptr;
						continue;
					}
					if (s.pos >= (double) b->frames)
					{
						s.pos -= (double) b->frames;
						s.processed++;
						continue;
					}
					break;
				}
				if (s.processed >= s.queue.size() || b == nullptr)
				{
					s.state = AL_STOPPED;
					s.pos = 0.0;
					continue;
				}
			}

			float gain = s.gain * master;
			if (!s.relative && b->channels == 1)
				gain *= source_distance_attenuation(s);
			if (gain > s.maxGain)
				gain = s.maxGain;
			if (gain < s.minGain)
				gain = s.minGain;
			if (gain == 0.0f)
				continue;

			float rawL, rawR;
			if (b->channels == 1)
			{
				rawL = rawR = read_sample_interp(*b, s.pos, 0);
			}
			else
			{
				rawL = read_sample_interp(*b, s.pos, 0);
				rawR = read_sample_interp(*b, s.pos, 1);
			}

			// Direct (dry-path) filter.
			float dryL = rawL, dryR = rawR;
			if (s.directFilter != 0)
			{
				ALFilter *df = get_filter(s.directFilter);
				if (df && df->type != AL_FILTER_NULL)
				{
					dryL = filter_process(*df, s.directState[0], dryL);
					dryR = filter_process(*df, s.directState[1], dryR);
				}
			}

			mixL += dryL * gain;
			mixR += dryR * gain;

			// Auxiliary effect sends (wet path).
			if (activeCount > 0)
			{
				for (int k = 0; k < MAX_SENDS; k++)
				{
					ALuint sid = s.sends[k].slot;
					if (sid == 0 || sid > g_slots.size())
						continue;
					int ai = slotToActive[sid - 1];
					if (ai < 0)
						continue;
					float wl = rawL, wr = rawR;
					if (s.sends[k].filter != 0)
					{
						ALFilter *sf = get_filter(s.sends[k].filter);
						if (sf && sf->type != AL_FILTER_NULL)
						{
							wl = filter_process(*sf, s.sendState[k][0], wl);
							wr = filter_process(*sf, s.sendState[k][1], wr);
						}
					}
					slotInL[ai] += wl * gain;
					slotInR[ai] += wr * gain;
				}
			}

			double step = (double) s.pitch * (double) b->freq * rateScale;
			if (step < 0.0)
				step = 0.0;
			s.pos += step;

			if (staticBuffer)
			{
				if (s.pos >= (double) b->frames)
				{
					if (s.looping)
						s.pos = fmod(s.pos, (double) b->frames);
					else
					{
						s.state = AL_STOPPED;
						s.pos = 0.0;
					}
				}
			}
			else
			{
				while (b && b->frames > 0 && s.pos >= (double) b->frames)
				{
					s.pos -= (double) b->frames;
					s.processed++;
					if (s.processed >= s.queue.size())
					{
						s.pos = 0.0;
						s.state = AL_STOPPED;
						break;
					}
					b = get_buffer(s.queue[s.processed]);
					if (!b || b->frames <= 0)
						s.pos = 0.0;
				}
			}
		}

		// Process wet signals through auxiliary effect slots.
		for (int a = 0; a < activeCount; a++)
		{
			float ol = 0.0f, orr = 0.0f;
			dsp_process(*activeSlots[a]->dsp, *activeEffects[a], slotInL[a], slotInR[a], ol, orr);
			float sg = activeSlots[a]->gain;
			mixL += ol * sg;
			mixR += orr * sg;
		}

		out[f * 2] = clamp16(mixL);
		out[f * 2 + 1] = clamp16(mixR);
	}

	al_unlock();
}

// ---------------------------------------------------------------------------
// OpenAL API
// ---------------------------------------------------------------------------

extern "C" {

void alGenBuffers(ALsizei n, ALuint *buffers)
{
	if (n < 0 || (!buffers && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALuint id = 0;
		for (size_t j = 0; j < g_buffers.size(); j++)
		{
			if (!g_buffers[j].used)
			{
				id = (ALuint) (j + 1);
				g_buffers[j] = ALBuffer();
				g_buffers[j].used = true;
				break;
			}
		}
		if (id == 0)
		{
			ALBuffer b;
			b.used = true;
			g_buffers.push_back(b);
			id = (ALuint) g_buffers.size();
		}
		buffers[i] = id;
	}
	al_unlock();
}

void alDeleteBuffers(ALsizei n, const ALuint *buffers)
{
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALBuffer *b = get_buffer(buffers[i]);
		if (!b)
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		b->used = false;
		b->data.clear();
		b->frames = 0;
	}
	al_unlock();
}

void alBufferData(ALuint buffer, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq)
{
	al_lock();
	ALBuffer *b = get_buffer(buffer);
	if (!b)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	int channels = 0, bits = 0;
	if (!get_format_info(format, channels, bits) || freq <= 0 || size < 0)
	{
		set_al_error(AL_INVALID_VALUE);
		al_unlock();
		return;
	}
	int bpf = channels * (bits / 8);
	int frames = size / bpf;
	b->format = format;
	b->freq = freq;
	b->channels = channels;
	b->bits = bits;
	b->frames = frames;
	b->data.resize((size_t) frames * bpf);
	if (frames > 0 && data)
		memcpy(&b->data[0], data, (size_t) frames * bpf);
	else
		b->data.clear();
	al_unlock();
}

void alGetBufferi(ALuint buffer, ALenum param, ALint *value)
{
	if (!value)
		return;
	al_lock();
	ALBuffer *b = get_buffer(buffer);
	if (!b)
	{
		set_al_error(AL_INVALID_NAME);
		*value = 0;
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_SIZE: *value = (ALint) b->data.size(); break;
	case AL_FREQUENCY: *value = b->freq; break;
	case AL_BITS: *value = b->bits; break;
	case AL_CHANNELS: *value = b->channels; break;
	default: *value = 0; break;
	}
	al_unlock();
}

void alGenSources(ALsizei n, ALuint *sources)
{
	if (n < 0 || (!sources && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALuint id = 0;
		for (size_t j = 0; j < g_sources.size(); j++)
		{
			if (!g_sources[j].used)
			{
				id = (ALuint) (j + 1);
				g_sources[j] = ALSource();
				g_sources[j].used = true;
				break;
			}
		}
		if (id == 0)
		{
			ALSource s;
			s.used = true;
			g_sources.push_back(s);
			id = (ALuint) g_sources.size();
		}
		sources[i] = id;
	}
	al_unlock();
}

void alDeleteSources(ALsizei n, const ALuint *sources)
{
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALSource *s = get_source(sources[i]);
		if (!s)
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		*s = ALSource();
	}
	al_unlock();
}

void alSourcePlay(ALuint source)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
		set_al_error(AL_INVALID_NAME);
	else
		source_start_playing(*s);
	al_unlock();
}

void alSourcePlayv(ALsizei n, const ALuint *sources)
{
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALSource *s = get_source(sources[i]);
		if (s)
			source_start_playing(*s);
		else
			set_al_error(AL_INVALID_NAME);
	}
	al_unlock();
}

void alSourceStop(ALuint source)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
		set_al_error(AL_INVALID_NAME);
	else
		source_stop(*s);
	al_unlock();
}

void alSourceStopv(ALsizei n, const ALuint *sources)
{
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALSource *s = get_source(sources[i]);
		if (s)
			source_stop(*s);
		else
			set_al_error(AL_INVALID_NAME);
	}
	al_unlock();
}

void alSourcePause(ALuint source)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
		set_al_error(AL_INVALID_NAME);
	else if (s->state == AL_PLAYING)
		s->state = AL_PAUSED;
	al_unlock();
}

void alSourcePausev(ALsizei n, const ALuint *sources)
{
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALSource *s = get_source(sources[i]);
		if (s)
		{
			if (s->state == AL_PLAYING)
				s->state = AL_PAUSED;
		}
		else
			set_al_error(AL_INVALID_NAME);
	}
	al_unlock();
}

void alSourceQueueBuffers(ALuint source, ALsizei nb, const ALuint *buffers)
{
	if (nb < 0 || (!buffers && nb > 0))
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	for (ALsizei i = 0; i < nb; i++)
	{
		if (!get_buffer(buffers[i]))
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		if (s->queue.empty() && s->processed == 0)
			s->pos = 0.0;
		s->queue.push_back(buffers[i]);
	}
	al_unlock();
}

void alSourceUnqueueBuffers(ALuint source, ALsizei nb, ALuint *buffers)
{
	if (nb < 0 || (!buffers && nb > 0))
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	ALsizei available = (s->state == AL_STOPPED) ? (ALsizei) s->queue.size() : (ALsizei) s->processed;
	if (nb > available || s->queue.empty())
	{
		set_al_error(AL_INVALID_VALUE);
		al_unlock();
		return;
	}
	for (ALsizei i = 0; i < nb; i++)
	{
		buffers[i] = s->queue[0];
		s->queue.erase(s->queue.begin());
	}
	if (s->state == AL_STOPPED)
	{
		s->processed = s->queue.size();
		s->pos = 0.0;
	}
	else
	{
		if ((size_t) nb > s->processed)
			s->processed = 0;
		else
			s->processed -= (size_t) nb;
	}
	al_unlock();
}

void alSourcei(ALuint source, ALenum param, ALint value)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_BUFFER:
		if (value == 0)
			s->buffer = 0;
		else if (get_buffer((ALuint) value))
		{
			s->buffer = (ALuint) value;
			s->processed = 0;
			s->pos = 0.0;
		}
		else
			set_al_error(AL_INVALID_VALUE);
		break;
	case AL_LOOPING:
		s->looping = value != 0;
		break;
	case AL_SOURCE_RELATIVE:
		s->relative = value != 0;
		break;
	case AL_SAMPLE_OFFSET:
		source_set_sample_offset(*s, value);
		break;
	case AL_DIRECT_FILTER:
		s->directFilter = (ALuint) value;
		memset(s->directState, 0, sizeof(s->directState));
		break;
	case AL_CONE_INNER_ANGLE:
	case AL_CONE_OUTER_ANGLE:
		break;
	default:
		break;
	}
	al_unlock();
}

void alSourcef(ALuint source, ALenum param, ALfloat value)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_PITCH: s->pitch = value; break;
	case AL_GAIN: s->gain = value; break;
	case AL_MIN_GAIN: s->minGain = value; break;
	case AL_MAX_GAIN: s->maxGain = value; break;
	case AL_REFERENCE_DISTANCE: s->referenceDistance = value; break;
	case AL_ROLLOFF_FACTOR: s->rolloffFactor = value; break;
	case AL_MAX_DISTANCE: s->maxDistance = value; break;
	case AL_CONE_OUTER_GAIN: s->coneOuterGain = value; break;
	case AL_CONE_OUTER_GAINHF:
	case AL_AIR_ABSORPTION_FACTOR:
	case AL_ROOM_ROLLOFF_FACTOR: break;
	default: break;
	}
	al_unlock();
}

void alSourcefv(ALuint source, ALenum param, const ALfloat *values)
{
	if (!values)
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_POSITION:
		s->position[0] = values[0];
		s->position[1] = values[1];
		s->position[2] = values[2];
		break;
	case AL_VELOCITY:
		s->velocity[0] = values[0];
		s->velocity[1] = values[1];
		s->velocity[2] = values[2];
		break;
	case AL_DIRECTION:
		s->direction[0] = values[0];
		s->direction[1] = values[1];
		s->direction[2] = values[2];
		break;
	default:
		break;
	}
	al_unlock();
}

void alSource3i(ALuint source, ALenum param, ALint v1, ALint v2, ALint v3)
{
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_AUXILIARY_SEND_FILTER)
	{
		if (v2 < 0 || v2 >= MAX_SENDS)
		{
			set_al_error(AL_INVALID_VALUE);
		}
		else
		{
			s->sends[v2].slot = (ALuint) v1;
			s->sends[v2].filter = (ALuint) v3;
			memset(s->sendState[v2], 0, sizeof(s->sendState[v2]));
		}
	}
	else
	{
		set_al_error(AL_INVALID_ENUM);
	}
	al_unlock();
}

void alGetSourcei(ALuint source, ALenum param, ALint *value)
{
	if (!value)
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		*value = 0;
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_SOURCE_STATE: *value = (ALint) s->state; break;
	case AL_BUFFERS_QUEUED: *value = (ALint) s->queue.size(); break;
	case AL_BUFFERS_PROCESSED:
		if (s->state == AL_STOPPED)
			*value = (ALint) s->queue.size();
		else
			*value = (ALint) s->processed;
		break;
	case AL_SAMPLE_OFFSET:
		*value = source_sample_offset(*s);
		break;
	case AL_BUFFER: *value = (ALint) s->buffer; break;
	case AL_LOOPING: *value = s->looping ? AL_TRUE : AL_FALSE; break;
	case AL_SOURCE_RELATIVE: *value = s->relative ? AL_TRUE : AL_FALSE; break;
	case AL_CONE_INNER_ANGLE: *value = 360; break;
	case AL_CONE_OUTER_ANGLE: *value = 360; break;
	default: *value = 0; break;
	}
	al_unlock();
}

void alGetSourcef(ALuint source, ALenum param, ALfloat *value)
{
	if (!value)
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		*value = 0.0f;
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_PITCH: *value = s->pitch; break;
	case AL_GAIN: *value = s->gain; break;
	case AL_MIN_GAIN: *value = s->minGain; break;
	case AL_MAX_GAIN: *value = s->maxGain; break;
	case AL_REFERENCE_DISTANCE: *value = s->referenceDistance; break;
	case AL_ROLLOFF_FACTOR: *value = s->rolloffFactor; break;
	case AL_MAX_DISTANCE: *value = s->maxDistance; break;
	case AL_CONE_OUTER_GAIN: *value = s->coneOuterGain; break;
	case AL_SAMPLE_OFFSET: *value = (ALfloat) source_sample_offset(*s); break;
	default: *value = 0.0f; break;
	}
	al_unlock();
}

void alGetSourcefv(ALuint source, ALenum param, ALfloat *values)
{
	if (!values)
		return;
	al_lock();
	ALSource *s = get_source(source);
	if (!s)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_POSITION:
		values[0] = s->position[0];
		values[1] = s->position[1];
		values[2] = s->position[2];
		break;
	case AL_VELOCITY:
		values[0] = s->velocity[0];
		values[1] = s->velocity[1];
		values[2] = s->velocity[2];
		break;
	case AL_DIRECTION:
		values[0] = s->direction[0];
		values[1] = s->direction[1];
		values[2] = s->direction[2];
		break;
	default:
		break;
	}
	al_unlock();
}

void alListenerf(ALenum param, ALfloat value)
{
	al_lock();
	if (param == AL_GAIN)
		g_listener.gain = value;
	al_unlock();
}

void alListenerfv(ALenum param, const ALfloat *values)
{
	if (!values)
		return;
	al_lock();
	switch (param)
	{
	case AL_POSITION:
		for (int i = 0; i < 3; i++) g_listener.position[i] = values[i];
		break;
	case AL_VELOCITY:
		for (int i = 0; i < 3; i++) g_listener.velocity[i] = values[i];
		break;
	case AL_ORIENTATION:
		for (int i = 0; i < 6; i++) g_listener.orientation[i] = values[i];
		break;
	default:
		break;
	}
	al_unlock();
}

void alGetListenerf(ALenum param, ALfloat *value)
{
	if (!value)
		return;
	al_lock();
	if (param == AL_GAIN)
		*value = g_listener.gain;
	else
		*value = 0.0f;
	al_unlock();
}

void alGetListenerfv(ALenum param, ALfloat *values)
{
	if (!values)
		return;
	al_lock();
	switch (param)
	{
	case AL_POSITION:
		for (int i = 0; i < 3; i++) values[i] = g_listener.position[i];
		break;
	case AL_VELOCITY:
		for (int i = 0; i < 3; i++) values[i] = g_listener.velocity[i];
		break;
	case AL_ORIENTATION:
		for (int i = 0; i < 6; i++) values[i] = g_listener.orientation[i];
		break;
	default:
		break;
	}
	al_unlock();
}

void alDistanceModel(ALenum distanceModel)
{
	al_lock();
	g_listener.distanceModel = distanceModel;
	al_unlock();
}

void alDopplerFactor(ALfloat value)
{
	al_lock();
	g_listener.dopplerFactor = value;
	al_unlock();
}

ALfloat alGetFloat(ALenum param)
{
	ALfloat v = 0.0f;
	al_lock();
	if (param == AL_DOPPLER_FACTOR)
		v = g_listener.dopplerFactor;
	al_unlock();
	return v;
}

ALenum alGetError(void)
{
	if (!g_al_lock_ready)
		return AL_NO_ERROR;
	al_lock();
	ALenum err = g_al_error;
	g_al_error = AL_NO_ERROR;
	al_unlock();
	return err;
}

ALboolean alIsExtensionPresent(const ALchar *extname)
{
	if (extname && strcmp(extname, "AL_EXT_EFX") == 0)
		return AL_TRUE;
	return AL_FALSE;
}

void *alGetProcAddress(const ALchar *fname)
{
	if (!fname)
		return nullptr;
	struct ProcEntry { const char *name; void *fn; };
#define EFX_PROC(x) { #x, (void *) &x }
	static const ProcEntry procs[] =
	{
		EFX_PROC(alGenEffects), EFX_PROC(alDeleteEffects), EFX_PROC(alIsEffect),
		EFX_PROC(alEffecti), EFX_PROC(alEffectiv), EFX_PROC(alEffectf), EFX_PROC(alEffectfv),
		EFX_PROC(alGetEffecti), EFX_PROC(alGetEffectiv), EFX_PROC(alGetEffectf), EFX_PROC(alGetEffectfv),
		EFX_PROC(alGenFilters), EFX_PROC(alDeleteFilters), EFX_PROC(alIsFilter),
		EFX_PROC(alFilteri), EFX_PROC(alFilteriv), EFX_PROC(alFilterf), EFX_PROC(alFilterfv),
		EFX_PROC(alGetFilteri), EFX_PROC(alGetFilteriv), EFX_PROC(alGetFilterf), EFX_PROC(alGetFilterfv),
		EFX_PROC(alGenAuxiliaryEffectSlots), EFX_PROC(alDeleteAuxiliaryEffectSlots), EFX_PROC(alIsAuxiliaryEffectSlot),
		EFX_PROC(alAuxiliaryEffectSloti), EFX_PROC(alAuxiliaryEffectSlotiv),
		EFX_PROC(alAuxiliaryEffectSlotf), EFX_PROC(alAuxiliaryEffectSlotfv),
		EFX_PROC(alGetAuxiliaryEffectSloti), EFX_PROC(alGetAuxiliaryEffectSlotiv),
		EFX_PROC(alGetAuxiliaryEffectSlotf), EFX_PROC(alGetAuxiliaryEffectSlotfv),
		{ nullptr, nullptr }
	};
#undef EFX_PROC
	for (size_t i = 0; procs[i].name != nullptr; i++)
	{
		if (strcmp(procs[i].name, fname) == 0)
			return procs[i].fn;
	}
	return nullptr;
}

// ---------------------------------------------------------------------------
// ALC API
// ---------------------------------------------------------------------------

struct ALCdevice
{
	int dummy;
	bool isCapture;
	CLoveAudioCapture *capture;
};

struct ALCcontext
{
	int dummy;
};

static ALCdevice g_alc_device = {0, false, nullptr};
static ALCcontext g_alc_context = {0};
static ALCcontext *g_current_context = nullptr;

ALCdevice *alcOpenDevice(const ALCchar * /*devicename*/)
{
	ensure_lock();
	if (g_audio_output == nullptr)
	{
		g_audio_output = new CLoveAudioOutput();
		// Open outside the AL lock: MDA may deliver MaoscOpenComplete
		// synchronously, which mixes via al_mix() and takes the AL lock.
		g_audio_output->Open();
	}
	return &g_alc_device;
}

ALCboolean alcCloseDevice(ALCdevice *device)
{
	CLoveAudioOutput *toDelete = nullptr;
	al_lock();
	if (device == &g_alc_device && g_audio_output)
	{
		toDelete = g_audio_output;
		g_audio_output = nullptr;
	}
	g_current_context = nullptr;
	al_unlock();
	delete toDelete;
	return ALC_TRUE;
}

ALCcontext *alcCreateContext(ALCdevice *device, const ALCint * /*attrlist*/)
{
	if (device != &g_alc_device)
	{
		g_alc_error = ALC_INVALID_DEVICE;
		return nullptr;
	}
	return &g_alc_context;
}

ALCboolean alcMakeContextCurrent(ALCcontext *context)
{
	g_current_context = context;
	return ALC_TRUE;
}

ALCcontext *alcGetCurrentContext(void)
{
	return g_current_context;
}

ALCdevice *alcGetContextsDevice(ALCcontext *context)
{
	return context ? &g_alc_device : nullptr;
}

void alcDestroyContext(ALCcontext *context)
{
	if (context == &g_alc_context && g_current_context == context)
		g_current_context = nullptr;
}

ALCenum alcGetError(ALCdevice * /*device*/)
{
	ALCenum e = g_alc_error;
	g_alc_error = ALC_NO_ERROR;
	return e;
}

const ALCchar *alcGetString(ALCdevice *device, ALCenum param)
{
	if (device && device->isCapture)
	{
		if (param == ALC_CAPTURE_DEVICE_SPECIFIER || param == ALC_DEVICE_SPECIFIER)
			return "Symbian Microphone";
	}

	switch (param)
	{
	case ALC_DEFAULT_DEVICE_SPECIFIER:
	case ALC_DEVICE_SPECIFIER:
		return "Symbian Audio";
	case ALC_EXTENSIONS:
		return "";
	case ALC_CAPTURE_DEFAULT_DEVICE_SPECIFIER:
		return "Symbian Microphone";
	case ALC_CAPTURE_DEVICE_SPECIFIER:
	{
		// Double-NUL terminated list of capture devices.
		static const ALCchar list[] = "Symbian Microphone\0";
		return list;
	}
	default:
		return "";
	}
}

void alcGetIntegerv(ALCdevice *device, ALCenum param, ALCsizei size, ALCint *values)
{
	if (!values || size <= 0)
		return;
	for (ALCsizei i = 0; i < size; i++)
		values[i] = 0;
	if (device && device->isCapture && device->capture)
	{
		if (param == ALC_CAPTURE_SAMPLES)
		{
			values[0] = device->capture->Available();
			return;
		}
	}
	if (param == ALC_MAJOR_VERSION)
		values[0] = 1;
	else if (param == ALC_MINOR_VERSION)
		values[0] = 1;
	else if (param == ALC_MAX_AUXILIARY_SENDS)
		values[0] = MAX_SENDS;
	else if (param == ALC_EFX_MAJOR_VERSION)
		values[0] = 1;
	else if (param == ALC_EFX_MINOR_VERSION)
		values[0] = 0;
	else if (param == ALC_CAPTURE_SAMPLES)
		values[0] = 0;
}

ALCboolean alcIsExtensionPresent(ALCdevice * /*device*/, const ALCchar *extname)
{
	if (extname && strcmp(extname, "ALC_EXT_EFX") == 0)
		return ALC_TRUE;
	return ALC_FALSE;
}

void *alcGetProcAddress(ALCdevice * /*device*/, const ALCchar * /*funcname*/)
{
	return nullptr;
}

// ---------------------------------------------------------------------------
// OpenAL EFX extension API (effects, filters, auxiliary effect slots)
// ---------------------------------------------------------------------------

static inline int efx_param_index(ALenum param)
{
	int idx = ((int) param) & 0x0F;
	return (idx >= 1 && idx <= 15) ? idx : 0;
}

static void effect_set_defaults(ALEffect &e, ALenum type)
{
	for (int i = 0; i < 16; i++)
		e.params[i] = 0.0f;

	switch (type)
	{
	case AL_EFFECT_REVERB:
		e.params[1] = 1.0f;    // density
		e.params[2] = 1.0f;    // diffusion
		e.params[3] = 0.32f;   // gain
		e.params[4] = 0.89f;   // gainhf
		e.params[5] = 1.49f;   // decay_time
		e.params[6] = 0.83f;   // decay_hfratio
		e.params[7] = 0.05f;   // reflections_gain
		e.params[8] = 0.007f;  // reflections_delay
		e.params[9] = 1.26f;   // late_reverb_gain
		e.params[10] = 0.011f; // late_reverb_delay
		e.params[11] = 0.994f; // air_absorption_gainhf
		e.params[12] = 0.0f;   // room_rolloff_factor
		e.params[13] = 1.0f;   // decay_hflimit
		break;
	case AL_EFFECT_CHORUS:
		e.params[1] = 1.0f;    // waveform (triangle)
		e.params[2] = 90.0f;   // phase
		e.params[3] = 1.1f;    // rate
		e.params[4] = 0.1f;    // depth
		e.params[5] = 0.25f;   // feedback
		e.params[6] = 0.016f;  // delay
		break;
	case AL_EFFECT_DISTORTION:
		e.params[1] = 0.2f;    // edge
		e.params[2] = 0.05f;   // gain
		e.params[3] = 8000.0f; // lowpass_cutoff
		e.params[4] = 3600.0f; // eqcenter
		e.params[5] = 3600.0f; // eqbandwidth
		break;
	case AL_EFFECT_ECHO:
		e.params[1] = 0.1f;   // delay
		e.params[2] = 0.1f;   // lrdelay
		e.params[3] = 0.5f;   // damping
		e.params[4] = 0.5f;   // feedback
		e.params[5] = -1.0f;  // spread
		break;
	case AL_EFFECT_FLANGER:
		e.params[1] = 1.0f;   // waveform (triangle)
		e.params[2] = 0.0f;   // phase
		e.params[3] = 0.27f;  // rate
		e.params[4] = 1.0f;   // depth
		e.params[5] = -0.5f;  // feedback
		e.params[6] = 0.002f; // delay
		break;
	case AL_EFFECT_RING_MODULATOR:
		e.params[1] = 440.0f; // frequency
		e.params[2] = 800.0f; // highpass_cutoff
		e.params[3] = 0.0f;   // waveform (sine)
		break;
	case AL_EFFECT_COMPRESSOR:
		e.params[1] = 1.0f;   // onoff
		break;
	case AL_EFFECT_EQUALIZER:
		e.params[1] = 1.0f;      // low_gain
		e.params[2] = 200.0f;    // low_cutoff
		e.params[3] = 1.0f;      // mid1_gain
		e.params[4] = 500.0f;    // mid1_center
		e.params[5] = 1.0f;      // mid1_width
		e.params[6] = 1.0f;      // mid2_gain
		e.params[7] = 3000.0f;   // mid2_center
		e.params[8] = 1.0f;      // mid2_width
		e.params[9] = 1.0f;      // high_gain
		e.params[10] = 6000.0f;  // high_cutoff
		break;
	default:
		break;
	}
}

void alGenEffects(ALsizei n, ALuint *effects)
{
	if (n < 0 || (!effects && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		size_t idx = g_effects.size();
		for (size_t j = 0; j < g_effects.size(); j++)
		{
			if (!g_effects[j].used)
			{
				idx = j;
				break;
			}
		}
		if (idx == g_effects.size())
			g_effects.push_back(ALEffect());
		ALEffect &e = g_effects[idx];
		e = ALEffect();
		e.used = true;
		effects[i] = (ALuint) (idx + 1);
	}
	al_unlock();
}

void alDeleteEffects(ALsizei n, const ALuint *effects)
{
	if (n < 0 || (!effects && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALEffect *e = get_effect(effects[i]);
		if (!e)
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		for (size_t s = 0; s < g_slots.size(); s++)
		{
			ALSlot &sl = g_slots[s];
			if (sl.used && sl.effect == effects[i])
			{
				sl.effect = 0;
				delete sl.dsp;
				sl.dsp = nullptr;
			}
		}
		*e = ALEffect();
		e->used = false;
	}
	al_unlock();
}

ALboolean alIsEffect(ALuint effect)
{
	al_lock();
	ALboolean result = get_effect(effect) ? AL_TRUE : AL_FALSE;
	al_unlock();
	return result;
}

void alEffecti(ALuint effect, ALenum param, ALint value)
{
	al_lock();
	ALEffect *e = get_effect(effect);
	if (!e)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_EFFECT_TYPE)
	{
		e->type = value;
		effect_set_defaults(*e, value);
		e->rev++;
	}
	else
	{
		int idx = efx_param_index(param);
		if (idx == 0)
		{
			set_al_error(AL_INVALID_ENUM);
		}
		else
		{
			e->params[idx] = (float) value;
			e->rev++;
		}
	}
	al_unlock();
}

void alEffectiv(ALuint effect, ALenum param, const ALint *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alEffecti(effect, param, values[0]);
}

void alEffectf(ALuint effect, ALenum param, ALfloat value)
{
	al_lock();
	ALEffect *e = get_effect(effect);
	if (!e)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	int idx = efx_param_index(param);
	if (idx == 0)
	{
		set_al_error(AL_INVALID_ENUM);
	}
	else
	{
		e->params[idx] = value;
		e->rev++;
	}
	al_unlock();
}

void alEffectfv(ALuint effect, ALenum param, const ALfloat *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alEffectf(effect, param, values[0]);
}

void alGetEffecti(ALuint effect, ALenum param, ALint *value)
{
	if (!value)
		return;
	al_lock();
	ALEffect *e = get_effect(effect);
	if (!e)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_EFFECT_TYPE)
		*value = (ALint) e->type;
	else
	{
		int idx = efx_param_index(param);
		if (idx == 0)
			set_al_error(AL_INVALID_ENUM);
		else
			*value = (ALint) e->params[idx];
	}
	al_unlock();
}

void alGetEffectiv(ALuint effect, ALenum param, ALint *values)
{
	if (values)
		alGetEffecti(effect, param, &values[0]);
}

void alGetEffectf(ALuint effect, ALenum param, ALfloat *value)
{
	if (!value)
		return;
	al_lock();
	ALEffect *e = get_effect(effect);
	if (!e)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	int idx = efx_param_index(param);
	if (idx == 0)
		set_al_error(AL_INVALID_ENUM);
	else
		*value = e->params[idx];
	al_unlock();
}

void alGetEffectfv(ALuint effect, ALenum param, ALfloat *values)
{
	if (values)
		alGetEffectf(effect, param, &values[0]);
}

void alGenFilters(ALsizei n, ALuint *filters)
{
	if (n < 0 || (!filters && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		size_t idx = g_filters.size();
		for (size_t j = 0; j < g_filters.size(); j++)
		{
			if (!g_filters[j].used)
			{
				idx = j;
				break;
			}
		}
		if (idx == g_filters.size())
			g_filters.push_back(ALFilter());
		ALFilter &f = g_filters[idx];
		f = ALFilter();
		f.used = true;
		filter_update(f);
		filters[i] = (ALuint) (idx + 1);
	}
	al_unlock();
}

void alDeleteFilters(ALsizei n, const ALuint *filters)
{
	if (n < 0 || (!filters && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALFilter *f = get_filter(filters[i]);
		if (!f)
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		*f = ALFilter();
		f->used = false;
	}
	al_unlock();
}

ALboolean alIsFilter(ALuint filter)
{
	al_lock();
	ALboolean result = get_filter(filter) ? AL_TRUE : AL_FALSE;
	al_unlock();
	return result;
}

void alFilteri(ALuint filter, ALenum param, ALint value)
{
	al_lock();
	ALFilter *f = get_filter(filter);
	if (!f)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_FILTER_TYPE)
	{
		f->type = value;
		f->gain = 1.0f;
		f->gainhf = 1.0f;
		f->gainlf = 1.0f;
		filter_update(*f);
	}
	else
	{
		set_al_error(AL_INVALID_ENUM);
	}
	al_unlock();
}

void alFilteriv(ALuint filter, ALenum param, const ALint *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alFilteri(filter, param, values[0]);
}

void alFilterf(ALuint filter, ALenum param, ALfloat value)
{
	al_lock();
	ALFilter *f = get_filter(filter);
	if (!f)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	bool ok = true;
	switch (f->type)
	{
	case AL_FILTER_LOWPASS:
		if (param == AL_LOWPASS_GAIN)
			f->gain = clampf(value, 0.0f, 1.0f);
		else if (param == AL_LOWPASS_GAINHF)
			f->gainhf = clampf(value, 0.0f, 1.0f);
		else
			ok = false;
		break;
	case AL_FILTER_HIGHPASS:
		if (param == AL_HIGHPASS_GAIN)
			f->gain = clampf(value, 0.0f, 1.0f);
		else if (param == AL_HIGHPASS_GAINLF)
			f->gainlf = clampf(value, 0.0f, 1.0f);
		else
			ok = false;
		break;
	case AL_FILTER_BANDPASS:
		if (param == AL_BANDPASS_GAIN)
			f->gain = clampf(value, 0.0f, 1.0f);
		else if (param == AL_BANDPASS_GAINLF)
			f->gainlf = clampf(value, 0.0f, 1.0f);
		else if (param == AL_BANDPASS_GAINHF)
			f->gainhf = clampf(value, 0.0f, 1.0f);
		else
			ok = false;
		break;
	default:
		ok = false;
		break;
	}
	if (ok)
		filter_update(*f);
	else
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alFilterfv(ALuint filter, ALenum param, const ALfloat *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alFilterf(filter, param, values[0]);
}

void alGetFilteri(ALuint filter, ALenum param, ALint *value)
{
	if (!value)
		return;
	al_lock();
	ALFilter *f = get_filter(filter);
	if (!f)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_FILTER_TYPE)
		*value = (ALint) f->type;
	else
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alGetFilteriv(ALuint filter, ALenum param, ALint *values)
{
	if (values)
		alGetFilteri(filter, param, &values[0]);
}

void alGetFilterf(ALuint filter, ALenum param, ALfloat *value)
{
	if (!value)
		return;
	al_lock();
	ALFilter *f = get_filter(filter);
	if (!f)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	bool ok = true;
	switch (f->type)
	{
	case AL_FILTER_LOWPASS:
		if (param == AL_LOWPASS_GAIN) *value = f->gain;
		else if (param == AL_LOWPASS_GAINHF) *value = f->gainhf;
		else ok = false;
		break;
	case AL_FILTER_HIGHPASS:
		if (param == AL_HIGHPASS_GAIN) *value = f->gain;
		else if (param == AL_HIGHPASS_GAINLF) *value = f->gainlf;
		else ok = false;
		break;
	case AL_FILTER_BANDPASS:
		if (param == AL_BANDPASS_GAIN) *value = f->gain;
		else if (param == AL_BANDPASS_GAINLF) *value = f->gainlf;
		else if (param == AL_BANDPASS_GAINHF) *value = f->gainhf;
		else ok = false;
		break;
	default:
		ok = false;
		break;
	}
	if (!ok)
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alGetFilterfv(ALuint filter, ALenum param, ALfloat *values)
{
	if (values)
		alGetFilterf(filter, param, &values[0]);
}

void alGenAuxiliaryEffectSlots(ALsizei n, ALuint *effectslots)
{
	if (n < 0 || (!effectslots && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		size_t idx = g_slots.size();
		for (size_t j = 0; j < g_slots.size(); j++)
		{
			if (!g_slots[j].used)
			{
				idx = j;
				break;
			}
		}
		if (idx == g_slots.size())
		{
			if (g_slots.size() >= (size_t) MAX_SLOTS)
			{
				set_al_error(AL_INVALID_VALUE);
				break;
			}
			g_slots.push_back(ALSlot());
		}
		ALSlot &sl = g_slots[idx];
		if (sl.dsp)
		{
			delete sl.dsp;
			sl.dsp = nullptr;
		}
		sl = ALSlot();
		sl.used = true;
		effectslots[i] = (ALuint) (idx + 1);
	}
	al_unlock();
}

void alDeleteAuxiliaryEffectSlots(ALsizei n, const ALuint *effectslots)
{
	if (n < 0 || (!effectslots && n > 0))
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	al_lock();
	for (ALsizei i = 0; i < n; i++)
	{
		ALSlot *sl = get_slot(effectslots[i]);
		if (!sl)
		{
			set_al_error(AL_INVALID_NAME);
			continue;
		}
		if (sl->dsp)
		{
			delete sl->dsp;
			sl->dsp = nullptr;
		}
		*sl = ALSlot();
		sl->used = false;
	}
	al_unlock();
}

ALboolean alIsAuxiliaryEffectSlot(ALuint effectslot)
{
	al_lock();
	ALboolean result = get_slot(effectslot) ? AL_TRUE : AL_FALSE;
	al_unlock();
	return result;
}

void alAuxiliaryEffectSloti(ALuint effectslot, ALenum param, ALint iValue)
{
	al_lock();
	ALSlot *sl = get_slot(effectslot);
	if (!sl)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	switch (param)
	{
	case AL_EFFECTSLOT_EFFECT:
		if (iValue == 0)
		{
			sl->effect = 0;
			if (sl->dsp)
			{
				delete sl->dsp;
				sl->dsp = nullptr;
			}
		}
		else
		{
			ALEffect *e = get_effect((ALuint) iValue);
			if (!e)
			{
				set_al_error(AL_INVALID_VALUE);
			}
			else
			{
				sl->effect = (ALuint) iValue;
				if (!sl->dsp)
					sl->dsp = new SlotDSP();
				sl->dsp->rev = 0;
			}
		}
		break;
	case AL_EFFECTSLOT_AUXILIARY_SEND_AUTO:
		break;
	default:
		set_al_error(AL_INVALID_ENUM);
		break;
	}
	al_unlock();
}

void alAuxiliaryEffectSlotiv(ALuint effectslot, ALenum param, const ALint *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alAuxiliaryEffectSloti(effectslot, param, values[0]);
}

void alAuxiliaryEffectSlotf(ALuint effectslot, ALenum param, ALfloat flValue)
{
	al_lock();
	ALSlot *sl = get_slot(effectslot);
	if (!sl)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_EFFECTSLOT_GAIN)
		sl->gain = clampf(flValue, 0.0f, 16.0f);
	else
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alAuxiliaryEffectSlotfv(ALuint effectslot, ALenum param, const ALfloat *values)
{
	if (!values)
	{
		set_al_error(AL_INVALID_VALUE);
		return;
	}
	alAuxiliaryEffectSlotf(effectslot, param, values[0]);
}

void alGetAuxiliaryEffectSloti(ALuint effectslot, ALenum param, ALint *iValue)
{
	if (!iValue)
		return;
	al_lock();
	ALSlot *sl = get_slot(effectslot);
	if (!sl)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_EFFECTSLOT_EFFECT)
		*iValue = (ALint) sl->effect;
	else
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alGetAuxiliaryEffectSlotiv(ALuint effectslot, ALenum param, ALint *piValues)
{
	if (piValues)
		alGetAuxiliaryEffectSloti(effectslot, param, &piValues[0]);
}

void alGetAuxiliaryEffectSlotf(ALuint effectslot, ALenum param, ALfloat *flValue)
{
	if (!flValue)
		return;
	al_lock();
	ALSlot *sl = get_slot(effectslot);
	if (!sl)
	{
		set_al_error(AL_INVALID_NAME);
		al_unlock();
		return;
	}
	if (param == AL_EFFECTSLOT_GAIN)
		*flValue = sl->gain;
	else
		set_al_error(AL_INVALID_ENUM);
	al_unlock();
}

void alGetAuxiliaryEffectSlotfv(ALuint effectslot, ALenum param, ALfloat *pflValues)
{
	if (pflValues)
		alGetAuxiliaryEffectSlotf(effectslot, param, &pflValues[0]);
}

ALCdevice *alcCaptureOpenDevice(const ALCchar * /*devicename*/, ALCuint frequency, ALCenum format, ALCsizei /*buffersize*/)
{
	int channels = 0, bits = 0;
	switch (format)
	{
	case AL_FORMAT_MONO8: channels = 1; bits = 8; break;
	case AL_FORMAT_MONO16: channels = 1; bits = 16; break;
	case AL_FORMAT_STEREO8: channels = 2; bits = 8; break;
	case AL_FORMAT_STEREO16: channels = 2; bits = 16; break;
	default:
		g_alc_error = ALC_INVALID_VALUE;
		return nullptr;
	}
	if (frequency < 4000 || frequency > 96000)
	{
		g_alc_error = ALC_INVALID_VALUE;
		return nullptr;
	}

	CLoveAudioCapture *cap = new CLoveAudioCapture((int) frequency, channels, bits);
	if (!cap->Open())
	{
		delete cap;
		g_alc_error = ALC_INVALID_VALUE;
		return nullptr;
	}

	ALCdevice *dev = new ALCdevice();
	dev->dummy = 0;
	dev->isCapture = true;
	dev->capture = cap;
	return dev;
}

ALCboolean alcCaptureCloseDevice(ALCdevice *device)
{
	if (!device || !device->isCapture)
		return ALC_FALSE;
	CLoveAudioCapture *cap = device->capture;
	device->capture = nullptr;
	delete cap;
	delete device;
	return ALC_TRUE;
}

void alcCaptureStart(ALCdevice *device)
{
	if (device && device->isCapture && device->capture)
		device->capture->Start();
}

void alcCaptureStop(ALCdevice *device)
{
	if (device && device->isCapture && device->capture)
		device->capture->Stop();
}

void alcCaptureSamples(ALCdevice *device, ALCvoid *buffer, ALCsizei samples)
{
	if (device && device->isCapture && device->capture)
		device->capture->Read(buffer, samples);
	else if (buffer && samples > 0)
		memset(buffer, 0, (size_t) samples * 4);
}

} // extern "C"
