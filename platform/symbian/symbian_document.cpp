#include "symbian_document.h"
#include "symbian_appui.h"

#include <e32base.h>
#include <e32const.h>
#include <eikapp.h>
#include <eikdoc.h>

CLoveDocument::CLoveDocument(CEikApplication &aApp)
	: CAknDocument(aApp)
{
}

CLoveDocument::~CLoveDocument()
{
}

void CLoveDocument::ConstructL()
{
}

CLoveDocument *CLoveDocument::NewL(CEikApplication &aApp)
{
	CLoveDocument *self = new (ELeave) CLoveDocument(aApp);
	CleanupStack::PushL(self);
	self->ConstructL();
	CleanupStack::Pop(self);
	return self;
}

CEikAppUi *CLoveDocument::CreateAppUiL()
{
	return new (ELeave) CLoveAppUi;
}
