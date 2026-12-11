/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SYSTEM_STATUS_VIEW_H
#define SYSTEM_STATUS_VIEW_H


#include <GraphicsDefs.h>
#include <View.h>


class TSystemStatusView : public BView {
public:
							TSystemStatusView();
	virtual					~TSystemStatusView();

	virtual	void			AttachedToWindow();
	virtual	void			Draw(BRect updateRect);
	virtual	void			Pulse();

			float			PreferredHeight() const;

private:
			void			_UpdateMemory();
			void			_UpdateNetwork();
			void			_DrawBar(BRect rect, float percent, rgb_color color);

	static	rgb_color		_ColorForPercent(float percent);

			float			fMemoryPercent;

			uint64			fLastBytesReceived;
			uint64			fLastBytesSent;
			bigtime_t		fLastNetworkTime;

			double			fMaxReceiveRate;
			double			fMaxSendRate;

			float			fReceivePercent;
			float			fSendPercent;
};


#endif	// SYSTEM_STATUS_VIEW_H
