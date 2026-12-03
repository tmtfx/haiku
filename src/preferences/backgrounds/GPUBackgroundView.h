/*
 * Multi-GPU: a simpler per-secondary-GPU tab for the Backgrounds preflet --
 * see MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app" (the
 * Backgrounds-preflet follow-up). Color only for now, no bitmap support.
 */
#ifndef GPU_BACKGROUND_VIEW_H
#define GPU_BACKGROUND_VIEW_H


#include <GraphicsDefs.h>
#include <View.h>


class BColorControl;


class GPUBackgroundView : public BView {
public:
								GPUBackgroundView(const char* name,
									int32 screenIndex);

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

private:
			rgb_color			_CurrentColor() const;
			void				_Apply();

			int32				fScreenIndex;
			BColorControl*		fPicker;
};


#endif	// GPU_BACKGROUND_VIEW_H
