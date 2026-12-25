// Symbian-specific system integration for LÖVE (vibration via HWRMVibra).

#include <e32base.h>
#include <hwrmvibra.h>
#include <stdio.h>

static CHWRMVibra *g_vibra = nullptr;

extern "C" void love_symbian_vibrate(double seconds)
{
	if (seconds <= 0.0)
		return;

	int ms = (int) (seconds * 1000.0 + 0.5);
	if (ms <= 0)
		return;
	if (ms > 30000)
		ms = 30000;

	if (g_vibra == nullptr)
	{
		TRAPD(err, g_vibra = CHWRMVibra::NewL());
		if (err != KErrNone || g_vibra == nullptr)
		{
			fprintf(stderr, "[LOVE system] vibra init error=%d\n", (int) err);
			fflush(stderr);
			g_vibra = nullptr;
			return;
		}
	}

	TRAPD(err2, g_vibra->StartVibraL(ms));
	if (err2 != KErrNone)
	{
		fprintf(stderr, "[LOVE system] vibrate error=%d\n", (int) err2);
		fflush(stderr);
	}
}
