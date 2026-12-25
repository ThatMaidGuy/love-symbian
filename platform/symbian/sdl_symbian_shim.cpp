// Minimal SDL2 API shim for the LÖVE 11.4 Symbian^3 port.
//
// The Symbian EGL window/context is owned by CLoveContainer.  This file
// implements just enough of SDL2's API (video, GL context, events, timer,
// mouse, keyboard, filesystem) for LÖVE's SDL-based modules to run on top of
// that container.  No SDL2 core sources are compiled into the binary.

#include <SDL.h>
#include <SDL_syswm.h>

#include <GLES2/gl2.h>
#include <EGL/egl.h>

#include <e32std.h>
#include <e32hal.h>

#include <pthread.h>
#include <sys/time.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "sdl_symbian_shim.h"

// ---------------------------------------------------------------------------
// Internal state
// ---------------------------------------------------------------------------

struct SDL_Window
{
	int w;
	int h;
	int x;
	int y;
	Uint32 flags;
	char title[256];
	bool grab;
};

struct SDL_Cursor
{
	int id;
};

struct SDL_mutex
{
	pthread_mutex_t mutex;
};

struct SDL_cond
{
	pthread_cond_t cond;
};

struct SDL_Thread
{
	pthread_t thread;
	SDL_ThreadFunction fn;
	void *data;
	int retval;
};

struct _SDL_Joystick
{
	int dummy;
};

struct _SDL_GameController
{
	int dummy;
};

struct _SDL_Haptic
{
	int dummy;
};

namespace
{
	const int QUEUE_MAX = 128;

	SDL_Window *g_window = nullptr;
	SDL_Window g_window_storage;
	SDL_GLContext g_context = nullptr;
	SDL_Cursor g_default_cursor = { 0 };
	int g_video_w = 640;
	int g_video_h = 360;
	int g_pixel_w = 640;
	int g_pixel_h = 360;
	volatile bool g_quit = false;
	bool g_gl_initialized = false;
	int g_swap_interval = 0;

	// GL attributes we care about (SDL_GL_MULTISAMPLESAMPLES etc).
	struct GLAttr { SDL_GLattr attr; int value; };
	GLAttr g_gl_attrs[32];
	int g_gl_attr_count = 0;

	int g_gl_attr_get(SDL_GLattr attr, int defval = 0)
	{
		for (int i = 0; i < g_gl_attr_count; i++)
			if (g_gl_attrs[i].attr == attr)
				return g_gl_attrs[i].value;
		return defval;
	}

	void g_gl_attr_set(SDL_GLattr attr, int value)
	{
		for (int i = 0; i < g_gl_attr_count; i++)
		{
			if (g_gl_attrs[i].attr == attr)
			{
				g_gl_attrs[i].value = value;
				return;
			}
		}
		if (g_gl_attr_count < (int) (sizeof(g_gl_attrs) / sizeof(g_gl_attrs[0])))
		{
			g_gl_attrs[g_gl_attr_count].attr = attr;
			g_gl_attrs[g_gl_attr_count].value = value;
			g_gl_attr_count++;
		}
	}

	// Error string
	char g_error[512] = "";

	void set_error(const char *fmt, ...)
	{
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(g_error, sizeof(g_error), fmt, ap);
		va_end(ap);
	}

	// Event queue
	SDL_Event g_queue[QUEUE_MAX];
	int g_queue_head = 0;
	int g_queue_count = 0;

	SDL_EventFilter g_watchers[8];
	void *g_watcher_data[8];
	int g_watcher_count = 0;

	void queue_push(const SDL_Event &ev)
	{
		for (int i = 0; i < g_watcher_count; i++)
		{
			if (g_watchers[i])
				g_watchers[i](g_watcher_data[i], (SDL_Event *) &ev);
		}

		if (g_queue_count >= QUEUE_MAX)
			return;
		int idx = (g_queue_head + g_queue_count) % QUEUE_MAX;
		g_queue[idx] = ev;
		g_queue_count++;
	}

	bool queue_pop(SDL_Event *out)
	{
		if (g_queue_count <= 0)
			return false;
		if (out)
			*out = g_queue[g_queue_head];
		g_queue_head = (g_queue_head + 1) % QUEUE_MAX;
		g_queue_count--;
		return true;
	}

	void queue_flush(Uint32 type)
	{
		SDL_Event tmp[QUEUE_MAX];
		int n = 0;
		SDL_Event ev;
		while (queue_pop(&ev))
		{
			if (ev.type != type)
				tmp[n++] = ev;
		}
		g_queue_head = 0;
		g_queue_count = 0;
		for (int i = 0; i < n; i++)
			queue_push(tmp[i]);
	}

	// Hints
	struct Hint { char name[64]; char value[128]; };
	Hint g_hints[16];
	int g_hint_count = 0;

	// Input state
	Uint8 g_key_state[SDL_NUM_SCANCODES];
	Sint32 g_mouse_x = 0;
	Sint32 g_mouse_y = 0;
	Uint32 g_mouse_buttons = 0;
	bool g_mouse_visible = true;
	bool g_relative_mode = false;
	Sint32 g_touch_last_x = 0;
	Sint32 g_touch_last_y = 0;
	bool g_touch_down = false;

	void (*g_swap_hook)(void) = nullptr;

	// Timer state
	bool g_timer_init = false;
	TUint g_tick_start = 0;
	TUint g_tick_period_us = 1000;

	void timer_init_once()
	{
		if (g_timer_init)
			return;
		g_timer_init = true;
		TTimeIntervalMicroSeconds32 period(1000);
		UserHal::TickPeriod(period);
		TUint us = (TUint) period.Int();
		if (us == 0)
			us = 1000;
		g_tick_period_us = us;
		g_tick_start = User::TickCount();
	}

	Uint64 get_ticks_us()
	{
		timer_init_once();
		TUint now = User::TickCount();
		TUint delta = (TUint) (now - g_tick_start);
		return (Uint64) delta * (Uint64) g_tick_period_us;
	}

	Uint32 get_ticks_ms()
	{
		return (Uint32) (get_ticks_us() / 1000ULL);
	}

	// GLES2 core function table.  eglGetProcAddress on Symbian may not
	// return core GLES2 entry points, so resolve those directly from the
	// linked libGLESv2.
	//
	// LÖVE sometimes binds the draw/read framebuffer targets separately
	// (GL_DRAW_FRAMEBUFFER / GL_READ_FRAMEBUFFER), which are OpenGL ES 3.0
	// / desktop GL enums.  VideoCore III only implements ES 2.0, where the
	// single GL_FRAMEBUFFER target must be used instead.
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
	static void symbian_glBindFramebuffer(GLenum target, GLuint framebuffer)
	{
		if (target == GL_DRAW_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER)
			target = GL_FRAMEBUFFER;
		::glBindFramebuffer(target, framebuffer);
	}

	struct ProcEntry { const char *name; void *ptr; };
#define G(name) { #name, (void *) &::name }
	const ProcEntry g_gles_procs[] = {
		G(glActiveTexture), G(glAttachShader), G(glBindAttribLocation),
		G(glBindBuffer), { "glBindFramebuffer", (void *) &symbian_glBindFramebuffer }, G(glBindRenderbuffer),
		G(glBindTexture), G(glBlendColor), G(glBlendEquation),
		G(glBlendEquationSeparate), G(glBlendFunc), G(glBlendFuncSeparate),
		G(glBufferData), G(glBufferSubData), G(glCheckFramebufferStatus),
		G(glClear), G(glClearColor), G(glClearDepthf), G(glClearStencil),
		G(glColorMask), G(glCompileShader), G(glCompressedTexImage2D),
		G(glCompressedTexSubImage2D), G(glCopyTexImage2D),
		G(glCopyTexSubImage2D), G(glCreateProgram), G(glCreateShader),
		G(glCullFace), G(glDeleteBuffers), G(glDeleteFramebuffers),
		G(glDeleteProgram), G(glDeleteRenderbuffers), G(glDeleteShader),
		G(glDeleteTextures), G(glDepthFunc), G(glDepthMask), G(glDepthRangef),
		G(glDetachShader), G(glDisable), G(glDisableVertexAttribArray),
		G(glDrawArrays), G(glDrawElements), G(glEnable),
		G(glEnableVertexAttribArray), G(glFinish), G(glFlush),
		G(glFramebufferRenderbuffer), G(glFramebufferTexture2D),
		G(glFrontFace), G(glGenBuffers), G(glGenFramebuffers),
		G(glGenRenderbuffers), G(glGenTextures), G(glGenerateMipmap),
		G(glGetActiveAttrib), G(glGetActiveUniform), G(glGetAttachedShaders),
		G(glGetAttribLocation), G(glGetBooleanv), G(glGetBufferParameteriv),
		G(glGetError), G(glGetFloatv),
		G(glGetFramebufferAttachmentParameteriv), G(glGetIntegerv),
		G(glGetProgramInfoLog), G(glGetProgramiv),
		G(glGetRenderbufferParameteriv), G(glGetShaderInfoLog),
		G(glGetShaderPrecisionFormat), G(glGetShaderSource),
		G(glGetShaderiv), G(glGetString), G(glGetTexParameterfv),
		G(glGetTexParameteriv), G(glGetUniformLocation), G(glGetUniformfv),
		G(glGetUniformiv), G(glGetVertexAttribPointerv),
		G(glGetVertexAttribfv), G(glGetVertexAttribiv), G(glHint),
		G(glIsBuffer), G(glIsEnabled), G(glIsFramebuffer), G(glIsProgram),
		G(glIsRenderbuffer), G(glIsShader), G(glIsTexture), G(glLineWidth),
		G(glLinkProgram), G(glPixelStorei), G(glPolygonOffset),
		G(glReadPixels), G(glReleaseShaderCompiler), G(glRenderbufferStorage),
		G(glSampleCoverage), G(glScissor), G(glShaderBinary),
		G(glShaderSource), G(glStencilFunc), G(glStencilFuncSeparate),
		G(glStencilMask), G(glStencilMaskSeparate), G(glStencilOp),
		G(glStencilOpSeparate), G(glTexImage2D), G(glTexParameterf),
		G(glTexParameterfv), G(glTexParameteri), G(glTexParameteriv),
		G(glTexSubImage2D), G(glUniform1f), G(glUniform1fv), G(glUniform1i),
		G(glUniform1iv), G(glUniform2f), G(glUniform2fv), G(glUniform2i),
		G(glUniform2iv), G(glUniform3f), G(glUniform3fv), G(glUniform3i),
		G(glUniform3iv), G(glUniform4f), G(glUniform4fv), G(glUniform4i),
		G(glUniform4iv), G(glUniformMatrix2fv), G(glUniformMatrix3fv),
		G(glUniformMatrix4fv), G(glUseProgram), G(glValidateProgram),
		G(glVertexAttrib1f), G(glVertexAttrib1fv), G(glVertexAttrib2f),
		G(glVertexAttrib2fv), G(glVertexAttrib3f), G(glVertexAttrib3fv),
		G(glVertexAttrib4f), G(glVertexAttrib4fv), G(glVertexAttribPointer),
		G(glViewport),
	};
#undef G

	void fill_key_name(SDL_Keysym &keysym, SDL_Scancode scancode)
	{
		keysym.scancode = scancode;
		keysym.sym = SDL_GetKeyFromScancode(scancode);
		keysym.mod = KMOD_NONE;
	}
}

// ---------------------------------------------------------------------------
// Internal Symbian hooks
// ---------------------------------------------------------------------------

extern "C" void SYMBIAN_SDL_SetVideoSize(int width, int height)
{
	g_video_w = width;
	g_pixel_w = width;
	g_video_h = height;
	g_pixel_h = height;
}

extern "C" void SYMBIAN_SDL_SetSwapHook(void (*hook)(void))
{
	g_swap_hook = hook;
}

extern "C" void SYMBIAN_SDL_PushPointer(int kind, int x, int y)
{
	if (!g_window)
		return;

	int w = g_window->w > 0 ? g_window->w : g_video_w;
	int h = g_window->h > 0 ? g_window->h : g_video_h;
	if (w <= 0) w = 640;
	if (h <= 0) h = 360;

	float nx = (float) x / (float) w;
	float ny = (float) y / (float) h;
	int dx = x - g_touch_last_x;
	int dy = y - g_touch_last_y;

	Uint32 ts = get_ticks_ms();

	if (kind == 0)
	{
		g_mouse_x = x;
		g_mouse_y = y;
		g_mouse_buttons = SDL_BUTTON_LMASK;
		g_touch_down = true;

		SDL_Event ev;
		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_MOUSEMOTION;
		ev.motion.timestamp = ts;
		ev.motion.which = SDL_TOUCH_MOUSEID;
		ev.motion.state = SDL_BUTTON_LMASK;
		ev.motion.x = x;
		ev.motion.y = y;
		ev.motion.xrel = dx;
		ev.motion.yrel = dy;
		queue_push(ev);

		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_MOUSEBUTTONDOWN;
		ev.button.timestamp = ts;
		ev.button.which = SDL_TOUCH_MOUSEID;
		ev.button.button = SDL_BUTTON_LEFT;
		ev.button.state = SDL_PRESSED;
		ev.button.clicks = 1;
		ev.button.x = x;
		ev.button.y = y;
		queue_push(ev);

		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_FINGERDOWN;
		ev.tfinger.timestamp = ts;
		ev.tfinger.touchId = 0;
		ev.tfinger.fingerId = 1;
		ev.tfinger.x = nx;
		ev.tfinger.y = ny;
		ev.tfinger.dx = 0.0f;
		ev.tfinger.dy = 0.0f;
		ev.tfinger.pressure = 1.0f;
		queue_push(ev);
	}
	else if (kind == 2)
	{
		g_mouse_x = x;
		g_mouse_y = y;
		g_mouse_buttons = 0;
		g_touch_down = false;

		SDL_Event ev;
		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_MOUSEBUTTONUP;
		ev.button.timestamp = ts;
		ev.button.which = SDL_TOUCH_MOUSEID;
		ev.button.button = SDL_BUTTON_LEFT;
		ev.button.state = SDL_RELEASED;
		ev.button.clicks = 1;
		ev.button.x = x;
		ev.button.y = y;
		queue_push(ev);

		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_FINGERUP;
		ev.tfinger.timestamp = ts;
		ev.tfinger.touchId = 0;
		ev.tfinger.fingerId = 1;
		ev.tfinger.x = nx;
		ev.tfinger.y = ny;
		ev.tfinger.dx = 0.0f;
		ev.tfinger.dy = 0.0f;
		ev.tfinger.pressure = 0.0f;
		queue_push(ev);
	}
	else
	{
		g_mouse_x = x;
		g_mouse_y = y;
		if (g_touch_down)
			g_mouse_buttons = SDL_BUTTON_LMASK;

		SDL_Event ev;
		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_MOUSEMOTION;
		ev.motion.timestamp = ts;
		ev.motion.which = SDL_TOUCH_MOUSEID;
		ev.motion.state = g_touch_down ? SDL_BUTTON_LMASK : 0;
		ev.motion.x = x;
		ev.motion.y = y;
		ev.motion.xrel = dx;
		ev.motion.yrel = dy;
		queue_push(ev);

		if (g_touch_down)
		{
			memset(&ev, 0, sizeof(ev));
			ev.type = SDL_FINGERMOTION;
			ev.tfinger.timestamp = ts;
			ev.tfinger.touchId = 0;
			ev.tfinger.fingerId = 1;
			ev.tfinger.x = nx;
			ev.tfinger.y = ny;
			ev.tfinger.dx = (float) dx / (float) w;
			ev.tfinger.dy = (float) dy / (float) h;
			ev.tfinger.pressure = 1.0f;
			queue_push(ev);
		}
	}

	g_touch_last_x = x;
	g_touch_last_y = y;
}

// ---------------------------------------------------------------------------
// SDL core API
// ---------------------------------------------------------------------------

extern "C" {

#ifdef SDL_free
#undef SDL_free
#endif
void SDL_free(void *mem) { free(mem); }

int SDL_Init(Uint32 /*flags*/) { return 0; }
int SDL_InitSubSystem(Uint32 /*flags*/) { return 0; }
void SDL_QuitSubSystem(Uint32 /*flags*/) {}
void SDL_Quit(void) {}
Uint32 SDL_WasInit(Uint32 flags) { return flags; }
void SDL_SetMainReady(void) {}

const char *SDL_GetPlatform(void) { return "Symbian"; }
const char *SDL_GetError(void) { return g_error; }
void SDL_ClearError(void) { g_error[0] = '\0'; }

int SDL_SetError(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(g_error, sizeof(g_error), fmt, ap);
	va_end(ap);
	return -1;
}

void SDL_GetVersion(SDL_version *ver)
{
	if (ver)
	{
		ver->major = SDL_MAJOR_VERSION;
		ver->minor = SDL_MINOR_VERSION;
		ver->patch = SDL_PATCHLEVEL;
	}
}

const char *SDL_GetRevision(void) { return "symbian-shim"; }
int SDL_GetRevisionNumber(void) { return 0; }

// --- timer ---
Uint32 SDL_GetTicks(void) { return get_ticks_ms(); }
Uint64 SDL_GetTicks64(void) { return get_ticks_us() / 1000ULL; }
Uint64 SDL_GetPerformanceCounter(void) { return get_ticks_us(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000ULL; }

void SDL_Delay(Uint32 ms)
{
	if (ms > 0)
		User::After(TTimeIntervalMicroSeconds32((TInt) ms * 1000));
}

// --- filesystem ---
char *SDL_GetBasePath(void)
{
	const char *p = "/data/Others/Love/";
	char *out = (char *) malloc(strlen(p) + 1);
	if (out)
		strcpy(out, p);
	return out;
}

char *SDL_GetPrefPath(const char * /*org*/, const char *app)
{
	char buf[256];
	snprintf(buf, sizeof(buf), "/data/Others/Love/save/%s/", (app && *app) ? app : "game");
	char *out = (char *) malloc(strlen(buf) + 1);
	if (out)
		strcpy(out, buf);
	return out;
}

// --- hints ---
SDL_bool SDL_SetHint(const char *name, const char *value)
{
	if (!name)
		return SDL_FALSE;
	for (int i = 0; i < g_hint_count; i++)
	{
		if (strcmp(g_hints[i].name, name) == 0)
		{
			snprintf(g_hints[i].value, sizeof(g_hints[i].value), "%s", value ? value : "");
			return SDL_TRUE;
		}
	}
	if (g_hint_count < (int) (sizeof(g_hints) / sizeof(g_hints[0])))
	{
		snprintf(g_hints[g_hint_count].name, sizeof(g_hints[g_hint_count].name), "%s", name);
		snprintf(g_hints[g_hint_count].value, sizeof(g_hints[g_hint_count].value), "%s", value ? value : "");
		g_hint_count++;
	}
	return SDL_TRUE;
}

SDL_bool SDL_SetHintWithPriority(const char *name, const char *value, SDL_HintPriority /*priority*/)
{
	return SDL_SetHint(name, value);
}

const char *SDL_GetHint(const char *name)
{
	if (!name)
		return nullptr;
	for (int i = 0; i < g_hint_count; i++)
		if (strcmp(g_hints[i].name, name) == 0)
			return g_hints[i].value;
	return nullptr;
}

SDL_bool SDL_GetHintBoolean(const char *name, SDL_bool default_value)
{
	const char *v = SDL_GetHint(name);
	if (!v || !*v)
		return default_value;
	if (strcmp(v, "0") == 0 || strcmp(v, "false") == 0 || strcmp(v, "FALSE") == 0)
		return SDL_FALSE;
	return SDL_TRUE;
}

// --- video ---
const char *SDL_GetCurrentVideoDriver(void) { return "symbian"; }

int SDL_GetNumVideoDisplays(void) { return 1; }

const char *SDL_GetDisplayName(int displayIndex)
{
	return displayIndex == 0 ? "Nokia C6-01" : nullptr;
}

SDL_DisplayOrientation SDL_GetDisplayOrientation(int displayIndex)
{
	return displayIndex == 0 ? SDL_ORIENTATION_LANDSCAPE : SDL_ORIENTATION_UNKNOWN;
}

int SDL_GetDisplayBounds(int displayIndex, SDL_Rect *rect)
{
	if (displayIndex != 0 || !rect)
		return -1;
	rect->x = 0;
	rect->y = 0;
	rect->w = g_video_w;
	rect->h = g_video_h;
	return 0;
}

int SDL_GetDisplayUsableBounds(int displayIndex, SDL_Rect *rect)
{
	return SDL_GetDisplayBounds(displayIndex, rect);
}

int SDL_GetDisplayDPI(int displayIndex, float *ddpi, float *hdpi, float *vdpi)
{
	if (displayIndex != 0)
		return -1;
	if (ddpi) *ddpi = 60.0f;
	if (hdpi) *hdpi = 60.0f;
	if (vdpi) *vdpi = 60.0f;
	return 0;
}

int SDL_GetNumDisplayModes(int displayIndex)
{
	return displayIndex == 0 ? 1 : -1;
}

int SDL_GetDisplayMode(int displayIndex, int modeIndex, SDL_DisplayMode *mode)
{
	if (displayIndex != 0 || modeIndex != 0 || !mode)
		return -1;
	mode->format = SDL_PIXELFORMAT_RGB888;
	mode->w = g_video_w;
	mode->h = g_video_h;
	mode->refresh_rate = 60;
	mode->driverdata = nullptr;
	return 0;
}

int SDL_GetDesktopDisplayMode(int displayIndex, SDL_DisplayMode *mode)
{
	return SDL_GetDisplayMode(displayIndex, 0, mode);
}

int SDL_GetCurrentDisplayMode(int displayIndex, SDL_DisplayMode *mode)
{
	return SDL_GetDisplayMode(displayIndex, 0, mode);
}

SDL_DisplayMode *SDL_GetClosestDisplayMode(int displayIndex, const SDL_DisplayMode *mode, SDL_DisplayMode *closest)
{
	if (displayIndex != 0 || !mode || !closest)
		return nullptr;
	*closest = *mode;
	closest->format = SDL_PIXELFORMAT_RGB888;
	closest->refresh_rate = 60;
	closest->driverdata = nullptr;
	return closest;
}

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags)
{
	g_window_storage.w = (w > 0) ? w : g_video_w;
	g_window_storage.h = (h > 0) ? h : g_video_h;
	// The EGL surface is always the full physical display.
	g_window_storage.w = g_video_w;
	g_window_storage.h = g_video_h;
	g_pixel_w = g_video_w;
	g_pixel_h = g_video_h;
	g_window_storage.x = ((Uint32) x & 0xFFFF0000u) == (SDL_WINDOWPOS_CENTERED_MASK) ? 0 : x;
	g_window_storage.y = ((Uint32) y & 0xFFFF0000u) == (SDL_WINDOWPOS_CENTERED_MASK) ? 0 : y;
	g_window_storage.flags = flags | SDL_WINDOW_SHOWN | SDL_WINDOW_OPENGL;
	g_window_storage.grab = false;
	snprintf(g_window_storage.title, sizeof(g_window_storage.title), "%s", title ? title : "");
	g_window = &g_window_storage;
	g_mouse_x = g_window->w / 2;
	g_mouse_y = g_window->h / 2;
	return g_window;
}

void SDL_DestroyWindow(SDL_Window *window)
{
	if (window == g_window)
	{
		g_context = nullptr;
		g_window = nullptr;
	}
}

void SDL_SetWindowTitle(SDL_Window *window, const char *title)
{
	if (window)
		snprintf(window->title, sizeof(window->title), "%s", title ? title : "");
}

void SDL_SetWindowIcon(SDL_Window * /*window*/, SDL_Surface * /*icon*/) {}
void SDL_SetWindowPosition(SDL_Window *window, int x, int y)
{
	if (window) { window->x = x; window->y = y; }
}

void SDL_GetWindowPosition(SDL_Window *window, int *x, int *y)
{
	if (x) *x = window ? window->x : 0;
	if (y) *y = window ? window->y : 0;
}

void SDL_SetWindowSize(SDL_Window *window, int w, int h)
{
	if (window) { window->w = w; window->h = h; }
}

void SDL_GetWindowSize(SDL_Window *window, int *w, int *h)
{
	if (w) *w = window ? window->w : g_video_w;
	if (h) *h = window ? window->h : g_video_h;
}

void SDL_GetWindowMinimumSize(SDL_Window * /*window*/, int *w, int *h)
{
	if (w) *w = 1;
	if (h) *h = 1;
}

void SDL_SetWindowMinimumSize(SDL_Window * /*window*/, int /*w*/, int /*h*/) {}
void SDL_RaiseWindow(SDL_Window * /*window*/) {}
void SDL_MinimizeWindow(SDL_Window * /*window*/) {}
void SDL_MaximizeWindow(SDL_Window * /*window*/) {}
void SDL_RestoreWindow(SDL_Window * /*window*/) {}
void SDL_SetWindowBordered(SDL_Window * /*window*/, SDL_bool /*bordered*/) {}
void SDL_SetWindowAlwaysOnTop(SDL_Window * /*window*/, SDL_bool /*on_top*/) {}

Uint32 SDL_GetWindowFlags(SDL_Window *window)
{
	return window ? window->flags : 0;
}

int SDL_GetWindowDisplayIndex(SDL_Window * /*window*/) { return 0; }

int SDL_SetWindowDisplayMode(SDL_Window * /*window*/, const SDL_DisplayMode * /*mode*/) { return 0; }

int SDL_SetWindowFullscreen(SDL_Window *window, Uint32 flags)
{
	if (!window)
		return -1;
	if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP))
		window->flags |= SDL_WINDOW_FULLSCREEN;
	else
		window->flags &= ~(SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP);
	return 0;
}

void SDL_SetWindowGrab(SDL_Window *window, SDL_bool grabbed)
{
	if (window) window->grab = (grabbed == SDL_TRUE);
}

SDL_bool SDL_GetWindowGrab(SDL_Window *window)
{
	return (window && window->grab) ? SDL_TRUE : SDL_FALSE;
}

SDL_Window *SDL_GetKeyboardFocus(void) { return g_window; }
SDL_Window *SDL_GetMouseFocus(void) { return g_window; }

int SDL_ShowCursor(int toggle)
{
	int old = g_mouse_visible ? SDL_ENABLE : SDL_DISABLE;
	if (toggle == SDL_ENABLE || toggle == SDL_DISABLE)
		g_mouse_visible = (toggle == SDL_ENABLE);
	return old;
}

SDL_Cursor *SDL_GetDefaultCursor(void) { return &g_default_cursor; }

SDL_Cursor *SDL_CreateSystemCursor(SDL_SystemCursor /*id*/)
{
	SDL_Cursor *c = (SDL_Cursor *) malloc(sizeof(SDL_Cursor));
	if (c) c->id = 1;
	return c;
}

SDL_Cursor *SDL_CreateCursor(const Uint8 * /*data*/, const Uint8 * /*mask*/, int /*w*/, int /*h*/, int /*hot_x*/, int /*hot_y*/)
{
	return SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
}

SDL_Cursor *SDL_CreateColorCursor(SDL_Surface * /*surface*/, int /*hot_x*/, int /*hot_y*/)
{
	return SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
}

void SDL_SetCursor(SDL_Cursor * /*cursor*/) {}
SDL_Cursor *SDL_GetCursor(void) { return &g_default_cursor; }
void SDL_FreeCursor(SDL_Cursor *cursor)
{
	if (cursor && cursor != &g_default_cursor)
		free(cursor);
}
void SDL_DestroyCursor(SDL_Cursor *cursor) { SDL_FreeCursor(cursor); }

SDL_bool SDL_IsScreenSaverEnabled(void) { return SDL_TRUE; }
void SDL_EnableScreenSaver(void) {}
void SDL_DisableScreenSaver(void) {}
SDL_bool SDL_IsTextInputActive(void) { return SDL_FALSE; }
void SDL_StartTextInput(void) {}
void SDL_StopTextInput(void) {}
void SDL_SetTextInputRect(const SDL_Rect * /*rect*/) {}
SDL_bool SDL_HasScreenKeyboardSupport(void) { return SDL_FALSE; }

// --- GL context ---
int SDL_GL_SetAttribute(SDL_GLattr attr, int value)
{
	g_gl_attr_set(attr, value);
	return 0;
}

int SDL_GL_GetAttribute(SDL_GLattr attr, int *value)
{
	if (!value)
		return -1;
	*value = g_gl_attr_get(attr, 0);
	return 0;
}

SDL_GLContext SDL_GL_CreateContext(SDL_Window *window)
{
	if (!window)
		return nullptr;
	g_context = (SDL_GLContext) window;
	g_gl_initialized = true;
	return g_context;
}

void SDL_GL_DeleteContext(SDL_GLContext context)
{
	if (g_context == context)
		g_context = nullptr;
}

int SDL_GL_MakeCurrent(SDL_Window *window, SDL_GLContext context)
{
	if (window && context)
	{
		g_window = window;
		g_context = context;
	}
	return 0;
}

SDL_Window *SDL_GL_GetCurrentWindow(void)
{
	return g_context ? g_window : nullptr;
}

SDL_GLContext SDL_GL_GetCurrentContext(void) { return g_context; }

void SDL_GL_SwapWindow(SDL_Window * /*window*/)
{
	if (g_swap_hook)
		g_swap_hook();
}

int SDL_GL_SetSwapInterval(int interval)
{
	g_swap_interval = interval;
	return 0;
}

int SDL_GL_GetSwapInterval(void) { return g_swap_interval; }

void *SDL_GL_GetProcAddress(const char *proc)
{
	if (!proc)
		return nullptr;
	for (size_t i = 0; i < sizeof(g_gles_procs) / sizeof(g_gles_procs[0]); i++)
	{
		if (strcmp(g_gles_procs[i].name, proc) == 0)
			return g_gles_procs[i].ptr;
	}
	return (void *) eglGetProcAddress(proc);
}

void SDL_GL_GetDrawableSize(SDL_Window * /*window*/, int *w, int *h)
{
	if (w) *w = g_pixel_w;
	if (h) *h = g_pixel_h;
}

void SDL_GL_ResetAttributes(void)
{
	g_gl_attr_count = 0;
}

// --- surfaces ---
SDL_Surface *SDL_CreateRGBSurfaceFrom(void *pixels, int width, int height, int depth, int pitch,
                                      Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask)
{
	SDL_Surface *s = (SDL_Surface *) calloc(1, sizeof(SDL_Surface));
	if (!s)
		return nullptr;
	s->flags = 0;
	s->format = nullptr;
	s->w = width;
	s->h = height;
	s->pitch = pitch;
	s->pixels = pixels;
	s->userdata = nullptr;
	s->locked = 0;
	s->list_blitmap = nullptr;
	s->clip_rect.x = 0;
	s->clip_rect.y = 0;
	s->clip_rect.w = width;
	s->clip_rect.h = height;
	s->map = nullptr;
	s->refcount = 1;
	(void) depth; (void) Rmask; (void) Gmask; (void) Bmask; (void) Amask;
	return s;
}

void SDL_FreeSurface(SDL_Surface *surface)
{
	if (surface)
		free(surface);
}

// --- events ---
void SDL_PumpEvents(void) {}

int SDL_PollEvent(SDL_Event *event)
{
	if (queue_pop(event))
		return 1;
	if (g_quit)
	{
		g_quit = false;
		if (event)
		{
			memset(event, 0, sizeof(*event));
			event->type = SDL_QUIT;
		}
		return 1;
	}
	return 0;
}

int SDL_WaitEvent(SDL_Event *event)
{
	while (true)
	{
		if (SDL_PollEvent(event))
			return 1;
		SDL_Delay(10);
	}
}

int SDL_WaitEventTimeout(SDL_Event *event, int timeout)
{
	Uint32 start = SDL_GetTicks();
	while (true)
	{
		if (SDL_PollEvent(event))
			return 1;
		if ((int) (SDL_GetTicks() - start) >= timeout)
			return 0;
		SDL_Delay(5);
	}
}

int SDL_PeepEvents(SDL_Event *events, int numevents, SDL_eventaction action, Uint32 minType, Uint32 maxType)
{
	SDL_Event tmp[QUEUE_MAX];
	int n = 0;
	SDL_Event ev;
	while (queue_pop(&ev))
	{
		if (ev.type >= minType && ev.type <= maxType)
			tmp[n++] = ev;
		else
			queue_push(ev);
	}
	if (action == SDL_ADDEVENT)
	{
		int added = 0;
		for (int i = 0; i < numevents && events; i++)
		{
			queue_push(events[i]);
			added++;
		}
		return added;
	}
	int count = 0;
	for (int i = 0; i < n && count < numevents; i++)
	{
		if (action == SDL_GETEVENT)
		{
			if (events)
				events[count] = tmp[i];
			count++;
		}
		else // SDL_PEEKEVENT
		{
			queue_push(tmp[i]);
		}
	}
	return count;
}

int SDL_PushEvent(SDL_Event *event)
{
	if (!event)
		return -1;
	queue_push(*event);
	return 0;
}

void SDL_FlushEvent(Uint32 type) { queue_flush(type); }
void SDL_FlushEvents(Uint32 minType, Uint32 maxType)
{
	SDL_Event tmp[QUEUE_MAX];
	int n = 0;
	SDL_Event ev;
	while (queue_pop(&ev))
		if (!(ev.type >= minType && ev.type <= maxType))
			tmp[n++] = ev;
	g_queue_head = 0;
	g_queue_count = 0;
	for (int i = 0; i < n; i++)
		queue_push(tmp[i]);
}

Uint8 SDL_EventState(Uint32 /*type*/, int /*state*/) { return SDL_ENABLE; }
Uint32 SDL_RegisterEvents(int /*numevents*/) { return (Uint32) -1; }

void SDL_AddEventWatch(SDL_EventFilter filter, void *userdata)
{
	if (g_watcher_count < (int) (sizeof(g_watchers) / sizeof(g_watchers[0])))
	{
		g_watchers[g_watcher_count] = filter;
		g_watcher_data[g_watcher_count] = userdata;
		g_watcher_count++;
	}
}

void SDL_DelEventWatch(SDL_EventFilter filter, void *userdata)
{
	for (int i = 0; i < g_watcher_count; i++)
	{
		if (g_watchers[i] == filter && g_watcher_data[i] == userdata)
		{
			for (int j = i; j + 1 < g_watcher_count; j++)
			{
				g_watchers[j] = g_watchers[j + 1];
				g_watcher_data[j] = g_watcher_data[j + 1];
			}
			g_watcher_count--;
			return;
		}
	}
}

void SDL_SetEventFilter(SDL_EventFilter filter, void *userdata)
{
	g_watcher_count = 0;
	if (filter)
		SDL_AddEventWatch(filter, userdata);
}

SDL_bool SDL_GetEventFilter(SDL_EventFilter *filter, void **userdata)
{
	if (g_watcher_count > 0)
	{
		if (filter) *filter = g_watchers[0];
		if (userdata) *userdata = g_watcher_data[0];
		return SDL_TRUE;
	}
	return SDL_FALSE;
}

SDL_bool SDL_GetWindowWMInfo(SDL_Window * /*window*/, SDL_SysWMinfo * /*info*/)
{
	return SDL_FALSE;
}

// --- mouse ---
Uint32 SDL_GetMouseState(int *x, int *y)
{
	if (x) *x = g_mouse_x;
	if (y) *y = g_mouse_y;
	return g_mouse_buttons;
}

Uint32 SDL_GetGlobalMouseState(int *x, int *y)
{
	return SDL_GetMouseState(x, y);
}

Uint32 SDL_GetRelativeMouseState(int *x, int *y)
{
	if (x) *x = 0;
	if (y) *y = 0;
	return g_mouse_buttons;
}

void SDL_WarpMouseInWindow(SDL_Window * /*window*/, int x, int y)
{
	g_mouse_x = x;
	g_mouse_y = y;
}

int SDL_WarpMouseGlobal(int x, int y)
{
	g_mouse_x = x;
	g_mouse_y = y;
	return 0;
}

int SDL_SetRelativeMouseMode(SDL_bool enabled)
{
	g_relative_mode = (enabled == SDL_TRUE);
	return 0;
}

SDL_bool SDL_GetRelativeMouseMode(void)
{
	return g_relative_mode ? SDL_TRUE : SDL_FALSE;
}

int SDL_CaptureMouse(SDL_bool /*enabled*/) { return 0; }

// --- keyboard ---
const Uint8 *SDL_GetKeyboardState(int *numkeys)
{
	if (numkeys)
		*numkeys = SDL_NUM_SCANCODES;
	return g_key_state;
}

SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode scancode)
{
	if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z)
		return SDLK_a + (scancode - SDL_SCANCODE_A);
	if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9)
		return SDLK_1 + (scancode - SDL_SCANCODE_1);
	return (SDL_Keycode) scancode;
}

SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode key)
{
	if (key >= SDLK_a && key <= SDLK_z)
		return (SDL_Scancode) (SDL_SCANCODE_A + (key - SDLK_a));
	if (key >= SDLK_1 && key <= SDLK_9)
		return (SDL_Scancode) (SDL_SCANCODE_1 + (key - SDLK_1));
	return SDL_SCANCODE_UNKNOWN;
}

SDL_Keymod SDL_GetModState(void) { return KMOD_NONE; }
void SDL_SetModState(SDL_Keymod /*modstate*/) {}
const char *SDL_GetScancodeName(SDL_Scancode /*scancode*/) { return ""; }
const char *SDL_GetKeyName(SDL_Keycode /*key*/) { return ""; }

// --- clipboard, power, cpu ---
static char g_clipboard[4096] = "";

int SDL_SetClipboardText(const char *text)
{
	if (!text)
		text = "";
	snprintf(g_clipboard, sizeof(g_clipboard), "%s", text);
	return 0;
}

char *SDL_GetClipboardText(void)
{
	size_t len = strlen(g_clipboard);
	char *s = (char *) malloc(len + 1);
	if (s)
		memcpy(s, g_clipboard, len + 1);
	return s;
}

SDL_bool SDL_HasClipboardText(void)
{
	return g_clipboard[0] != '\0' ? SDL_TRUE : SDL_FALSE;
}

SDL_PowerState SDL_GetPowerInfo(int *seconds, int *percent)
{
	if (seconds) *seconds = -1;
	if (percent) *percent = -1;
	return SDL_POWERSTATE_UNKNOWN;
}

int SDL_GetCPUCount(void) { return 1; }
int SDL_GetCPUCacheLineSize(void) { return 32; }

// --- message boxes ---
int SDL_ShowSimpleMessageBox(Uint32 /*flags*/, const char *title, const char *message, SDL_Window * /*window*/)
{
	fprintf(stderr, "SDL MessageBox [%s]: %s\n", title ? title : "", message ? message : "");
	return 0;
}

int SDL_ShowMessageBox(const SDL_MessageBoxData *messageboxdata, int *buttonid)
{
	if (messageboxdata)
		fprintf(stderr, "SDL MessageBox [%s]: %s\n", messageboxdata->title ? messageboxdata->title : "", messageboxdata->message ? messageboxdata->message : "");
	if (buttonid)
		*buttonid = 0;
	return 0;
}

// --- loadso ---
void *SDL_LoadObject(const char * /*sofile*/) { return nullptr; }
void *SDL_LoadFunction(void * /*handle*/, const char * /*name*/) { return nullptr; }
void SDL_UnloadObject(void * /*handle*/) {}

// --- threads, mutexes, condition variables (Symbian libpthread) ---
SDL_mutex *SDL_CreateMutex(void)
{
	SDL_mutex *m = (SDL_mutex *) calloc(1, sizeof(SDL_mutex));
	if (!m)
		return nullptr;
	if (pthread_mutex_init(&m->mutex, nullptr) != 0)
	{
		free(m);
		return nullptr;
	}
	return m;
}

void SDL_DestroyMutex(SDL_mutex *mutex)
{
	if (!mutex)
		return;
	pthread_mutex_destroy(&mutex->mutex);
	free(mutex);
}

int SDL_LockMutex(SDL_mutex *mutex)
{
	return (mutex && pthread_mutex_lock(&mutex->mutex) == 0) ? 0 : -1;
}

int SDL_TryLockMutex(SDL_mutex *mutex)
{
	return (mutex && pthread_mutex_trylock(&mutex->mutex) == 0) ? 0 : -1;
}

int SDL_UnlockMutex(SDL_mutex *mutex)
{
	return (mutex && pthread_mutex_unlock(&mutex->mutex) == 0) ? 0 : -1;
}

SDL_cond *SDL_CreateCond(void)
{
	SDL_cond *c = (SDL_cond *) calloc(1, sizeof(SDL_cond));
	if (!c)
		return nullptr;
	if (pthread_cond_init(&c->cond, nullptr) != 0)
	{
		free(c);
		return nullptr;
	}
	return c;
}

void SDL_DestroyCond(SDL_cond *cond)
{
	if (!cond)
		return;
	pthread_cond_destroy(&cond->cond);
	free(cond);
}

int SDL_CondSignal(SDL_cond *cond)
{
	return (cond && pthread_cond_signal(&cond->cond) == 0) ? 0 : -1;
}

int SDL_CondBroadcast(SDL_cond *cond)
{
	return (cond && pthread_cond_broadcast(&cond->cond) == 0) ? 0 : -1;
}

int SDL_CondWait(SDL_cond *cond, SDL_mutex *mutex)
{
	if (!cond || !mutex)
		return -1;
	return pthread_cond_wait(&cond->cond, &mutex->mutex) == 0 ? 0 : -1;
}

int SDL_CondWaitTimeout(SDL_cond *cond, SDL_mutex *mutex, Uint32 ms)
{
	if (!cond || !mutex)
		return -1;
	struct timeval tv;
	gettimeofday(&tv, nullptr);
	Uint32 secadd = ms / 1000;
	Uint32 nsec = (Uint32) tv.tv_usec * 1000 + (ms % 1000) * 1000000;
	struct timespec ts;
	ts.tv_sec = (time_t) tv.tv_sec + (time_t) secadd + (time_t) (nsec / 1000000000u);
	ts.tv_nsec = (long) (nsec % 1000000000u);
	int err = pthread_cond_timedwait(&cond->cond, &mutex->mutex, &ts);
	return err == 0 ? 0 : SDL_MUTEX_TIMEDOUT;
}

static void *sdl_pthread_entry(void *arg)
{
	SDL_Thread *t = (SDL_Thread *) arg;
	t->retval = t->fn(t->data);
	return nullptr;
}

SDL_Thread *SDL_CreateThreadWithStackSize(SDL_ThreadFunction fn, const char * /*name*/, const size_t stacksize, void *data)
{
	if (!fn)
		return nullptr;
	SDL_Thread *t = (SDL_Thread *) calloc(1, sizeof(SDL_Thread));
	if (!t)
		return nullptr;
	t->fn = fn;
	t->data = data;
	t->retval = 0;

	pthread_attr_t attr;
	if (pthread_attr_init(&attr) != 0)
	{
		free(t);
		return nullptr;
	}
	size_t stack = stacksize > 0 ? stacksize : 0x40000; // 256 KiB default
	int sres = pthread_attr_setstacksize(&attr, stack);
	if (sres != 0)
	{
		fprintf(stderr, "[SDL] pthread_attr_setstacksize(%u) failed: %d\n", (unsigned) stack, sres);
		fflush(stderr);
	}
	int rc = pthread_create(&t->thread, &attr, sdl_pthread_entry, t);
	pthread_attr_destroy(&attr);
	if (rc != 0)
	{
		set_error("pthread_create failed: %d", rc);
		fprintf(stderr, "[SDL] pthread_create failed: %d\n", rc);
		fflush(stderr);
		free(t);
		return nullptr;
	}
	return t;
}

SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data)
{
	return SDL_CreateThreadWithStackSize(fn, name, 0x40000, data);
}

void SDL_WaitThread(SDL_Thread *thread, int *status)
{
	if (!thread)
		return;
	pthread_join(thread->thread, nullptr);
	if (status)
		*status = thread->retval;
	free(thread);
}

void SDL_DetachThread(SDL_Thread *thread)
{
	if (!thread)
		return;
	pthread_detach(thread->thread);
	// Keep the small wrapper allocated: the thread may still be reading
	// fn/data from it.
}

SDL_threadID SDL_GetThreadID(SDL_Thread *thread)
{
	if (!thread)
		return 0;
	return (SDL_threadID) (uintptr_t) thread->thread;
}

SDL_TLSID SDL_TLSCreate(void) { return 1; }
void *SDL_TLSGet(SDL_TLSID /*id*/) { return nullptr; }
int SDL_TLSSet(SDL_TLSID /*id*/, const void * /*value*/, void (* /*destructor*/)(void *)) { return 0; }

// --- joystick / gamecontroller / haptic: no devices on C6-01 ---
int SDL_NumJoysticks(void) { return 0; }
int SDL_JoystickEventState(int /*state*/) { return 1; }
SDL_Joystick *SDL_JoystickOpen(int /*device_index*/) { return nullptr; }
void SDL_JoystickClose(SDL_Joystick * /*joystick*/) {}
SDL_bool SDL_JoystickGetAttached(SDL_Joystick * /*joystick*/) { return SDL_FALSE; }
int SDL_JoystickNumAxes(SDL_Joystick * /*joystick*/) { return 0; }
int SDL_JoystickNumButtons(SDL_Joystick * /*joystick*/) { return 0; }
int SDL_JoystickNumHats(SDL_Joystick * /*joystick*/) { return 0; }
Sint16 SDL_JoystickGetAxis(SDL_Joystick * /*joystick*/, int /*axis*/) { return 0; }
Uint8 SDL_JoystickGetButton(SDL_Joystick * /*joystick*/, int /*button*/) { return 0; }
Uint8 SDL_JoystickGetHat(SDL_Joystick * /*joystick*/, int /*hat*/) { return SDL_HAT_CENTERED; }
const char *SDL_JoystickName(SDL_Joystick * /*joystick*/) { return "No Joystick"; }
SDL_JoystickGUID SDL_JoystickGetGUID(SDL_Joystick * /*joystick*/) { SDL_JoystickGUID g = {}; return g; }
SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int /*device_index*/) { SDL_JoystickGUID g = {}; return g; }
SDL_JoystickGUID SDL_JoystickGetGUIDFromString(const char * /*pchGUID*/) { SDL_JoystickGUID g = {}; return g; }
void SDL_JoystickGetGUIDString(SDL_JoystickGUID /*guid*/, char *pszGUID, int cbGUID)
{
	if (pszGUID && cbGUID > 0)
	{
		int n = cbGUID - 1;
		for (int i = 0; i < n; i++)
			pszGUID[i] = '0';
		pszGUID[n] = '\0';
	}
}
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick * /*joystick*/) { return -1; }
Uint16 SDL_JoystickGetVendor(SDL_Joystick * /*joystick*/) { return 0; }
Uint16 SDL_JoystickGetProduct(SDL_Joystick * /*joystick*/) { return 0; }
Uint16 SDL_JoystickGetProductVersion(SDL_Joystick * /*joystick*/) { return 0; }
SDL_bool SDL_JoystickHasRumble(SDL_Joystick * /*joystick*/) { return SDL_FALSE; }
int SDL_JoystickRumble(SDL_Joystick * /*joystick*/, Uint16 /*low*/, Uint16 /*high*/, Uint32 /*duration*/) { return -1; }

SDL_bool SDL_IsGameController(int /*joystick_index*/) { return SDL_FALSE; }
SDL_GameController *SDL_GameControllerOpen(int /*joystick_index*/) { return nullptr; }
void SDL_GameControllerClose(SDL_GameController * /*gamecontroller*/) {}
const char *SDL_GameControllerName(SDL_GameController * /*gamecontroller*/) { return nullptr; }
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController * /*gamecontroller*/) { return nullptr; }
Sint16 SDL_GameControllerGetAxis(SDL_GameController * /*gamecontroller*/, SDL_GameControllerAxis /*axis*/) { return 0; }
Uint8 SDL_GameControllerGetButton(SDL_GameController * /*gamecontroller*/, SDL_GameControllerButton /*button*/) { return 0; }
SDL_GameControllerButtonBind SDL_GameControllerGetBindForAxis(SDL_GameController * /*gamecontroller*/, SDL_GameControllerAxis /*axis*/)
{
	SDL_GameControllerButtonBind b = {};
	b.bindType = SDL_CONTROLLER_BINDTYPE_NONE;
	return b;
}
SDL_GameControllerButtonBind SDL_GameControllerGetBindForButton(SDL_GameController * /*gamecontroller*/, SDL_GameControllerButton /*button*/)
{
	SDL_GameControllerButtonBind b = {};
	b.bindType = SDL_CONTROLLER_BINDTYPE_NONE;
	return b;
}
int SDL_GameControllerEventState(int /*state*/) { return 1; }
int SDL_GameControllerAddMapping(const char * /*mappingString*/) { return 0; }
int SDL_GameControllerAddMappingsFromRW(SDL_RWops * /*rw*/, int /*freerw*/) { return 0; }
char *SDL_GameControllerMapping(SDL_GameController * /*gamecontroller*/) { return nullptr; }
char *SDL_GameControllerMappingForGUID(SDL_JoystickGUID /*guid*/) { return nullptr; }
const char *SDL_GameControllerGetStringForAxis(SDL_GameControllerAxis /*axis*/) { return nullptr; }
const char *SDL_GameControllerGetStringForButton(SDL_GameControllerButton /*button*/) { return nullptr; }

SDL_Haptic *SDL_HapticOpenFromJoystick(SDL_Joystick * /*joystick*/) { return nullptr; }
void SDL_HapticClose(SDL_Haptic * /*haptic*/) {}
int SDL_HapticIndex(SDL_Haptic * /*haptic*/) { return -1; }
unsigned int SDL_HapticQuery(SDL_Haptic * /*haptic*/) { return 0; }
int SDL_HapticNumAxes(SDL_Haptic * /*haptic*/) { return 0; }
int SDL_HapticNewEffect(SDL_Haptic * /*haptic*/, SDL_HapticEffect * /*effect*/) { return -1; }
int SDL_HapticUpdateEffect(SDL_Haptic * /*haptic*/, int /*effect*/, SDL_HapticEffect * /*data*/) { return -1; }
int SDL_HapticRunEffect(SDL_Haptic * /*haptic*/, int /*effect*/, Uint32 /*iterations*/) { return -1; }
int SDL_HapticStopEffect(SDL_Haptic * /*haptic*/, int /*effect*/) { return -1; }
void SDL_HapticDestroyEffect(SDL_Haptic * /*haptic*/, int /*effect*/) {}
int SDL_HapticGetEffectStatus(SDL_Haptic * /*haptic*/, int /*effect*/) { return 0; }

} // extern "C"
