/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */


#include "QRCodeWindow.h"

#include <string.h>

#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <String.h>
#include <StringView.h>

#include "qrcodegen.hpp" // Libreria MIT di Project Nayuki


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "QRCodeWindow"


// Esegue l'escape dei caratteri speciali richiesti dal formato "WIFI:" QR
// (vedi https://en.wikipedia.org/wiki/QR_code#Joining_a_Wi%E2%80%91Fi_network):
// backslash, punto e virgola, virgola e due punti vanno precedute da '\'.
static BString
EscapeWifiQrField(const char* text)
{
	BString escaped;
	for (const char* p = text; *p != '\0'; p++) {
		switch (*p) {
			case '\\':
			case ';':
			case ',':
			case ':':
			case '"':
				escaped.Append('\\', 1);
				// fall through
			default:
				escaped.Append(*p, 1);
				break;
		}
	}
	return escaped;
}


QRCodeView::QRCodeView(const char* text)
	:
	BView("qr_view", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
{
	SetExplicitMinSize(BSize(200, 200));
	SetExplicitPreferredSize(BSize(256, 256));

	// Genera il QR code
	using qrcodegen::QrCode;
	QrCode qr = QrCode::encodeText(text, QrCode::Ecc::MEDIUM);
	fSize = qr.getSize();

	// Creiamo un bitmap in scala di grigi o 32-bit
	fBitmap = new BBitmap(BRect(0, 0, fSize - 1, fSize - 1), B_GRAY8);
	uint8* bits = (uint8*)fBitmap->Bits();
	int32 bpr = fBitmap->BytesPerRow();

	for (int y = 0; y < fSize; y++) {
		for (int x = 0; x < fSize; x++) {
			bits[y * bpr + x] = qr.getModule(x, y) ? 0x00 : 0xFF;
		}
	}
}


QRCodeView::~QRCodeView()
{
	delete fBitmap;
}


void
QRCodeView::Draw(BRect updateRect)
{
	SetHighColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	FillRect(Bounds());

	if (fBitmap == NULL)
		return;

	// Mantiene l'aspetto quadrato e aggiunge un po' di margine (quiet zone)
	BRect rect = Bounds();
	rect.InsetBy(12, 12);
	float size = std::min(rect.Width(), rect.Height());
	rect.right = rect.left + size;
	rect.bottom = rect.top + size;

	// Disegna con interpolazione disattivata per mantenere i pixel nitidi
	SetDrawingMode(B_OP_COPY);
	DrawBitmap(fBitmap, fBitmap->Bounds(), rect, 0);
}


QRCodeWindow::QRCodeWindow(const char* ssid, const char* password, const char* authType)
	:
	BWindow(BRect(0, 0, 320, 380), B_TRANSLATE("Share Wi-Fi network"),
		B_TITLED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
		B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS)
{
	// Formato standard Wi-Fi QR code, con escaping di SSID e password
	BString escapedSsid = EscapeWifiQrField(ssid);
	BString qrText;
	bool isOpenNetwork = strcmp(authType, "nopass") == 0;
	if (isOpenNetwork) {
		qrText.SetToFormat("WIFI:S:%s;T:nopass;;", escapedSsid.String());
	} else {
		BString escapedPassword = EscapeWifiQrField(password);
		qrText.SetToFormat("WIFI:S:%s;T:%s;P:%s;;", escapedSsid.String(),
			authType, escapedPassword.String());
	}

	QRCodeView* qrView = new QRCodeView(qrText.String());

	BStringView* passLabel = NULL;
	if (isOpenNetwork) {
		passLabel = new BStringView("pass_label",
			B_TRANSLATE("Open network (no password)"));
	} else {
		BString passwordText;
		passwordText.SetToFormat(B_TRANSLATE("Password: %s"), password);
		passLabel = new BStringView("pass_label", passwordText.String());
	}
	passLabel->SetAlignment(B_ALIGN_CENTER);

	BButton* closeButton = new BButton("close", B_TRANSLATE("Close"), new BMessage(B_QUIT_REQUESTED));

	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.SetInsets(B_USE_DEFAULT_SPACING)
		.Add(qrView)
		.Add(passLabel)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(closeButton)
		.End();

	CenterOnScreen();
}
