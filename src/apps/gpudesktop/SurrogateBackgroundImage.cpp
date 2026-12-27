/*
 * Multi-GPU: a minimal, standalone port of Tracker's own internal
 * src/kits/tracker/BackgroundImage.cpp -- NOT the Backgrounds preflet's
 * separate copy (src/preferences/backgrounds/BackgroundImage.cpp, tightly
 * coupled to its own BackgroundsView UI/image-cache via AddImage()/
 * GetImage() -- confirmed unusable standalone). Tracker's own version has
 * no such coupling (just a plain BView*), but its header lives only in
 * src/kits/tracker/ -- not copied into headers/private/tracker/, the
 * directory UsePrivateHeaders tracker actually exposes to other Jamfiles
 * -- so reusing it directly would mean reaching into another component's
 * source tree rather than through the normal private-header export
 * mechanism. Ported instead, trimmed of the BPoseView-specific text-
 * widget-outline/scrolling logic: dead code on this path anyway, since
 * every one of those branches is only taken when fIsDesktop is false,
 * and this is always used in desktop mode here.
 *
 * Reads the exact same node attributes (be:bgndimginfo and its siblings,
 * headers/os/be_apps/Tracker/Background.h) as both of the other two
 * implementations -- confirmed field-for-field identical, including the
 * Mode enum's ordering matching B_BACKGROUND_MODE_*'s -- so a background
 * set via the Backgrounds preflet's BackgroundsView (now also used for
 * GPU tabs, writing to this GPU's own substitute "desktop node" file
 * instead of the real ~/Desktop) is read correctly here with no format
 * translation needed.
 */

#include "SurrogateBackgroundImage.h"

#include <be_apps/Tracker/Background.h>

#include <Bitmap.h>
#include <Message.h>
#include <Node.h>
#include <TranslationUtils.h>
#include <View.h>
#include <Window.h>

#include <fs_attr.h>


SurrogateBackgroundImage::Info::Info(uint32 workspaces, BBitmap* bitmap,
	Mode mode, BPoint offset)
	:
	fWorkspaces(workspaces),
	fBitmap(bitmap),
	fMode(mode),
	fOffset(offset)
{
}


SurrogateBackgroundImage::Info::~Info()
{
	delete fBitmap;
}


SurrogateBackgroundImage::SurrogateBackgroundImage()
	:
	fInfoList(1)
{
}


SurrogateBackgroundImage::~SurrogateBackgroundImage()
{
}


SurrogateBackgroundImage*
SurrogateBackgroundImage::Get(const BNode* node)
{
	attr_info attrInfo;
	if (node->GetAttrInfo(B_BACKGROUND_INFO, &attrInfo) != B_OK)
		return NULL;

	BMessage container;
	char* buffer = new char[attrInfo.size];
	ssize_t bytesRead = node->ReadAttr(B_BACKGROUND_INFO, attrInfo.type, 0,
		buffer, (size_t)attrInfo.size);
	status_t status = bytesRead == attrInfo.size
		? container.Unflatten(buffer, (size_t)attrInfo.size) : B_ERROR;
	delete[] buffer;

	if (status != B_OK)
		return NULL;

	SurrogateBackgroundImage* result = NULL;

	for (int32 index = 0; ; index++) {
		const char* path;
		if (container.FindString(B_BACKGROUND_IMAGE, index, &path) != B_OK)
			break;

		BBitmap* bitmap = BTranslationUtils::GetBitmap(path);
		if (bitmap == NULL)
			continue;

		uint32 workspaces = B_ALL_WORKSPACES;
		int32 mode = kTiled;
		BPoint offset;
		container.FindInt32(B_BACKGROUND_WORKSPACES, index,
			(int32*)&workspaces);
		container.FindInt32(B_BACKGROUND_MODE, index, &mode);
		container.FindPoint(B_BACKGROUND_ORIGIN, index, &offset);

		if (result == NULL)
			result = new SurrogateBackgroundImage();

		result->Add(new Info(workspaces, bitmap, (Mode)mode, offset));
	}

	return result;
}


void
SurrogateBackgroundImage::Add(Info* info)
{
	fInfoList.AddItem(info);
}


SurrogateBackgroundImage::Info*
SurrogateBackgroundImage::InfoForWorkspace(int32 workspace) const
{
	uint32 workspaceMask = workspace >= 0 ? (1UL << workspace) : 0;

	// Same lookup rule as both other implementations: a Info defined for
	// exactly this one workspace wins outright; otherwise fall back to
	// the last one whose mask includes it (eg. B_ALL_WORKSPACES).
	Info* result = NULL;
	for (int32 i = 0; i < fInfoList.CountItems(); i++) {
		Info* info = fInfoList.ItemAt(i);
		if (info->fWorkspaces == workspaceMask)
			return info;
		if ((info->fWorkspaces & workspaceMask) != 0)
			result = info;
	}

	return result;
}


void
SurrogateBackgroundImage::Show(BView* view, int32 workspace)
{
	Info* info = InfoForWorkspace(workspace);
	if (info != NULL)
		Show(info, view);
}


void
SurrogateBackgroundImage::Show(Info* info, BView* view)
{
	if (info->fBitmap == NULL) {
		view->ClearViewBitmap();
		view->Invalidate();
		return;
	}

	BRect viewBounds(view->Bounds());
	BRect bitmapBounds(info->fBitmap->Bounds());
	BRect destinationBounds(bitmapBounds);

	uint32 options = 0;
	uint32 followFlags = B_FOLLOW_TOP | B_FOLLOW_LEFT;

	switch (info->fMode) {
		case kCentered:
			destinationBounds.OffsetBy(
				(viewBounds.Width() - bitmapBounds.Width()) / 2,
				(viewBounds.Height() - bitmapBounds.Height()) / 2);
			break;

		case kScaledToFit:
			if (RectRatio(destinationBounds) >= RectRatio(viewBounds)) {
				float overlap = HorizontalOverlap(viewBounds,
					destinationBounds);
				destinationBounds.Set(-overlap, 0,
					viewBounds.Width() + overlap, viewBounds.Height());
			} else {
				float overlap = VerticalOverlap(viewBounds,
					destinationBounds);
				destinationBounds.Set(0, -overlap,
					viewBounds.Width(), viewBounds.Height() + overlap);
			}
			followFlags = B_FOLLOW_ALL;
			options |= B_FILTER_BITMAP_BILINEAR;
			break;

		case kAtOffset:
			destinationBounds.OffsetTo(info->fOffset);
			break;

		case kTiled:
			destinationBounds.OffsetBy(
				(viewBounds.Width() - bitmapBounds.Width()) / 2,
				(viewBounds.Height() - bitmapBounds.Height()) / 2);
			options |= B_TILE_BITMAP;
			break;
	}

	view->SetViewBitmap(info->fBitmap, bitmapBounds, destinationBounds,
		followFlags, options);
	view->Invalidate();
}


float
SurrogateBackgroundImage::RectRatio(BRect rect)
{
	return rect.Width() / rect.Height();
}


float
SurrogateBackgroundImage::HorizontalOverlap(BRect hostRect, BRect resizedRect)
{
	return ((hostRect.Height() / resizedRect.Height() * resizedRect.Width())
		- hostRect.Width()) / 2;
}


float
SurrogateBackgroundImage::VerticalOverlap(BRect hostRect, BRect resizedRect)
{
	return ((hostRect.Width() / resizedRect.Width() * resizedRect.Height())
		- hostRect.Height()) / 2;
}
