/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SystemStatusView.h"

#include <Catalog.h>
#include <Font.h>
#include <InterfaceDefs.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <OS.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SystemStatusView"


static const float kSideMargin = 4.0f;
static const float kTopMargin = 3.0f;
static const float kBottomMargin = 3.0f;
static const float kRowGap = 2.0f;
static const float kSectionGap = 5.0f;
static const float kNetworkRowGap = 1.0f;
static const float kBarHeight = 5.0f;
static const float kTagGap = 4.0f;

// Memory bar colors: steady blue up to 75% load, then a smooth ramp through
// purple and into red as usage approaches 100%, mirroring the color logic
// used for the memory indicator in ProcessController.
static const rgb_color kMemoryBlue = {51, 132, 226, 255};
static const rgb_color kMemoryPurple = {160, 60, 200, 255};
static const rgb_color kMemoryRed = {216, 32, 32, 255};

// Network bar colors, reused from ActivityMonitor's NetworkUsageDataSource.
static const rgb_color kSendColor = {200, 220, 0, 255};
static const rgb_color kReceiveColor = {200, 150, 0, 255};


static rgb_color
blend_color(rgb_color from, rgb_color to, float fraction)
{
	rgb_color result;
	result.red = (uint8)(from.red + (to.red - from.red) * fraction);
	result.green = (uint8)(from.green + (to.green - from.green) * fraction);
	result.blue = (uint8)(from.blue + (to.blue - from.blue) * fraction);
	result.alpha = 255;
	return result;
}


TSystemStatusView::TSystemStatusView()
	:
	BView(BRect(0, 0, 1, 1), "SystemStatusView",
		B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP,
		B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
	fMemoryPercent(0.0f),
	fLastBytesReceived(0),
	fLastBytesSent(0),
	fLastNetworkTime(0),
	fMaxReceiveRate(0.0),
	fMaxSendRate(0.0),
	fReceivePercent(0.0f),
	fSendPercent(0.0f)
{
	SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	SetFont(be_plain_font);

	// Prime the counters so the first real Pulse() has a baseline to diff
	// against instead of reporting a bogus spike.
	_UpdateMemory();
	_UpdateNetwork();
}


TSystemStatusView::~TSystemStatusView()
{
}


void
TSystemStatusView::AttachedToWindow()
{
	BView::AttachedToWindow();

	SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	SetLowUIColor(B_MENU_BACKGROUND_COLOR);
	SetFont(be_plain_font);
}


float
TSystemStatusView::PreferredHeight() const
{
	font_height fontHeight;
	be_plain_font->GetHeight(&fontHeight);
	float labelHeight = ceilf(fontHeight.ascent + fontHeight.descent);

	float height = kTopMargin;
	height += labelHeight + kRowGap;	// "Memory" label
	height += kBarHeight + kSectionGap;	// memory bar
	height += labelHeight + kRowGap;	// "Network" label
	height += labelHeight + kNetworkRowGap;	// TX row
	height += labelHeight;	// RX row
	height += kBottomMargin;

	return ceilf(height);
}


void
TSystemStatusView::Draw(BRect updateRect)
{
	BRect bounds(Bounds());

	SetHighColor(ui_color(B_MENU_BACKGROUND_COLOR));
	FillRect(bounds);

	SetFont(be_plain_font);
	SetDrawingMode(B_OP_OVER);
	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));

	font_height fontHeight;
	be_plain_font->GetHeight(&fontHeight);
	float labelHeight = ceilf(fontHeight.ascent + fontHeight.descent);
	float baseline = ceilf(fontHeight.ascent);

	float left = bounds.left + kSideMargin;
	float right = bounds.right - kSideMargin;
	float top = bounds.top + kTopMargin;

	DrawString(B_TRANSLATE("Memory"), BPoint(left, top + baseline));
	top += labelHeight + kRowGap;

	_DrawBar(BRect(left, top, right, top + kBarHeight), fMemoryPercent,
		_ColorForPercent(fMemoryPercent));
	top += kBarHeight + kSectionGap;

	DrawString(B_TRANSLATE("Network"), BPoint(left, top + baseline));
	top += labelHeight + kRowGap;

	float tagWidth = ceilf(StringWidth("RX"));
	float barLeft = left + tagWidth + kTagGap;

	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
	DrawString(B_TRANSLATE_COMMENT("TX", "Short label for Sending"),
		BPoint(left, top + baseline));
	_DrawBar(BRect(barLeft, top + (labelHeight - kBarHeight) / 2.0f, right,
		top + (labelHeight - kBarHeight) / 2.0f + kBarHeight),
		fSendPercent, kSendColor);
	top += labelHeight + kNetworkRowGap;

	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
	DrawString(B_TRANSLATE_COMMENT("RX", "Short label for Receiving"),
		BPoint(left, top + baseline));
	_DrawBar(BRect(barLeft, top + (labelHeight - kBarHeight) / 2.0f, right,
		top + (labelHeight - kBarHeight) / 2.0f + kBarHeight),
		fReceivePercent, kReceiveColor);
}


void
TSystemStatusView::Pulse()
{
	_UpdateMemory();
	_UpdateNetwork();
	Invalidate();
}


void
TSystemStatusView::_UpdateMemory()
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		return;

	// Same base figures used by ProcessController's memory indicator:
	// used_pages/max_pages from system_info.
	uint64 used = (uint64)info.used_pages * B_PAGE_SIZE;
	uint64 max = (uint64)info.max_pages * B_PAGE_SIZE;

	fMemoryPercent = max > 0 ? (float)((double)used / (double)max) : 0.0f;
}


void
TSystemStatusView::_UpdateNetwork()
{
	// Same approach as ActivityMonitor's SystemInfo::_RetrieveNetwork() /
	// NetworkUsageDataSource: sum the byte counters of every interface, then
	// derive a rate from the delta since the last sample.
	uint64 bytesReceived = 0;
	uint64 bytesSent = 0;

	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		ifreq_stats stats;
		if (interface.GetStats(stats) == B_OK) {
			bytesReceived += stats.receive.bytes;
			bytesSent += stats.send.bytes;
		}
	}

	bigtime_t now = system_time();
	bigtime_t elapsed = now - fLastNetworkTime;

	if (fLastNetworkTime > 0 && elapsed > 0) {
		double receiveRate = (double)(int64)(bytesReceived - fLastBytesReceived)
			/ elapsed * 1000000.0;
		double sendRate = (double)(int64)(bytesSent - fLastBytesSent)
			/ elapsed * 1000000.0;

		if (receiveRate < 0.0)
			receiveRate = 0.0;
		if (sendRate < 0.0)
			sendRate = 0.0;

		// Adaptive scale: the highest rate ever seen becomes the 100% mark,
		// exactly like Scale::Update() in ActivityMonitor's ActivityView.
		if (receiveRate > fMaxReceiveRate)
			fMaxReceiveRate = receiveRate;
		if (sendRate > fMaxSendRate)
			fMaxSendRate = sendRate;

		fReceivePercent = fMaxReceiveRate > 0.0
			? (float)(receiveRate / fMaxReceiveRate) : 0.0f;
		fSendPercent = fMaxSendRate > 0.0
			? (float)(sendRate / fMaxSendRate) : 0.0f;
	}

	fLastBytesReceived = bytesReceived;
	fLastBytesSent = bytesSent;
	fLastNetworkTime = now;
}


void
TSystemStatusView::_DrawBar(BRect rect, float percent, rgb_color color)
{
	if (percent < 0.0f)
		percent = 0.0f;
	if (percent > 1.0f)
		percent = 1.0f;

	SetHighColor(tint_color(ViewColor(), B_DARKEN_2_TINT));
	StrokeRect(rect);

	BRect fillRect(rect);
	fillRect.InsetBy(1, 1);
	fillRect.right = fillRect.left + fillRect.Width() * percent;

	if (fillRect.right >= fillRect.left) {
		SetHighColor(color);
		FillRect(fillRect);
	}
}


/*static*/ rgb_color
TSystemStatusView::_ColorForPercent(float percent)
{
	const float kPurpleStart = 0.75f;
	const float kRedStart = 0.875f;

	if (percent <= kPurpleStart)
		return kMemoryBlue;

	if (percent <= kRedStart) {
		float fraction = (percent - kPurpleStart) / (kRedStart - kPurpleStart);
		return blend_color(kMemoryBlue, kMemoryPurple, fraction);
	}

	float fraction = (percent - kRedStart) / (1.0f - kRedStart);
	if (fraction > 1.0f)
		fraction = 1.0f;
	return blend_color(kMemoryPurple, kMemoryRed, fraction);
}
