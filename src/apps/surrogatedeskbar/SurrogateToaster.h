/*
 * Multi-GPU: a small "hold Ctrl+Tab to browse" popup for one secondary
 * GPU's own screen -- the visual half of Phase 4's Ctrl+Tab routing. The
 * real Deskbar's own TSwitcherWindow (src/apps/deskbar/Switcher.cpp) can
 * never render here (its DrawingEngine is bound to the primary), so this
 * is a small, independent equivalent: shown only once Ctrl+Tab has been
 * held past the same ~180ms "hair trigger" delay the real one uses (a
 * quick tap switches immediately with no popup, exactly like the
 * primary's own), advanced on each subsequent Ctrl+Tab tap, and
 * dismissed via a periodic modifiers() poll once Ctrl is released -- the
 * same underlying technique Switcher.cpp itself uses (there, via a
 * pulsing BView; here, via a plain BMessageRunner, since this window has
 * no need for a drawn, pulsing view of its own), built entirely from
 * plain, universally-available libbe calls (get_key_info()/modifiers()),
 * nothing Deskbar-private.
 */
#ifndef SURROGATE_TOASTER_H
#define SURROGATE_TOASTER_H


#include <Messenger.h>
#include <String.h>
#include <SupportDefs.h>
#include <Window.h>

#include <vector>


class BListView;
class BMessageRunner;


// Sent to the owner (SurrogateDeskbarWindow) right before this window
// quits itself, so the owner can drop its now-stale pointer -- the
// window still owns and deletes itself via the usual BWindow lifecycle,
// this is purely a "forget about me" notice.
static const uint32 kMsgToasterDone = 'STDN';


// Multi-GPU: one candidate window to step through -- "team" (not a
// pre-loaded icon) is passed along so this popup can load its own icon
// bitmap independently, same as SurrogateDeskbarWindow's own
// WindowListItem does, rather than sharing BBitmap ownership across two
// windows/threads.
struct SurrogateWindowEntry {
	BString		name;
	int32		token;
	team_id		team;
};


class SurrogateToaster : public BWindow {
public:
								SurrogateToaster(int32 screenIndex,
									const BMessenger& owner,
									const std::vector<SurrogateWindowEntry>&
										windows, int32 startIndex);
	virtual						~SurrogateToaster();

			void				Advance(bool forward);

	virtual	void				MessageReceived(BMessage* message);

private:
			void				_UpdateSelection();
			void				_ActivateCurrent();
			void				_CheckForRelease();

			std::vector<SurrogateWindowEntry> fWindows;
			int32				fIndex;
			BMessenger			fOwner;
			BListView*			fList;
			BMessageRunner*		fReleaseWatcher;
};


#endif	// SURROGATE_TOASTER_H
