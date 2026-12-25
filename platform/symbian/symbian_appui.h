#pragma once

#include <aknappui.h>
#include <coedef.h>
#include <w32std.h>

struct CLoveContainer;

struct CLoveAppUi : public CAknAppUi
{
	friend struct CLoveContainer;

	~CLoveAppUi() override;

	void ConstructL() override;

	void HandleEventL(TWsEvent &aWsEvent);

	TKeyResponse HandleKeyEventL(const TKeyEvent &aKeyEvent, TEventCode aType) override;

private:
	void HandleCommandL(TInt aCommand) override;

	CLoveContainer *iAppContainer;
};
