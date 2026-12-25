#pragma once

#include <aknapp.h>
#include <apparc.h>

struct CLoveApp : public CAknApplication
{
private:
	CApaDocument *CreateDocumentL() override;

	TUid AppDllUid() const override;
};

LOCAL_C CApaApplication *NewApplication();

GLDEF_C TInt E32Main();
