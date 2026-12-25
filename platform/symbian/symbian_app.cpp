#include "symbian_app.h"
#include "symbian_document.h"

#include <eikstart.h>
#include <apparc.h>

CApaDocument *CLoveApp::CreateDocumentL()
{
	return CLoveDocument::NewL(*this);
}

TUid CLoveApp::AppDllUid() const
{
	return { 0xA0060D08 };
}

CApaApplication *NewApplication()
{
	return new CLoveApp;
}

TInt E32Main()
{
	return EikStart::RunApplication(NewApplication);
}
