/*
 * Multi-GPU: entry point for the surrogate Deskbar app -- see
 * MULTIGPU_PLAN.md's "Phase 3 -- surrogate Deskbar" discussion. Mirrors
 * src/apps/gpudesktop/SurrogateDesktopApp.cpp's own one-binary, two-roles
 * pattern exactly.
 *
 *   - no "--gpu=" argument (how the boot launch job runs it): the
 *     "coordinator" role. Asks app_server which GPUs are actually active
 *     right now ('aord'), skips the first one (always the primary -- it
 *     already has the real Deskbar), and launches one more instance of
 *     this same binary per remaining active GPU, each with
 *     "--gpu=<screen index>". Does not construct a BApplication itself.
 *
 *   - "--gpu=<N>" (what the coordinator launches): the real surrogate
 *     role. Constructs a BApplication under a signature unique to this
 *     GPU and shows a SurrogateDeskbarWindow for screen index N.
 */

#include <new>

#include <Application.h>
#include <Message.h>
#include <Messenger.h>
#include <Roster.h>
#include <String.h>

#include <stdlib.h>
#include <string.h>

#include "SurrogateDeskbarWindow.h"


static const char* kBaseSignature = "application/x-vnd.Haiku-SurrogateDeskbar";


class SurrogateDeskbarApp : public BApplication {
public:
	SurrogateDeskbarApp(const char* signature, int32 screenIndex)
		:
		BApplication(signature),
		fWindow(NULL)
	{
		fWindow = new(std::nothrow) SurrogateDeskbarWindow(screenIndex);
		if (fWindow != NULL)
			fWindow->Show();
	}

	virtual void MessageReceived(BMessage* message)
	{
		// Multi-GPU: a message sent to this app's own signature (eg. the
		// real Deskbar forwarding a Ctrl+Tab 'TASK' request, see
		// BarApp.cpp's own 'TASK' handler) reaches BApplication's
		// handler, not the window directly -- forward the one the
		// window actually needs to react to.
		if ((message->what == 'TASK' || message->what == kMsgShowDeskbarConfig
				|| message->what == kMsgSpielBarLiteQuit)
			&& fWindow != NULL) {
			BMessenger(fWindow).SendMessage(message);
			return;
		}

		BApplication::MessageReceived(message);
	}

private:
	SurrogateDeskbarWindow* fWindow;
};


static void
run_coordinator()
{
	BMessenger appServer("application/x-vnd.haiku-app_server");
	if (!appServer.IsValid())
		return;

	BMessage request('aord');
	BMessage reply;
	if (appServer.SendMessage(&request, &reply) != B_OK)
		return;

	int32 index;
	for (int32 i = 0; reply.FindInt32("index", i, &index) == B_OK; i++) {
		if (i == 0) {
			// Multi-GPU: ActiveGpuScreens() (what 'aord' reports) always
			// returns the primary first -- it already has the real
			// Deskbar, so it gets no surrogate.
			continue;
		}

		BString arg;
		arg << "--gpu=" << index;
		const char* args[] = { arg.String() };
		be_roster->Launch(kBaseSignature, 1, args);
	}
}


int
main(int argc, char** argv)
{
	int32 screenIndex = -1;
	for (int i = 1; i < argc; i++) {
		if (strncmp(argv[i], "--gpu=", 6) == 0) {
			screenIndex = atol(argv[i] + 6);
			break;
		}
	}

	if (screenIndex < 0) {
		run_coordinator();
		return 0;
	}

	// Multi-GPU: a distinct runtime signature per GPU instance, so the
	// registrar never treats a second instance as "this app is already
	// running".
	BString signature(kBaseSignature);
	signature << "-gpu" << screenIndex;

	SurrogateDeskbarApp app(signature.String(), screenIndex);
	app.Run();
	return 0;
}
