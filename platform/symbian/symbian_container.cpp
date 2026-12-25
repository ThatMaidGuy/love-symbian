#include "symbian_container.h"
#include "symbian_appui.h"
#include "sdl_symbian_shim.h"

#include <coemain.h>
#include <coecntrl.h>
#include <e32event.h>
#include <w32std.h>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

extern "C"
{
	int love_symbian_init(void);
	void love_symbian_step(void);
	int love_symbian_is_finished(void);
	void love_symbian_shutdown(void);
}

CLoveContainer *CLoveContainer::iInstance = nullptr;

CLoveContainer::CLoveContainer()
	: iWsEventReceiver(nullptr)
	, iAppUi(nullptr)
	, iEglDisplay(EGL_NO_DISPLAY)
	, iEglSurface(EGL_NO_SURFACE)
	, iEglContext(EGL_NO_CONTEXT)
	, iWinSize(640, 360)
	, iMainPeriodic(nullptr)
	, iPeriodic(nullptr)
	, iTouchDown(false)
	, iLastPosition(0, 0)
	, iInputEventId(0)
	, iStepCount(0)
{
}

void CLoveContainer::ConstructL(const TRect &aRect, CAknAppUi *aAppUi)
{
	iInstance = this;
	iAppUi = aAppUi;

	CreateWindowL();
	SetExtentToWholeScreen();
	ActivateL();

	mkdir("/Private/a0060d08", 0777);
	freopen("/Private/a0060d08/stdout.txt", "w+", stdout);
	freopen("/Private/a0060d08/stderr.txt", "w+", stderr);
	setbuf(stdout, nullptr);
	setbuf(stderr, nullptr);

	mkdir("/data", 0777);
	mkdir("/data/Others", 0777);
	mkdir("/data/Others/Love", 0777);
	mkdir("/data/Others/Love/save", 0777);
	chdir("/data/Others/Love");

	fprintf(stderr, "=== LÖVE 11.4 for Symbian^3 (love.exe, UID 0xa0060d08) ===\n");
	fprintf(stderr, "Directories ready, cwd changed to /data/Others/Love\n");
	fflush(stderr);

	// EGL window/context (same plain-window setup that works for the Godot port).
	iEglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (iEglDisplay == EGL_NO_DISPLAY)
	{
		fprintf(stderr, "eglGetDisplay failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 1);
	}

	if (eglInitialize(iEglDisplay, nullptr, nullptr) == EGL_FALSE)
	{
		fprintf(stderr, "eglInitialize failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 2);
	}

	iWinSize = Window().Size();
	fprintf(stderr, "Window size: %dx%d\n", iWinSize.iWidth, iWinSize.iHeight);
	TDisplayMode displayMode = Window().DisplayMode();
	TInt bufferSize = TDisplayModeUtils::NumDisplayModeBitsPerPixel(displayMode);

	EGLConfig config = 0;
	EGLint numOfConfigs = 0;
	const EGLint attribList[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_BUFFER_SIZE, bufferSize,
		EGL_DEPTH_SIZE, 16,
		EGL_NONE
	};

	if (eglChooseConfig(iEglDisplay, attribList, &config, 1, &numOfConfigs) == EGL_FALSE)
	{
		fprintf(stderr, "eglChooseConfig failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 3);
	}
	if (numOfConfigs == 0)
	{
		fprintf(stderr, "eglChooseConfig returned 0 configs\n");
		User::Panic(_L("LOVE"), 4);
	}

	iEglSurface = eglCreateWindowSurface(iEglDisplay, config, &Window(), nullptr);
	if (iEglSurface == EGL_NO_SURFACE)
	{
		fprintf(stderr, "eglCreateWindowSurface failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 5);
	}

	{
		EGLint cfgRed = 0, cfgGreen = 0, cfgBlue = 0, cfgAlpha = 0, cfgDepth = 0, cfgStencil = 0, surfW = 0, surfH = 0;
		eglGetConfigAttrib(iEglDisplay, config, EGL_RED_SIZE, &cfgRed);
		eglGetConfigAttrib(iEglDisplay, config, EGL_GREEN_SIZE, &cfgGreen);
		eglGetConfigAttrib(iEglDisplay, config, EGL_BLUE_SIZE, &cfgBlue);
		eglGetConfigAttrib(iEglDisplay, config, EGL_ALPHA_SIZE, &cfgAlpha);
		eglGetConfigAttrib(iEglDisplay, config, EGL_DEPTH_SIZE, &cfgDepth);
		eglGetConfigAttrib(iEglDisplay, config, EGL_STENCIL_SIZE, &cfgStencil);
		eglQuerySurface(iEglDisplay, iEglSurface, EGL_WIDTH, &surfW);
		eglQuerySurface(iEglDisplay, iEglSurface, EGL_HEIGHT, &surfH);
		fprintf(stderr, "EGL config: rgba=%d/%d/%d/%d depth=%d stencil=%d surface=%dx%d\n",
		        cfgRed, cfgGreen, cfgBlue, cfgAlpha, cfgDepth, cfgStencil, surfW, surfH);
	}

	const EGLint contextAttrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	iEglContext = eglCreateContext(iEglDisplay, config, EGL_NO_CONTEXT, contextAttrs);
	if (iEglContext == EGL_NO_CONTEXT)
	{
		fprintf(stderr, "eglCreateContext failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 6);
	}

	if (eglMakeCurrent(iEglDisplay, iEglSurface, iEglSurface, iEglContext) == EGL_FALSE)
	{
		fprintf(stderr, "eglMakeCurrent failed: 0x%x\n", (unsigned) eglGetError());
		User::Panic(_L("LOVE"), 7);
	}

	fprintf(stderr, "GL_VENDOR=%s\n", (const char *) glGetString(GL_VENDOR));
	fprintf(stderr, "GL_RENDERER=%s\n", (const char *) glGetString(GL_RENDERER));
	fprintf(stderr, "GL_VERSION=%s\n", (const char *) glGetString(GL_VERSION));
	{
		const char *exts = (const char *) glGetString(GL_EXTENSIONS);
		fprintf(stderr, "GL_EXTENSIONS=%s\n", exts ? exts : "(null)");
	}
	fprintf(stderr, "GL init error=0x%x\n", (unsigned) glGetError());
	fflush(stderr);

	// Wire the SDL shim to this EGL surface.
	SYMBIAN_SDL_SetVideoSize(iWinSize.iWidth, iWinSize.iHeight);
	SYMBIAN_SDL_SetSwapHook(&CLoveContainer::SwapHook);

	// Boot LÖVE (runs boot/init/load and the first frame synchronously).
	love_symbian_init();
	fprintf(stderr, "love_symbian_init returned, finished=%d\n", love_symbian_is_finished());
	fflush(stderr);

	// Step the Lua coroutine once per timer tick (16 ms target).
	iMainPeriodic = CPeriodic::NewL(CActive::EPriorityLow);
	iMainPeriodic->Start(16000, 16000, TCallBack(CLoveContainer::StepTimerCallBack, this));

	iPeriodic = CPeriodic::NewL(CActive::EPriorityIdle);
	iPeriodic->Start(10000000, 10000000, TCallBack(CLoveContainer::ResetInactivityTimeCallBack, this));

	Window().PointerFilter(EPointerFilterDrag, 0);
	iWsEventReceiver = CWsEventReceiver::NewL(*this, &CCoeEnv::Static()->WsSession());
	fprintf(stderr, "Container initialized, periodic engine timer started\n");
	fflush(stderr);
}

void CLoveContainer::SwapHook()
{
	if (iInstance)
		iInstance->SwapBuffers();
}

TInt CLoveContainer::StepTimerCallBack(TAny *aInstance)
{
	CLoveContainer *self = static_cast<CLoveContainer *>(aInstance);
	self->StepEngine();
	return 0;
}

TInt CLoveContainer::ResetInactivityTimeCallBack(TAny * /*aInstance*/)
{
	User::ResetInactivityTime();
	return 0;
}

void CLoveContainer::StepEngine()
{
	if (love_symbian_is_finished())
	{
		if (iMainPeriodic)
		{
			iMainPeriodic->Cancel();
			fprintf(stderr, "[LOVE] engine finished after %d steps; timer stopped\n", iStepCount);
			fflush(stderr);
		}
		return;
	}

	love_symbian_step();
	iStepCount++;

	if (iStepCount <= 5 || (iStepCount % 120) == 0)
	{
		fprintf(stderr, "[LOVE] step %d finished=%d\n", iStepCount, love_symbian_is_finished());
		fflush(stderr);
	}

	if (love_symbian_is_finished() && iMainPeriodic)
	{
		iMainPeriodic->Cancel();
		fprintf(stderr, "[LOVE] engine finished at step %d; timer stopped\n", iStepCount);
		fflush(stderr);
	}
}

void CLoveContainer::SwapBuffers()
{
	EGLBoolean ok = eglSwapBuffers(iEglDisplay, iEglSurface);
	static int swapLogCount = 0;
	if (swapLogCount < 3)
	{
		swapLogCount++;
		fprintf(stderr, "eglSwapBuffers #%d ok=%d err=0x%x\n", swapLogCount, (int) ok, (unsigned) eglGetError());
		fflush(stderr);
	}
	else if (!ok)
	{
		static int swapErrCount = 0;
		if (swapErrCount < 3)
		{
			swapErrCount++;
			fprintf(stderr, "eglSwapBuffers failed: 0x%x\n", (unsigned) eglGetError());
			fflush(stderr);
		}
	}
}

bool CLoveContainer::HandleWsEvent(TWsEvent &aEvent)
{
	switch (aEvent.Type())
	{
	case EEventPointer:
	{
		const TPointerEvent *pe = aEvent.Pointer();
		if (!pe)
			return true;

		TInt px = pe->iPosition.iX;
		TInt py = pe->iPosition.iY;

		static int pointerLogCount = 0;
		if (pointerLogCount < 12 && pe->iType != TPointerEvent::EMove && pe->iType != TPointerEvent::EDrag)
		{
			pointerLogCount++;
			fprintf(stderr, "Pointer event type=%d x=%d y=%d\n", (int) pe->iType, px, py);
			fflush(stderr);
		}

		switch (pe->iType)
		{
		case TPointerEvent::EButton1Down:
			iTouchDown = true;
			SYMBIAN_SDL_PushPointer(0, px, py);
			break;
		case TPointerEvent::EButton1Up:
			iTouchDown = false;
			SYMBIAN_SDL_PushPointer(2, px, py);
			break;
		case TPointerEvent::EDrag:
		case TPointerEvent::EMove:
			if (iTouchDown)
				SYMBIAN_SDL_PushPointer(1, px, py);
			break;
		default:
			break;
		}

		iLastPosition = pe->iPosition;
		return true;
	}
	case EEventKeyDown:
	case EEventKeyUp:
		// Consume volume keys in the old Godot port; let the app UI handle
		// softkeys/back so the user can exit.
		return false;
	default:
		break;
	}
	return false;
}

void CLoveContainer::Draw(const TRect & /*aRect*/) const
{
}

void CLoveContainer::SizeChanged()
{
}

void CLoveContainer::HandleResourceChange(TInt aType)
{
	switch (aType)
	{
	case KEikDynamicLayoutVariantSwitch:
		SetExtentToWholeScreen();
		iWinSize = Window().Size();
		fprintf(stderr, "HandleResourceChange: new window size %dx%d\n", iWinSize.iWidth, iWinSize.iHeight);
		fflush(stderr);
		break;
	default:
		break;
	}
}

TInt CLoveContainer::CountComponentControls() const
{
	return 0;
}

CCoeControl *CLoveContainer::ComponentControl(TInt /*aIndex*/) const
{
	return nullptr;
}

CLoveContainer::~CLoveContainer()
{
	if (iMainPeriodic)
	{
		iMainPeriodic->Cancel();
		delete iMainPeriodic;
		iMainPeriodic = nullptr;
	}
	if (iPeriodic)
	{
		iPeriodic->Cancel();
		delete iPeriodic;
		iPeriodic = nullptr;
	}

	delete iWsEventReceiver;
	iWsEventReceiver = nullptr;

	love_symbian_shutdown();

	eglMakeCurrent(iEglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroySurface(iEglDisplay, iEglSurface);
	eglDestroyContext(iEglDisplay, iEglContext);
	eglTerminate(iEglDisplay);
	eglReleaseThread();
	iInstance = nullptr;
}

// ---------------------------------------------------------------------------
// CWsEventReceiver
// ---------------------------------------------------------------------------

CWsEventReceiver::CWsEventReceiver()
	: CActive(CActive::EPriorityHigh)
	, iWsSession(nullptr)
	, iParent(nullptr)
{
}

CWsEventReceiver::~CWsEventReceiver()
{
	Cancel();
}

CWsEventReceiver *CWsEventReceiver::NewL(CLoveContainer &aParent, RWsSession *aWsSession)
{
	CWsEventReceiver *self = new (ELeave) CWsEventReceiver;
	CleanupStack::PushL(self);
	self->ConstructL(aParent, aWsSession);
	CleanupStack::Pop(self);
	return self;
}

void CWsEventReceiver::ConstructL(CLoveContainer &aParent, RWsSession *aWsSession)
{
	iParent = &aParent;
	iWsSession = aWsSession;
	iWsSession->EventReady(&iStatus);
	CActiveScheduler::Add(this);
	SetActive();
}

void CWsEventReceiver::RunL()
{
	TWsEvent wsEvent;
	iWsSession->GetEvent(wsEvent);

	if (!iParent->HandleWsEvent(wsEvent))
	{
		static_cast<CLoveAppUi *>(iParent->iAppUi)->HandleEventL(wsEvent);
	}

	iWsSession->EventReady(&iStatus);
	SetActive();
}

void CWsEventReceiver::DoCancel()
{
	iWsSession->EventReadyCancel();
}
