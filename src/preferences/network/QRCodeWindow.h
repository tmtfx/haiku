/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef QR_CODE_WINDOW_H
#define QR_CODE_WINDOW_H

#include <Bitmap.h>
#include <View.h>
#include <Window.h>


class QRCodeView : public BView {
public:
								QRCodeView(const char* text);
	virtual						~QRCodeView();

	virtual void				Draw(BRect updateRect);

private:
			BBitmap*			fBitmap;
			int					fSize;
};


class QRCodeWindow : public BWindow {
public:
								QRCodeWindow(const char* ssid, const char* password,
									const char* authType = "WPA");
};


#endif // QR_CODE_WINDOW_H
