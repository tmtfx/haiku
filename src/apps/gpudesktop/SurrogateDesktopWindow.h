/*
 * Multi-GPU: surrogate Desktop window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app".
 */
#ifndef SURROGATE_DESKTOP_WINDOW_H
#define SURROGATE_DESKTOP_WINDOW_H


#include <String.h>
#include <Window.h>


class BShelf;
class BackgroundView;
class SurrogateBackgroundImage;


class SurrogateDesktopWindow : public BWindow {
public:
								SurrogateDesktopWindow(int32 screenIndex);
	virtual						~SurrogateDesktopWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				ScreenChanged(BRect screenFrame,
									color_space mode);

private:
	static		BRect				_ScreenFrame(int32 screenIndex);
	static		uint32				_TargetWorkspaces(int32 screenIndex);
			int32				_DisplayedWorkspace() const;
			BString				_QueryBdf(int32 screenIndex) const;
			BString				_SettingsPath(const char* baseName) const;
			void				_InitShelf();
			void				_ApplyBackgroundColor();
			void				_LoadBackgroundImage();

			int32				fScreenIndex;
			BackgroundView*		fBackgroundView;
			BShelf*				fShelf;
			SurrogateBackgroundImage*	fBackgroundImage;
};


#endif	// SURROGATE_DESKTOP_WINDOW_H
