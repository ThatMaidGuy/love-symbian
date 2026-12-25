#pragma once

#include <akndoc.h>
#include <eikapp.h>
#include <eikdoc.h>

struct CLoveDocument : public CAknDocument
{
	static CLoveDocument *NewL(CEikApplication &aApp);

	~CLoveDocument() override;

protected:
	void ConstructL();

private:
	explicit CLoveDocument(CEikApplication &aApp);

	CEikAppUi *CreateAppUiL() override;
};
