/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SYSTEM_STATUS_VIEW_H
#define SYSTEM_STATUS_VIEW_H


#include <GraphicsDefs.h>
#include <String.h>
#include <View.h>


class BBitmap;
class BNetworkInterface;

class TSystemStatusView : public BView {
public:
							TSystemStatusView();
	virtual					~TSystemStatusView();

	virtual	void			AttachedToWindow();
	virtual	void			DetachedFromWindow();
	virtual	void			Draw(BRect updateRect);
	virtual	void			Pulse();
	virtual	void			MouseDown(BPoint where);
	virtual	void			MessageReceived(BMessage* message);

			float			PreferredHeight() const;

private:
			void			_UpdateMemory();
			void			_UpdateNetwork();
			void			_UpdateNetworkStatus();
			void			_UpdateCPU();
			void			_ShowNetworkMenu(BPoint screenWhere);
			void			_ShowInterfaceInfo(const char* name);
	static	int32			_DetermineInterfaceStatus(
								const BNetworkInterface& interface);
			void			_DrawBar(BRect rect, float percent, rgb_color color);
			void			_DrawVerticalBar(BRect rect, float percent,
								rgb_color color);
			void			_DrawNetworkStatusSymbol(BRect rect);
			void			_DrawChip(BRect rect);
			void			_LoadBrandLogo();
			void			_DrawSectionLabel(const char* text, float left,
								float baseline);

	static	rgb_color		_ColorForPercent(float percent);

			float			fMemoryPercent;

			uint64			fLastBytesReceived;
			uint64			fLastBytesSent;
			bigtime_t		fLastNetworkTime;

			double			fMaxReceiveRate;
			double			fMaxSendRate;

			float			fReceivePercent;
			float			fSendPercent;
			int32			fNetworkStatus;

			uint32			fPulseCount;

			uint32			fCPUCount;
			bigtime_t*		fPreviousActiveTime;
			bigtime_t		fLastCPUTime;
			float*			fCPUPercent;

			BString			fCPUVendor;
			BString			fCPUModel;
			BString			fCPUSpeedText;
			BBitmap*		fBrandLogo;

			BRect			fChipRect;
			BRect			fMemoryRect;
			BRect			fNetworkRect;
};


#endif	// SYSTEM_STATUS_VIEW_H
