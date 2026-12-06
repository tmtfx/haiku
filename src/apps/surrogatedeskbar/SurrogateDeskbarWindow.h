/*
 * Multi-GPU: surrogate Deskbar window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 3 -- surrogate Deskbar" discussion.
 */
#ifndef SURROGATE_DESKBAR_WINDOW_H
#define SURROGATE_DESKBAR_WINDOW_H


#include <Window.h>

#include <String.h>


class BButton;
class BListView;
class BMessageRunner;
class BStringView;
class BView;
class SurrogateToaster;


// Multi-GPU: how this window behaves relative to other windows on its own
// screen -- see the long discussion that led to this (the old, hardcoded
// B_FLOATING_ALL_WINDOW_FEEL made a maximized window on a secondary screen
// unusable, permanently covered by this panel). Mirrors the real Deskbar's
// own "Always on Top"/"Auto Raise" choice (BarApp.cpp/BarView.cpp)
// -- minus "Always on Top" itself, deliberately dropped for the reason
// above; this is a full-size panel, not Deskbar's own compact leaf.
enum DeskbarRaiseMode {
	kDeskbarModeBackground = 0,
	kDeskbarModeAutoRaise = 1
};

// Sent by SpielBarLite's new settings button to this screen's own
// SurrogateDeskbar, asking it to show its config popup.
static const uint32 kMsgShowDeskbarConfig = 'SDCF';

// Sent by SpielBarLite's own DeskbarWindow destructor to this screen's
// own SurrogateDeskbar, so the launcher button un-presses immediately
// instead of waiting for the next periodic liveness check.
static const uint32 kMsgSpielBarLiteQuit = 'SBLQ';


class SurrogateDeskbarWindow : public BWindow {
public:
								SurrogateDeskbarWindow(int32 screenIndex);
	virtual						~SurrogateDeskbarWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				ScreenChanged(BRect screenFrame,
									color_space mode);

			DeskbarRaiseMode	Mode() const { return fMode; }
			void				SetMode(DeskbarRaiseMode mode);

			// Called by the top view's MouseMoved()/MouseDown() overrides.
			void				HandleMouseMoved(BPoint screenWhere);
			void				HandleMouseDown();

private:
	static		BRect				_InitialFrame(int32 screenIndex);
	static		uint32				_TargetWorkspaces(int32 screenIndex);
	static		bool				_IsKeyDown(int32 key);

			uint32				_WorkspaceMask() const;
			void				_UpdateClock();
			void				_RefreshWindowList();
			void				_ActivateSelectedWindow();
			void				_LaunchSpielBarLite();
			void				_SwitchToNextWindow();
			void				_HandleTaskMessage(BMessage* message);

			BString				_QueryBdf() const;
			BString				_SettingsPath() const;
			void				_LoadMode();
			void				_SaveMode();
			void				_RaiseDeskbar(bool raise);
			void				_ShowConfigWindow();

			int32				fScreenIndex;
			BView*				fTopView;
			BStringView*		fClockView;
			BButton*			fLauncherButton;
			BListView*			fWindowList;
			BMessageRunner*		fClockRunner;
			BMessageRunner*		fRefreshRunner;
			SurrogateToaster*	fToaster;
			DeskbarRaiseMode	fMode;
			bool				fIsRaised;
			BWindow*			fConfigWindow;
};


#endif	// SURROGATE_DESKBAR_WINDOW_H
