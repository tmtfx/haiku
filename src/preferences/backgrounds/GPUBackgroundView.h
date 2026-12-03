/*
 * Multi-GPU: a simpler per-secondary-GPU tab for the Backgrounds preflet --
 * see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app" (the
 * Backgrounds-preflet follow-up). Color and a single scaled-to-fill image,
 * no placement modes/folder targets like the primary's own BackgroundsView.
 */
#ifndef GPU_BACKGROUND_VIEW_H
#define GPU_BACKGROUND_VIEW_H


#include <GraphicsDefs.h>
#include <View.h>


class BButton;
class BColorControl;
class ImageFilePanel;


class GPUBackgroundView : public BView {
public:
								GPUBackgroundView(const char* name,
									int32 screenIndex);
	virtual						~GPUBackgroundView();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

private:
			rgb_color			_CurrentColor() const;
			void				_Apply();
			void				_SendToSurrogate(BMessage* message);

			int32				fScreenIndex;
			BColorControl*		fPicker;
			BButton*			fChooseImageButton;
			BButton*			fClearImageButton;
			ImageFilePanel*		fImagePanel;
};


#endif	// GPU_BACKGROUND_VIEW_H
