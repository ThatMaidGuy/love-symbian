#pragma once

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <aknappui.h>
#include <coecntrl.h>
#include <e32base.h>
#include <e32cmn.h>
#include <e32std.h>
#include <w32std.h>

struct CLoveContainer;
struct CLoveAppUi;
struct CWsEventReceiver;

struct CLoveContainer : public CCoeControl
{
	friend struct CLoveAppUi;
	friend struct CWsEventReceiver;

	CLoveContainer();
	~CLoveContainer() override;

	void ConstructL(const TRect &aRect, CAknAppUi *aAppUi);

	bool HandleWsEvent(TWsEvent &aEvent);

	void SwapBuffers();

	TSize GetWindowSize() const { return iWinSize; }

private:
	static CLoveContainer *iInstance;

	static TInt StepTimerCallBack(TAny *aInstance);
	static TInt ResetInactivityTimeCallBack(TAny *aInstance);
	static void SwapHook();

	void StepEngine();

	// CCoeControl
	void SizeChanged() override;
	void HandleResourceChange(TInt aType) override;
	TInt CountComponentControls() const override;
	CCoeControl *ComponentControl(TInt aIndex) const override;
	void Draw(const TRect &aRect) const override;

private:
	CWsEventReceiver *iWsEventReceiver;
	CAknAppUi *iAppUi;

	EGLDisplay iEglDisplay;
	EGLSurface iEglSurface;
	EGLContext iEglContext;
	TSize iWinSize;

	CPeriodic *iMainPeriodic;
	CPeriodic *iPeriodic;

	bool iTouchDown;
	TPoint iLastPosition;
	unsigned int iInputEventId;
	int iStepCount;
};

struct CWsEventReceiver : public CActive
{
	static CWsEventReceiver *NewL(CLoveContainer &aParent, RWsSession *aWsSession);
	~CWsEventReceiver() override;

	void RunL() override;
	void DoCancel() override;

private:
	CWsEventReceiver();

	void ConstructL(CLoveContainer &aParent, RWsSession *aWsSession);

	RWsSession *iWsSession;
	CLoveContainer *iParent;
};
