/*
 * Copyright 2002-2009 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Jerome Duval, jerome.duval@free.fr
 */


#include <Application.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <Locale.h>
#include <Message.h>
#include <Messenger.h>
#include <String.h>
#include <TabView.h>
#include <TrackerAddOnAppLaunch.h>
#include <Window.h>

#include "BackgroundsView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Main Window"


static const char* kSignature = "application/x-vnd.Haiku-Backgrounds";


// Multi-GPU: same helper as the Screen preflet's own gpu_device_name() --
// a human-recognizable label for a GPU's own tab, falling back to a
// generic "GPU <n>" if the device has no reported name.
static BString
gpu_device_name(BMessenger& appServerMessenger, int32 index)
{
	BMessage request('devn');
	request.AddInt32("screen", index);
	BMessage reply;
	BString name;
	if (appServerMessenger.IsValid()
		&& appServerMessenger.SendMessage(&request, &reply, 200000) == B_OK) {
		reply.FindString("name", &name);
	}
	if (name.IsEmpty())
		name.SetToFormat(B_TRANSLATE("GPU %" B_PRId32), index);
	return name;
}


class BackgroundsWindow : public BWindow {
public:
							BackgroundsWindow();

			void			RefsReceived(BMessage* message);

protected:
	virtual	bool			QuitRequested();
	virtual	void			WorkspaceActivated(int32 oldWorkspaces,
								bool active);

			BackgroundsView*	fBackgroundsView;
			BTabView*			fTabView;
};


class BackgroundsApplication : public BApplication {
public:
							BackgroundsApplication();
	virtual	void			MessageReceived(BMessage* message);
	virtual	void			RefsReceived(BMessage* message);

private:
			BackgroundsWindow*	fWindow;
};


//	#pragma mark - BackgroundsApplication


BackgroundsApplication::BackgroundsApplication()
	:
	BApplication(kSignature),
	fWindow(NULL)
{
	fWindow = new BackgroundsWindow();
	fWindow->Show();
}


void
BackgroundsApplication::MessageReceived(BMessage* message)
{
	const void *data;
	ssize_t size;

	if (message->WasDropped() && message->FindData("RGBColor", B_RGB_COLOR_TYPE,
			&data, &size) == B_OK) {
		// This is the desktop telling us that it was changed by a color drop
		BMessenger(fWindow).SendMessage(message);
		return;
	}
	switch (message->what) {
		case B_SILENT_RELAUNCH:
			fWindow->Activate();
			break;
		default:
			BApplication::MessageReceived(message);
			break;
	}
}


void
BackgroundsApplication::RefsReceived(BMessage* message)
{
	fWindow->RefsReceived(message);
}


//	#pragma mark - BackgroundsWindow


BackgroundsWindow::BackgroundsWindow()
	:
	BWindow(BRect(0, 0, 0, 0), B_TRANSLATE_SYSTEM_NAME("Backgrounds"),
		B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE
			| B_AUTO_UPDATE_SIZE_LIMITS,
		B_ALL_WORKSPACES),
	fTabView(NULL)
{
	fBackgroundsView = new BackgroundsView();

	BMessenger appServerMessenger("application/x-vnd.haiku-app_server");

	// Multi-GPU: every active secondary GPU gets its own tab, using the
	// exact same BackgroundsView as the primary (image placement, the
	// live preview, position/size controls, everything) -- just
	// parameterized to notify that GPU's own surrogate instead of
	// Tracker and to persist to that screen's own substitute "desktop
	// node" instead of the real ~/Desktop folder. See BackgroundsView's
	// own constructor comment.
	BMessage orderRequest('aord');
	BMessage orderReply;
	bool gotOrder = appServerMessenger.IsValid()
		&& appServerMessenger.SendMessage(&orderRequest, &orderReply,
			200000) == B_OK;

	int32 activeScreenCount = 0;
	if (gotOrder) {
		type_code type;
		orderReply.GetInfo("index", &type, &activeScreenCount);
	}
	bool hasSecondaries = activeScreenCount > 1;

	if (hasSecondaries) {
		fTabView = new BTabView("tabs", B_WIDTH_FROM_WIDEST);

		// BTab::SetLabel() is a no-op until the tab has a view -- see
		// ScreenWindow.cpp's own identical comment.
		BTab* desktopTab = new BTab();
		fTabView->AddTab(fBackgroundsView, desktopTab);
		desktopTab->SetLabel(gpu_device_name(appServerMessenger, 0));

		int32 gpuIndex;
		for (int32 i = 0; orderReply.FindInt32("index", i, &gpuIndex)
				== B_OK; i++) {
			if (i == 0)
				continue;

			BString name = gpu_device_name(appServerMessenger, gpuIndex);

			BString surrogateSignature("application/x-vnd.Haiku-GPUDesktop-gpu");
			surrogateSignature << gpuIndex;

			BackgroundsView* gpuView = new BackgroundsView(
				surrogateSignature.String(), gpuIndex);
			BTab* tab = new BTab();
			fTabView->AddTab(gpuView, tab);
			tab->SetLabel(name);
		}

		BLayoutBuilder::Group<>(this)
			.Add(fTabView)
			.End();
	} else {
		BLayoutBuilder::Group<>(this)
			.AddGroup(B_HORIZONTAL, 0)
				.Add(fBackgroundsView)
				.End()
			.End();
	}

	if (!fBackgroundsView->FoundPositionSetting())
		CenterOnScreen();
}


void
BackgroundsWindow::RefsReceived(BMessage* message)
{
	fBackgroundsView->RefsReceived(message);
	Activate();
}


bool
BackgroundsWindow::QuitRequested()
{
	fBackgroundsView->SaveSettings();
	be_app->PostMessage(B_QUIT_REQUESTED);

	return true;
}


void
BackgroundsWindow::WorkspaceActivated(int32 oldWorkspaces, bool active)
{
	fBackgroundsView->WorkspaceActivated(oldWorkspaces, active);
}


//	#pragma mark - main method


int
main(int argc, char** argv)
{
	BackgroundsApplication app;
	app.Run();
	return 0;
}
