/*
 * Multi-GPU: a minimal, standalone port of Tracker's own internal
 * src/kits/tracker/BackgroundImage.cpp -- see the .cpp for why this is a
 * port rather than a direct reuse.
 */
#ifndef SURROGATE_BACKGROUND_IMAGE_H
#define SURROGATE_BACKGROUND_IMAGE_H


#include <ObjectList.h>
#include <Rect.h>


class BBitmap;
class BNode;
class BView;


class SurrogateBackgroundImage {
public:
	enum Mode {
		kAtOffset,
		kCentered,
		kScaledToFit,
		kTiled
	};

	class Info {
	public:
		Info(uint32 workspaces, BBitmap* bitmap, Mode mode, BPoint offset);
		~Info();

		uint32 fWorkspaces;
		BBitmap* fBitmap;
		Mode fMode;
		BPoint fOffset;
	};

	// Reads the node's attributes and returns a populated instance, or
	// NULL if the node has none (or none could be loaded).
	static SurrogateBackgroundImage* Get(const BNode* node);
	~SurrogateBackgroundImage();

	void Show(BView* view, int32 workspace);

private:
	SurrogateBackgroundImage();

	void Add(Info* info);
	Info* InfoForWorkspace(int32 workspace) const;
	void Show(Info* info, BView* view);

	static float RectRatio(BRect rect);
	static float HorizontalOverlap(BRect hostRect, BRect resizedRect);
	static float VerticalOverlap(BRect hostRect, BRect resizedRect);

	BObjectList<Info, true> fInfoList;
};


#endif	// SURROGATE_BACKGROUND_IMAGE_H
