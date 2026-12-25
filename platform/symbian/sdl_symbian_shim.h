#pragma once

// Internal glue between the Symbian container and the minimal SDL2 shim.
extern "C"
{
	// Must be called after the EGL surface is ready, before LÖVE starts.
	void SYMBIAN_SDL_SetVideoSize(int width, int height);

	// Swap buffering callback (container calls eglSwapBuffers).
	void SYMBIAN_SDL_SetSwapHook(void (*hook)(void));

	// Pointer/touch input. kind: 0 = down, 1 = move/drag, 2 = up.
	void SYMBIAN_SDL_PushPointer(int kind, int x, int y);
}
