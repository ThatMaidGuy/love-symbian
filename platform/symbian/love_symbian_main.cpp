// LÖVE 11.4 incremental entry point for the Symbian UI thread.
//
// boot.lua runs inside a Lua coroutine and yields once per frame after
// love.run's step function has executed.  We resume that coroutine from
// CLoveContainer's CPeriodic callback instead of blocking in main().

#include "common/runtime.h"
#include "modules/love/love.h"

extern "C"
{
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
}

#include <stdio.h>
#include <string.h>

extern "C" void love_symbian_step(void);

namespace
{
	lua_State *g_mainL = nullptr;
	lua_State *g_thread = nullptr;
	bool g_finished = true;
	bool g_initialized = false;

	int preload(lua_State *L, lua_CFunction f, const char *name)
	{
		lua_getglobal(L, "package");
		lua_getfield(L, -1, "preload");
		lua_pushcfunction(L, f);
		lua_setfield(L, -2, name);
		lua_pop(L, 2);
		return 0;
	}

	void finish_with_result(lua_State *thread)
	{
		if (lua_isstring(thread, -1))
			fprintf(stderr, "[LOVE] finished: %s\n", lua_tostring(thread, -1));
		else if (lua_isnumber(thread, -1))
			fprintf(stderr, "[LOVE] finished, retval=%d\n", (int) lua_tonumber(thread, -1));
		else
			fprintf(stderr, "[LOVE] finished\n");
		fflush(stderr);
		g_finished = true;
	}
}

extern "C" int love_symbian_init(void)
{
	if (g_initialized)
		return 0;

	fprintf(stderr, "[LOVE] creating Lua 5.1 state\n");
	fflush(stderr);

	g_mainL = luaL_newstate();
	if (!g_mainL)
	{
		fprintf(stderr, "[LOVE] luaL_newstate failed\n");
		return -1;
	}

	luaL_openlibs(g_mainL);

	preload(g_mainL, luaopen_love, "love");

	// Replicate the standalone launcher's arg table.
	lua_newtable(g_mainL);
	int idx = -2;
	lua_pushstring(g_mainL, "/sys/bin/love.exe");
	lua_rawseti(g_mainL, -2, idx++); // -2
	lua_pushstring(g_mainL, "embedded boot.lua");
	lua_rawseti(g_mainL, -2, idx++); // -1
	lua_pushstring(g_mainL, "/sys/bin/love.exe");
	lua_rawseti(g_mainL, -2, 0);
	lua_pushstring(g_mainL, "/data/Others/Love");
	lua_rawseti(g_mainL, -2, 1);
	lua_setglobal(g_mainL, "arg");

	// require "love"
	fprintf(stderr, "[LOVE] requiring module 'love'\n");
	fflush(stderr);
	lua_getglobal(g_mainL, "require");
	lua_pushstring(g_mainL, "love");
	if (lua_pcall(g_mainL, 1, 1, 0) != 0)
	{
		fprintf(stderr, "[LOVE] require('love') failed: %s\n", lua_tostring(g_mainL, -1));
		return -1;
	}
	lua_pushboolean(g_mainL, 1);
	lua_setfield(g_mainL, -2, "_exe");
	lua_pop(g_mainL, 1);

	// require "love.boot" -> returns the boot coroutine body function
	fprintf(stderr, "[LOVE] requiring module 'love.boot'\n");
	fflush(stderr);
	lua_getglobal(g_mainL, "require");
	lua_pushstring(g_mainL, "love.boot");
	if (lua_pcall(g_mainL, 1, 1, 0) != 0)
	{
		fprintf(stderr, "[LOVE] require('love.boot') failed: %s\n", lua_tostring(g_mainL, -1));
		return -1;
	}

	// Turn boot function into a coroutine.  lua_newthread leaves the thread
	// object on the main stack and we keep it there for the VM's lifetime.
	g_thread = lua_newthread(g_mainL);
	lua_pushvalue(g_mainL, -2); // copy boot function
	lua_xmove(g_mainL, g_thread, 1);

	g_initialized = true;
	g_finished = false;

	// First resume performs love.boot + love.init + love.load + first frame.
	fprintf(stderr, "[LOVE] booting (first resume)\n");
	fflush(stderr);
	love_symbian_step();
	fprintf(stderr, "[LOVE] boot resume done, finished=%d\n", (int) g_finished);
	fflush(stderr);

	return 0;
}

extern "C" void love_symbian_step(void)
{
	if (!g_initialized || !g_thread || g_finished)
		return;

	int status = lua_resume(g_thread, 0);
	if (status == LUA_YIELD)
	{
		// On Lua 5.1, after a yield the coroutine stack holds the yielded
		// values (boot.lua yields with none).
		int nres = lua_gettop(g_thread);
		if (nres > 0)
			lua_pop(g_thread, nres);
		return;
	}

	if (status == 0)
	{
		finish_with_result(g_thread);
	}
	else
	{
		const char *err = lua_tostring(g_thread, -1);
		fprintf(stderr, "[LOVE] Lua error: %s\n", err ? err : "(non-string error)");
		fflush(stderr);
		g_finished = true;
	}
}

extern "C" int love_symbian_is_finished(void)
{
	return g_finished ? 1 : 0;
}

extern "C" void love_symbian_shutdown(void)
{
	// The Symbian process is exiting; avoid tear-down ordering issues with
	// LÖVE's global modules.  Just flush our logs.
	fflush(stdout);
	fflush(stderr);
}
