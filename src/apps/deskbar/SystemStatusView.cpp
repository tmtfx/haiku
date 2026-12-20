/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SystemStatusView.h"

#include <stdio.h>

#include <algorithm>

#include <net/if.h>

#include <Alert.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <Font.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <MenuItem.h>
#include <Message.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <TextView.h>
#include <Window.h>

#include <cpu_type.h>

#include "Pictures"
	// vendor logo bitmap data, shared with src/apps/pulse

#include "ProcessMenu.h"
	// reuses ProcessController's menu classes for a click on the chip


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
static const float kColumnGap = 2.0f;
static const float kChipMargin = 3.0f;

// Memory bar color: steady blue up to 75% load, then a smooth ramp through
// purple and into red as usage approaches 100%.
static const rgb_color kMemoryBlue = {51, 132, 226, 255};
static const rgb_color kMemoryPurple = {160, 60, 200, 255};
static const rgb_color kMemoryRed = {216, 32, 32, 255};

// Per-core CPU bars get a single, fixed color - unlike Memory, load level
// doesn't change their color. Close to the Memory blue, just with a touch
// more red mixed in, rather than a full purple/magenta.
static const rgb_color kProcessorColor = {100, 140, 230, 255};

// Network bar colors, reused from ActivityMonitor's NetworkUsageDataSource.
static const rgb_color kSendColor = {200, 220, 0, 255};
static const rgb_color kReceiveColor = {200, 150, 0, 255};

// Clicking the Network section pops up a menu listing the connected network
// interfaces, same list NetworkStatus shows (minus its wireless-network,
// preferences and quit entries). Picking one shows the same IP/broadcast/
// netmask info NetworkStatus's own menu item shows.
static const uint32 kMsgShowNetworkInfo = 'shni';

// Mirrors networkstatus's kStatus* enum/order (NetworkStatusView.h), kept as
// a local copy since that app's headers aren't shared with Deskbar.
enum {
	kIfaceStatusUnknown = 0,
	kIfaceStatusNoLink,
	kIfaceStatusLinkNoConfig,
	kIfaceStatusConnecting,
	kIfaceStatusReady,

	kIfaceStatusCount
};

static const char* kIfaceStatusDescriptions[] = {
	B_TRANSLATE("Unknown"),
	B_TRANSLATE("No link"),
	B_TRANSLATE("No stateful configuration"),
	B_TRANSLATE("Configuring"),
	B_TRANSLATE("Connected")
};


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
	fSendPercent(0.0f),
	fNetworkStatus(kIfaceStatusUnknown),
	fPulseCount(0),
	fLastCPUTime(0),
	fBrandLogo(NULL)
{
	SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	SetFont(be_plain_font);

	system_info info;
	fCPUCount = get_system_info(&info) == B_OK && info.cpu_count > 0
		? info.cpu_count : 1;
	fPreviousActiveTime = new bigtime_t[fCPUCount];
	fCPUPercent = new float[fCPUCount];
	for (uint32 i = 0; i < fCPUCount; i++) {
		fPreviousActiveTime[i] = 0;
		fCPUPercent[i] = 0.0f;
	}

	// The vendor doesn't change at runtime, so this only needs to happen once
	// (same lookup as Pulse's NormalPulseView::DetermineVendorAndProcessor()).
	char vendorBuffer[64];
	char modelBuffer[64];
	get_cpu_type(vendorBuffer, sizeof(vendorBuffer), modelBuffer,
		sizeof(modelBuffer));
	fCPUVendor = vendorBuffer;
	fCPUModel = modelBuffer;
	_LoadBrandLogo();

	InitProcessMenuGlobals();

	// Prime the counters so the first real Pulse() has a baseline to diff
	// against instead of reporting a bogus spike.
	_UpdateMemory();
	_UpdateNetwork();
	_UpdateNetworkStatus();
	_UpdateCPU();
}


TSystemStatusView::~TSystemStatusView()
{
	delete[] fPreviousActiveTime;
	delete[] fCPUPercent;
	delete fBrandLogo;
}


void
TSystemStatusView::_LoadBrandLogo()
{
	// Same vendor -> logo lookup as Pulse's
	// NormalPulseView::DetermineVendorAndProcessor().
	const unsigned char* logo = NULL;
	size_t logoSize = 0;

	uint32 topologyNodeCount = 0;
	cpu_topology_node_info* topology = NULL;
	get_cpu_topology_info(NULL, &topologyNodeCount);
	if (topologyNodeCount != 0)
		topology = new cpu_topology_node_info[topologyNodeCount];
	get_cpu_topology_info(topology, &topologyNodeCount);

	for (uint32 i = 0; i < topologyNodeCount; i++) {
		if (logo == NULL && topology[i].type == B_TOPOLOGY_ROOT) {
			switch (topology[i].data.root.platform) {
				case B_CPU_RISC_V:
					logo = kRiscVLogo;
					logoSize = sizeof(kRiscVLogo);
					break;

				default:
					break;
			}
		}

		if (topology[i].type == B_TOPOLOGY_PACKAGE) {
			switch (topology[i].data.package.vendor) {
				case B_CPU_VENDOR_AMD:
					logo = kAmdLogo;
					logoSize = sizeof(kAmdLogo);
					break;

				case B_CPU_VENDOR_CYRIX:
					logo = kCyrixLogo;
					logoSize = sizeof(kCyrixLogo);
					break;

				case B_CPU_VENDOR_INTEL:
					logo = kIntelLogo;
					logoSize = sizeof(kIntelLogo);
					break;

				case B_CPU_VENDOR_MOTOROLA:
					logo = kPowerPCLogo;
					logoSize = sizeof(kPowerPCLogo);
					break;

				case B_CPU_VENDOR_VIA:
					logo = kViaLogo;
					logoSize = sizeof(kViaLogo);
					break;

				default:
					break;
			}

			break;
		}
	}

	delete[] topology;

	if (logo != NULL) {
		fBrandLogo = new BBitmap(BRect(0, 0, 47, 47), B_RGBA32);
		if (BIconUtils::GetVectorIcon(logo, logoSize, fBrandLogo) != B_OK) {
			delete fBrandLogo;
			fBrandLogo = NULL;
		}
	}
}


void
TSystemStatusView::AttachedToWindow()
{
	BView::AttachedToWindow();

	SetViewUIColor(B_MENU_BACKGROUND_COLOR);
	SetLowUIColor(B_MENU_BACKGROUND_COLOR);
	SetFont(be_plain_font);
}


void
TSystemStatusView::DetachedFromWindow()
{
	WaitForProcessMenuThread();

	BView::DetachedFromWindow();
}


void
TSystemStatusView::MouseDown(BPoint where)
{
	if (fMemoryRect.Contains(where)) {
		BPoint screenWhere(where);
		ConvertToScreen(&screenWhere);

		BRect clickToOpenRect(fMemoryRect);
		ConvertToScreen(&clickToOpenRect);

		ShowMemoryMenu(screenWhere, clickToOpenRect);
		return;
	}

	if (fChipRect.Contains(where)) {
		BPoint screenWhere(where);
		ConvertToScreen(&screenWhere);

		BRect clickToOpenRect(fChipRect);
		ConvertToScreen(&clickToOpenRect);

		bool openAbove = screenWhere.y
			< BScreen(Window()).Frame().bottom - 50;

		ShowProcessMenu(this, screenWhere, clickToOpenRect, openAbove);
		return;
	}

	if (fNetworkRect.Contains(where)) {
		BPoint screenWhere(where);
		ConvertToScreen(&screenWhere);

		_ShowNetworkMenu(screenWhere);
		return;
	}

	BView::MouseDown(where);
}


void
TSystemStatusView::MessageReceived(BMessage* message)
{
	if (HandleProcessMenuMessage(message))
		return;

	if (message->what == kMsgShowNetworkInfo) {
		const char* name;
		if (message->FindString("interface", &name) == B_OK)
			_ShowInterfaceInfo(name);
		return;
	}

	BView::MessageReceived(message);
}


float
TSystemStatusView::PreferredHeight() const
{
	font_height fontHeight;
	be_plain_font->GetHeight(&fontHeight);
	float labelHeight = ceilf(fontHeight.ascent + fontHeight.descent);

	// "Memory" label + bar, and "Network" label + TX/RX rows.
	float memorySectionHeight = labelHeight + kRowGap + kBarHeight;
	float networkSectionHeight = labelHeight + kRowGap
		+ labelHeight + kNetworkRowGap + labelHeight;

	// The CPU column bars are made as tall as the Memory and Network
	// sections combined, so they stay readable instead of being squeezed
	// into a single bar-sized row.
	float cpuBarHeight = memorySectionHeight + networkSectionHeight;

	float height = kTopMargin;
	height += memorySectionHeight + kSectionGap;
	height += networkSectionHeight + kSectionGap;
	height += labelHeight + kRowGap;	// "Processor" label
	height += cpuBarHeight;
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

	float memoryTop = top;

	_DrawSectionLabel(B_TRANSLATE("Memory"), left, top + baseline);
	top += labelHeight + kRowGap;

	BRect memoryBarRect(left, top, right, top + kBarHeight);
	_DrawBar(memoryBarRect, fMemoryPercent, _ColorForPercent(fMemoryPercent));

	fMemoryRect = BRect(left, memoryTop, right, memoryBarRect.bottom);

	top += kBarHeight + kSectionGap;

	float networkTop = top;

	_DrawSectionLabel(B_TRANSLATE("Network"), left, top + baseline);

	float statusSymbolSize = labelHeight - 2.0f;
	_DrawNetworkStatusSymbol(BRect(right - statusSymbolSize, top + 1.0f,
		right, top + 1.0f + statusSymbolSize));

	top += labelHeight + kRowGap;

	BFont tagFont(be_plain_font);
	tagFont.SetSize(be_plain_font->Size() * 0.8f);
	SetFont(&tagFont);

	font_height tagFontHeight;
	tagFont.GetHeight(&tagFontHeight);
	float tagLabelHeight = ceilf(tagFontHeight.ascent + tagFontHeight.descent);
	float tagBaseline = ceilf(tagFontHeight.ascent);
	float tagTextTop = (labelHeight - tagLabelHeight) / 2.0f;

	float tagWidth = ceilf(tagFont.StringWidth("RX"));
	float barLeft = left + tagWidth + kTagGap;

	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
	DrawString(B_TRANSLATE_COMMENT("TX", "Short label for Sending"),
		BPoint(left, top + tagTextTop + tagBaseline));
	_DrawBar(BRect(barLeft, top + (labelHeight - kBarHeight) / 2.0f, right,
		top + (labelHeight - kBarHeight) / 2.0f + kBarHeight),
		fSendPercent, kSendColor);
	top += labelHeight + kNetworkRowGap;

	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
	DrawString(B_TRANSLATE_COMMENT("RX", "Short label for Receiving"),
		BPoint(left, top + tagTextTop + tagBaseline));
	_DrawBar(BRect(barLeft, top + (labelHeight - kBarHeight) / 2.0f, right,
		top + (labelHeight - kBarHeight) / 2.0f + kBarHeight),
		fReceivePercent, kReceiveColor);

	fNetworkRect = BRect(left, networkTop, right, top + labelHeight);

	top += labelHeight + kSectionGap;

	SetFont(be_plain_font);

	_DrawSectionLabel(B_TRANSLATE("Processor"), left, top + baseline);
	top += labelHeight + kRowGap;

	float memorySectionHeight = labelHeight + kRowGap + kBarHeight;
	float networkSectionHeight = labelHeight + kRowGap
		+ labelHeight + kNetworkRowGap + labelHeight;
	float cpuBarHeight = memorySectionHeight + networkSectionHeight;

	// The chip is square (side = the available height), with the vendor
	// logo (or vendor name, if no logo matched) and the CPU model + clock
	// speed overlaid on it, same as Pulse does. The CPU bars start right
	// after it, whatever width that leaves.
	float chipSide = cpuBarHeight - 2.0f * kChipMargin;
	BRect chipRect(left + kChipMargin, top + kChipMargin,
		left + kChipMargin + chipSide, top + kChipMargin + chipSide);
	fChipRect = chipRect;
	_DrawChip(chipRect);

	SetDrawingMode(B_OP_OVER);

	if (fBrandLogo != NULL) {
		float logoSize = std::min(chipRect.Width() - 6.0f,
			chipRect.Height() * 0.45f);
		if (logoSize > 4.0f) {
			BRect destRect(0, 0, logoSize, logoSize);
			destRect.OffsetTo(
				chipRect.left + (chipRect.Width() - logoSize) / 2.0f,
				chipRect.top + 10.0f);
			DrawBitmap(fBrandLogo, fBrandLogo->Bounds(), destRect);
		}
	} else {
		BFont vendorFont(be_plain_font);
		vendorFont.SetSize(8.0f);
		SetFont(&vendorFont);
		SetHighColor(240, 240, 240);

		BString vendorLabel(fCPUVendor);
		vendorFont.TruncateString(&vendorLabel, B_TRUNCATE_END,
			chipRect.Width() - 4.0f);
		DrawString(vendorLabel, BPoint(chipRect.left
			+ (chipRect.Width() - vendorFont.StringWidth(vendorLabel)) / 2.0f,
			chipRect.top + chipRect.Height() * 0.3f));
	}

	BFont chipFont(be_plain_font);
	chipFont.SetSize(8.0f);
	SetFont(&chipFont);
	SetHighColor(240, 240, 240);

	BString modelLabel(fCPUModel);
	chipFont.TruncateString(&modelLabel, B_TRUNCATE_END,
		chipRect.Width() - 4.0f);
	DrawString(modelLabel, BPoint(chipRect.left
		+ (chipRect.Width() - chipFont.StringWidth(modelLabel)) / 2.0f,
		chipRect.top + chipRect.Height() * 0.78f));

	BString speedLabel(fCPUSpeedText);
	chipFont.TruncateString(&speedLabel, B_TRUNCATE_END,
		chipRect.Width() - 4.0f);
	DrawString(speedLabel, BPoint(chipRect.left
		+ (chipRect.Width() - chipFont.StringWidth(speedLabel)) / 2.0f,
		chipRect.top + chipRect.Height() * 0.92f));

	SetFont(be_plain_font);

	// Remaining width: one vertical bar per logical CPU.
	float barsLeft = chipRect.right + kChipMargin;
	float barsWidth = right - barsLeft;
	float columnWidth = (barsWidth - (fCPUCount - 1) * kColumnGap)
		/ fCPUCount;

	for (uint32 i = 0; i < fCPUCount; i++) {
		float columnLeft = barsLeft + i * (columnWidth + kColumnGap);
		_DrawVerticalBar(BRect(columnLeft, top, columnLeft + columnWidth,
			top + cpuBarHeight), fCPUPercent[i], kProcessorColor);
	}
}


void
TSystemStatusView::Pulse()
{
	// The window pulses every 250ms, the same cadence ProcessController uses
	// for its CPU bars, so this view's CPU bars refresh just as smoothly.
	// Network and memory keep their original, slower cadences (1Hz and
	// 0.5Hz respectively) by only updating every 4th/8th tick. CPU and
	// network already derive their values from actual elapsed wall-clock
	// time, so sampling them at a different cadence doesn't affect the
	// numbers, only how often they're refreshed.
	fPulseCount++;

	_UpdateCPU();
	if (fPulseCount % 4 == 0) {
		_UpdateNetwork();
		_UpdateNetworkStatus();
	}
	if (fPulseCount % 8 == 0)
		_UpdateMemory();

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
TSystemStatusView::_UpdateNetworkStatus()
{
	// Same per-interface status NetworkStatusView computes, reduced to the
	// best one found, exactly like NetworkStatusView::Draw() does to pick
	// which single tray icon/dot color to show.
	int32 status = kIfaceStatusNoLink;

	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		if ((interface.Flags() & IFF_LOOPBACK) != 0)
			continue;

		int32 interfaceStatus = _DetermineInterfaceStatus(interface);
		if (interfaceStatus > status)
			status = interfaceStatus;
	}

	fNetworkStatus = status;
}


void
TSystemStatusView::_ShowNetworkMenu(BPoint screenWhere)
{
	// Same interface listing NetworkStatusView::MouseDown() puts at the top
	// of its popup menu, minus the wireless-network, preferences and quit
	// entries that don't apply here.
	BPopUpMenu* menu = new BPopUpMenu(B_EMPTY_STRING, false, false);
	menu->SetAsyncAutoDestruct(true);
	menu->SetFont(be_plain_font);

	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	int32 count = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		if ((interface.Flags() & IFF_LOOPBACK) != 0)
			continue;

		BString label = interface.Name();
		label += ": ";
		label += kIfaceStatusDescriptions[_DetermineInterfaceStatus(interface)];

		BMessage* info = new BMessage(kMsgShowNetworkInfo);
		info->AddString("interface", interface.Name());
		menu->AddItem(new BMenuItem(label.String(), info));
		count++;
	}

	if (count == 0) {
		BMenuItem* item = new BMenuItem(
			B_TRANSLATE("<no network interfaces found>"), NULL);
		item->SetEnabled(false);
		menu->AddItem(item);
	}

	menu->SetTargetForItems(this);
	menu->Go(screenWhere, true, true, true);
}


void
TSystemStatusView::_ShowInterfaceInfo(const char* name)
{
	// Same info text as NetworkStatusView::_ShowConfiguration().
	BNetworkInterface interface(name);
	if (!interface.Exists())
		return;

	BString text(B_TRANSLATE("%ifaceName information:\n"));
	text.ReplaceFirst("%ifaceName", name);

	size_t boldLength = text.Length();

	int32 numAddrs = interface.CountAddresses();
	for (int32 i = 0; i < numAddrs; i++) {
		BNetworkInterfaceAddress address;
		interface.GetAddressAt(i, address);
		switch (address.Address().Family()) {
			case AF_INET:
				text << "\n" << B_TRANSLATE("IPv4 address:") << " "
					<< address.Address().ToString()
					<< "\n" << B_TRANSLATE("Broadcast:") << " "
					<< address.Broadcast().ToString()
					<< "\n" << B_TRANSLATE("Netmask:") << " "
					<< address.Mask().ToString()
					<< "\n";
				break;
			case AF_INET6:
				text << "\n" << B_TRANSLATE("IPv6 address:") << " "
					<< address.Address().ToString()
					<< "/" << address.Mask().PrefixLength()
					<< "\n";
				break;
			default:
				break;
		}
	}

	BAlert* alert = new BAlert(name, text.String(), B_TRANSLATE("OK"));
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	BTextView* view = alert->TextView();
	BFont font;

	view->SetStylable(true);
	view->GetFont(&font);
	font.SetFace(B_BOLD_FACE);
	view->SetFontAndColor(0, boldLength, &font);

	alert->Go(NULL);
}


/*static*/ int32
TSystemStatusView::_DetermineInterfaceStatus(const BNetworkInterface& interface)
{
	// Same logic as NetworkStatusView::_DetermineInterfaceStatus().
	uint32 flags = interface.Flags();

	if ((flags & IFF_LINK) == 0)
		return kIfaceStatusNoLink;
	if ((flags & (IFF_UP | IFF_LINK | IFF_CONFIGURING)) == IFF_LINK)
		return kIfaceStatusLinkNoConfig;
	if ((flags & IFF_CONFIGURING) == IFF_CONFIGURING)
		return kIfaceStatusConnecting;
	if ((flags & (IFF_UP | IFF_LINK)) == (IFF_UP | IFF_LINK))
		return kIfaceStatusReady;

	return kIfaceStatusUnknown;
}


void
TSystemStatusView::_UpdateCPU()
{
	// Same approach as ActivityMonitor's CPUUsageDataSource: per-core
	// active-time delta over elapsed wall time, from cpu_info.
	cpu_info* cpuInfos = new cpu_info[fCPUCount];
	get_cpu_info(0, fCPUCount, cpuInfos);

	bigtime_t now = system_time();
	bigtime_t elapsed = now - fLastCPUTime;

	if (fLastCPUTime > 0 && elapsed > 0) {
		for (uint32 i = 0; i < fCPUCount; i++) {
			bigtime_t active = cpuInfos[i].active_time;
			float percent = (float)(active - fPreviousActiveTime[i])
				/ elapsed;
			if (percent < 0.0f)
				percent = 0.0f;
			if (percent > 1.0f)
				percent = 1.0f;

			fCPUPercent[i] = percent;
			fPreviousActiveTime[i] = active;
		}
	} else {
		for (uint32 i = 0; i < fCPUCount; i++)
			fPreviousActiveTime[i] = cpuInfos[i].active_time;
	}

	fLastCPUTime = now;
	delete[] cpuInfos;

	// The clock speed isn't necessarily static (frequency scaling), so this
	// gets recomputed every cycle too, same as Pulse's NormalPulseView::Draw().
	int32 speed = get_rounded_cpu_speed();
	char buffer[32];
	if (speed > 1000 && (speed % 10) == 0)
		snprintf(buffer, sizeof(buffer), "%.2f GHz", speed / 1000.0f);
	else
		snprintf(buffer, sizeof(buffer), "%" B_PRId32 " MHz", speed);
	fCPUSpeedText = buffer;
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


void
TSystemStatusView::_DrawVerticalBar(BRect rect, float percent, rgb_color color)
{
	if (percent < 0.0f)
		percent = 0.0f;
	if (percent > 1.0f)
		percent = 1.0f;

	SetHighColor(tint_color(ViewColor(), B_DARKEN_2_TINT));
	StrokeRect(rect);

	BRect fillRect(rect);
	fillRect.InsetBy(1, 1);
	fillRect.top = fillRect.bottom - fillRect.Height() * percent;

	if (fillRect.top <= fillRect.bottom) {
		SetHighColor(color);
		FillRect(fillRect);
	}
}


void
TSystemStatusView::_DrawNetworkStatusSymbol(BRect rect)
{
	// Same three-way meaning as NetworkStatus's own dot colors: green for
	// a fully up and configured interface (its green dot / kStatusReady),
	// dark gray for a device that's on but not yet passing traffic (its
	// gray dot / kStatusLinkNoConfig or kStatusConnecting), red when none
	// of the interfaces have an active link (kStatusNoLink/kStatusUnknown).
	SetDrawingMode(B_OP_OVER);

	if (fNetworkStatus == kIfaceStatusReady) {
		SetHighColor(20, 170, 40);
		SetPenSize(2.0f);
		BPoint bottom(rect.left + rect.Width() * 0.35f, rect.bottom - 1);
		StrokeLine(BPoint(rect.left, rect.top + rect.Height() * 0.55f),
			bottom);
		StrokeLine(bottom, BPoint(rect.right, rect.top + 1));
	} else if (fNetworkStatus == kIfaceStatusLinkNoConfig
			|| fNetworkStatus == kIfaceStatusConnecting) {
		SetHighColor(90, 90, 90);
		SetPenSize(1.5f);
		float midY = rect.top + rect.Height() / 2.0f;
		float width = rect.Width();
		BPoint points[6];
		points[0].Set(rect.left, midY);
		points[1].Set(rect.left + width * 0.25f, midY);
		points[2].Set(rect.left + width * 0.4f, rect.top);
		points[3].Set(rect.left + width * 0.6f, rect.bottom);
		points[4].Set(rect.left + width * 0.75f, midY);
		points[5].Set(rect.right, midY);
		for (int32 i = 0; i < 5; i++)
			StrokeLine(points[i], points[i + 1]);
	} else {
		SetHighColor(210, 30, 30);
		SetPenSize(2.0f);
		StrokeLine(BPoint(rect.left, rect.top), BPoint(rect.right, rect.bottom));
		StrokeLine(BPoint(rect.left, rect.bottom), BPoint(rect.right, rect.top));
	}

	SetPenSize(1.0f);
}


void
TSystemStatusView::_DrawSectionLabel(const char* text, float left,
	float baseline)
{
	SetFont(be_bold_font);
	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));

	DrawString(text, BPoint(left, baseline));

	SetFont(be_plain_font);
}


void
TSystemStatusView::_DrawChip(BRect r)
{
	// Identical to Pulse's NormalPulseView::DrawChip(): a dark die fill
	// surrounded by beveled rings whose outer three have notched corners,
	// giving the illusion of pins. The notches just shrink away at very
	// small sizes instead of breaking anything.
	SetDrawingMode(B_OP_COPY);
	BRect innerRect = r.InsetByCopy(7, 7);
	SetHighColor(0x20, 0x20, 0x20);
	FillRect(innerRect);

	innerRect.InsetBy(-1, -1);
	SetHighColor(0x40, 0x40, 0x40);
	SetLowColor(0x48, 0x48, 0x48);
	StrokeRect(innerRect, B_MIXED_COLORS);

	innerRect.InsetBy(-1, -1);
	SetHighColor(0x78, 0x78, 0x78);
	StrokeRect(innerRect);

	innerRect.InsetBy(-1, -1);
	SetHighColor(0x08, 0x08, 0x08);
	SetLowColor(0x20, 0x20, 0x20);
	StrokeLine(BPoint(innerRect.left, innerRect.top + 1),
		BPoint(innerRect.left, innerRect.bottom - 1), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.right, innerRect.top + 1),
		BPoint(innerRect.right, innerRect.bottom - 1), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 1, innerRect.top),
		BPoint(innerRect.right - 1, innerRect.top), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 1, innerRect.bottom),
		BPoint(innerRect.right - 1, innerRect.bottom), B_MIXED_COLORS);

	innerRect.InsetBy(-1, -1);
	SetLowColor(0xff, 0xff, 0xff);
	SetHighColor(0x20, 0x20, 0x20);
	StrokeLine(BPoint(innerRect.left, innerRect.top + 6),
		BPoint(innerRect.left, innerRect.bottom - 6), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.right, innerRect.top + 6),
		BPoint(innerRect.right, innerRect.bottom - 6), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 6, innerRect.top),
		BPoint(innerRect.right - 6, innerRect.top), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 6, innerRect.bottom),
		BPoint(innerRect.right - 6, innerRect.bottom), B_MIXED_COLORS);

	innerRect.InsetBy(-1, -1);
	SetHighColor(0xa8, 0xa8, 0xa8);
	SetLowColor(0x20, 0x20, 0x20);
	StrokeLine(BPoint(innerRect.left, innerRect.top + 7),
		BPoint(innerRect.left, innerRect.bottom - 7), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.right, innerRect.top + 7),
		BPoint(innerRect.right, innerRect.bottom - 7), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 7, innerRect.top),
		BPoint(innerRect.right - 7, innerRect.top), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 7, innerRect.bottom),
		BPoint(innerRect.right - 7, innerRect.bottom), B_MIXED_COLORS);

	innerRect.InsetBy(-1, -1);
	SetLowColor(0x58, 0x58, 0x58);
	SetHighColor(0x20, 0x20, 0x20);
	StrokeLine(BPoint(innerRect.left, innerRect.top + 8),
		BPoint(innerRect.left, innerRect.bottom - 8), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.right, innerRect.top + 8),
		BPoint(innerRect.right, innerRect.bottom - 8), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 8, innerRect.top),
		BPoint(innerRect.right - 8, innerRect.top), B_MIXED_COLORS);
	StrokeLine(BPoint(innerRect.left + 8, innerRect.bottom),
		BPoint(innerRect.right - 8, innerRect.bottom), B_MIXED_COLORS);

	SetDrawingMode(B_OP_OVER);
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
