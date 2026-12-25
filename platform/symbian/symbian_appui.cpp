#include "symbian_appui.h"
#include "symbian_container.h"

#include <e32const.h>

CLoveAppUi::~CLoveAppUi()
{
	if (iAppContainer)
	{
		RemoveFromStack(iAppContainer);
		delete iAppContainer;
		iAppContainer = nullptr;
	}
}

void CLoveAppUi::ConstructL()
{
	BaseConstructL();
	SetOrientationL(EAppUiOrientationLandscape);

	iAppContainer = new (ELeave) CLoveContainer;
	iAppContainer->SetMopParent(this);
	iAppContainer->ConstructL(ClientRect(), this);
	AddToStackL(iAppContainer);
}

void CLoveAppUi::HandleEventL(TWsEvent &aWsEvent)
{
	HandleWsEventL(aWsEvent, iAppContainer);
}

void CLoveAppUi::HandleCommandL(TInt aCommand)
{
	switch (aCommand)
	{
	case EAknSoftkeyBack:
	case EEikCmdExit:
		Exit();
		break;
	default:
		break;
	}
}

TKeyResponse CLoveAppUi::HandleKeyEventL(const TKeyEvent & /*aKeyEvent*/, TEventCode /*aType*/)
{
	return EKeyWasConsumed;
}
