/*
 * Multi-GPU: surrogate Desktop window for a secondary GPU's own workspace
 * row -- see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app".
 */
#ifndef SURROGATE_DESKTOP_WINDOW_H
#define SURROGATE_DESKTOP_WINDOW_H


#include <String.h>
#include <Window.h>


class BBitmap;
class BShelf;
class BackgroundView;
struct entry_ref;


// Multi-GPU: sent directly by the Backgrounds preflet's GPUBackgroundView
// to this GPU's own surrogate signature (not through app_server -- there
// is no server-side store for an image path the way there is for a plain
// color via BScreen::SetDesktopColor()). An attached "ref" sets/replaces
// the image; no "ref" clears it back to the flat color.
const uint32 kSetBackgroundImage = 'sbgi';


class SurrogateDesktopWindow : public BWindow {
public:
								SurrogateDesktopWindow(int32 screenIndex);
	virtual						~SurrogateDesktopWindow();

	virtual	void				MessageReceived(BMessage* message);

private:
	static		BRect				_ScreenFrame(int32 screenIndex);
	static		uint32				_TargetWorkspaces(int32 screenIndex);
			int32				_DisplayedWorkspace() const;
			BString				_QueryBdf(int32 screenIndex) const;
			BString				_SettingsPath(const char* baseName) const;
			void				_InitShelf();
			void				_ApplyBackgroundColor();
			void				_SetBackgroundImage(entry_ref* ref);
			void				_LoadPersistedImage();

			int32				fScreenIndex;
			BackgroundView*		fBackgroundView;
			BShelf*				fShelf;
};


#endif	// SURROGATE_DESKTOP_WINDOW_H
