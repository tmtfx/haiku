/*
 * Multi-GPU: surrogate Deskbar window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 3 -- surrogate Deskbar" discussion.
 */
#ifndef SURROGATE_DESKBAR_WINDOW_H
#define SURROGATE_DESKBAR_WINDOW_H


#include <Window.h>


class BButton;
class BListView;
class BMessageRunner;
class BStringView;


class SurrogateDeskbarWindow : public BWindow {
public:
								SurrogateDeskbarWindow(int32 screenIndex);
	virtual						~SurrogateDeskbarWindow();

	virtual	void				MessageReceived(BMessage* message);

private:
	static		BRect				_InitialFrame(int32 screenIndex);
	static		uint32				_TargetWorkspaces(int32 screenIndex);

			uint32				_WorkspaceMask() const;
			void				_UpdateClock();
			void				_RefreshWindowList();
			void				_ActivateSelectedWindow();
			void				_LaunchSpielBarLite();
			void				_SwitchToNextWindow();

			int32				fScreenIndex;
			BStringView*		fClockView;
			BButton*			fLauncherButton;
			BListView*			fWindowList;
			BMessageRunner*		fClockRunner;
			BMessageRunner*		fRefreshRunner;
};


#endif	// SURROGATE_DESKBAR_WINDOW_H
