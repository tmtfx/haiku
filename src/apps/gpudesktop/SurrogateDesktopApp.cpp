/*
 * Multi-GPU: entry point for the surrogate Desktop app -- see
 * MULTIGPU_PLAN.md's "Phase 2 -- surrogate Desktop app".
 *
 * One binary, two roles, chosen by argv:
 *
 *   - no "--gpu=" argument (how the boot launch job runs it): the
 *     "coordinator" role. Asks app_server which GPUs are actually active
 *     right now ('aord'), skips the first one (always the primary --
 *     ActiveGpuScreens() returns it first by construction, and it
 *     already has the real Tracker desktop), and launches one more
 *     instance of this same binary per remaining active GPU, each with
 *     "--gpu=<screen index>". Does not construct a BApplication itself --
 *     it has nothing to render and simply exits once it's done launching.
 *
 *   - "--gpu=<N>" (what the coordinator launches): the real surrogate
 *     role. Constructs a BApplication under a signature unique to this
 *     GPU (so multiple instances can coexist without colliding as "the
 *     same app already running") and shows a SurrogateDesktopWindow for
 *     screen index N.
 *
 * Deliberately not re-triggered on live GPU reconfiguration (EDID load/
 * unset, GPU order change) -- matches this project's existing "takes
 * effect after a restart, not live" scope for that class of change.
 */

#include <new>

#include <Application.h>
#include <Message.h>
#include <Messenger.h>
#include <Roster.h>
#include <String.h>

#include <be_apps/Tracker/Background.h>

#include <stdlib.h>
#include <string.h>

#include "SurrogateDesktopWindow.h"


static const char* kBaseSignature = "application/x-vnd.Haiku-GPUDesktop";


class SurrogateDesktopApp : public BApplication {
public:
	SurrogateDesktopApp(const char* signature, int32 screenIndex)
		:
		BApplication(signature),
		fWindow(NULL)
	{
		fWindow = new(std::nothrow) SurrogateDesktopWindow(screenIndex);
		if (fWindow != NULL)
			fWindow->Show();
	}

	virtual void MessageReceived(BMessage* message)
	{
		// Multi-GPU: a message sent to this app's own signature (eg. by
		// the Backgrounds preflet's per-GPU tab) reaches BApplication's
		// handler, not the window directly -- forward the ones the
		// window actually needs to react to.
		if ((message->what == B_RESTORE_BACKGROUND_IMAGE
				|| message->what == kSetBackgroundImage)
			&& fWindow != NULL) {
			BMessenger(fWindow).SendMessage(message);
			return;
		}

		BApplication::MessageReceived(message);
	}

private:
	SurrogateDesktopWindow* fWindow;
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
			// returns the primary first -- it already runs the real
			// Tracker/Deskbar desktop, so it gets no surrogate.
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
	// running" -- BApplication's signature is a plain runtime
	// constructor argument, only loosely checked against the one
	// embedded in this executable's own resources.
	BString signature(kBaseSignature);
	signature << "-gpu" << screenIndex;

	SurrogateDesktopApp app(signature.String(), screenIndex);
	app.Run();
	return 0;
}
