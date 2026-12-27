/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include "AddPasswordWindow.h"
#include <TextControl.h>
#include <StringView.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <KeyStore.h>
#include <Key.h>
#include <Alert.h>
#include <Catalog.h>
#include <Message.h>
#include <Messenger.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AddPasswordWindow"

static const uint32 MSG_SET_UNLOCK_KEY      = 'SUKY';
static const uint32 MSG_CANCEL_ADD          = 'ADDC';
static const uint32 MSG_TOGGLE_PASSWORD     = 'TGPW';
static const uint32 MSG_TOGGLE_CONFIRM      = 'TGCW';

// Must match KeyStoreWindow's MSG_KEYRING_SELECTED: reusing it tells the
// parent window to refresh the key list for the keyring that is already
// selected there, without exposing any of its private refresh methods.
static const uint32 MSG_KEYRING_SELECTED = 'KSEL';

AddPasswordWindow::AddPasswordWindow(BWindow* parent, const char* keyringArg,
    const char* keyringDisplayName)
    :
    BWindow(BRect(150, 150, 520, 320), B_TRANSLATE("Set Keyring Password"),
        B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS),
    fParent(parent),
    fKeyringArg(keyringArg)
{
    BString targetText;
    targetText.SetToFormat(B_TRANSLATE("Set the unlock password of the \"%s\" "
        "keyring. This is what makes \"Lock Keyring\" actually stick:"),
        keyringDisplayName);
    BStringView* targetView = new BStringView("target", targetText.String());

    fPasswordControl = new BTextControl("password",
        B_TRANSLATE("Password:"), "", nullptr);
    fPasswordControl->Mask(true);
    fTogglePasswordButton = new BButton("toggle_password", B_TRANSLATE("Show"),
        new BMessage(MSG_TOGGLE_PASSWORD));

    fConfirmControl = new BTextControl("confirm",
        B_TRANSLATE("Confirm password:"), "", nullptr);
    fConfirmControl->Mask(true);
    fToggleConfirmButton = new BButton("toggle_confirm", B_TRANSLATE("Show"),
        new BMessage(MSG_TOGGLE_CONFIRM));

    fSetButton = new BButton("set", B_TRANSLATE("Set"), new BMessage(MSG_SET_UNLOCK_KEY));
    fCancelButton = new BButton("cancel", B_TRANSLATE("Cancel"), new BMessage(MSG_CANCEL_ADD));

    BLayoutBuilder::Group<>(this, B_VERTICAL, 10)
        .SetInsets(15)
        .Add(targetView)
        .AddGroup(B_HORIZONTAL, 10)
            .Add(fPasswordControl)
            .Add(fTogglePasswordButton)
        .End()
        .AddGroup(B_HORIZONTAL, 10)
            .Add(fConfirmControl)
            .Add(fToggleConfirmButton)
        .End()
        .AddGroup(B_HORIZONTAL, 10)
            .AddGlue()
            .Add(fCancelButton)
            .Add(fSetButton)
        .End()
    .End();

    fPasswordControl->MakeFocus(true);
}

AddPasswordWindow::~AddPasswordWindow()
{
}

void AddPasswordWindow::MessageReceived(BMessage* msg)
{
    switch (msg->what) {
        case MSG_SET_UNLOCK_KEY:
            _OnSetUnlockKey();
            break;
        case MSG_CANCEL_ADD:
            PostMessage(B_QUIT_REQUESTED);
            break;
        case MSG_TOGGLE_PASSWORD:
            _ToggleMask(fPasswordControl, fTogglePasswordButton);
            break;
        case MSG_TOGGLE_CONFIRM:
            _ToggleMask(fConfirmControl, fToggleConfirmButton);
            break;
        default:
            BWindow::MessageReceived(msg);
            break;
    }
}

void AddPasswordWindow::_ToggleMask(BTextControl* control, BButton* toggleButton)
{
    bool masked = control->IsMasked();
    control->Mask(!masked);
    toggleButton->SetLabel(masked ? B_TRANSLATE("Hide") : B_TRANSLATE("Show"));
}

void AddPasswordWindow::_OnSetUnlockKey()
{
    BString password = fPasswordControl->Text();
    BString confirm = fConfirmControl->Text();

    if (password.IsEmpty()) {
        BAlert* alert = new BAlert(B_TRANSLATE("Error"),
            B_TRANSLATE("Password cannot be empty!"), B_TRANSLATE("OK"));
        alert->Go();
        return;
    }

    if (password != confirm) {
        BAlert* alert = new BAlert(B_TRANSLATE("Error"),
            B_TRANSLATE("Passwords do not match!"), B_TRANSLATE("OK"));
        alert->Go();
        return;
    }

    BKeyStore store;
    // No identifier: this key *is* the keyring's unlock key, not a stored
    // credential, same as the CLI's `keystore key set <keyring> <password>`.
    BPasswordKey key(password.String(), B_KEY_PURPOSE_KEYRING, NULL);

    status_t err = store.SetUnlockKey(fKeyringArg.String(), key);
    if (err == B_OK) {
        BMessenger(fParent).SendMessage(MSG_KEYRING_SELECTED);

        BAlert* alert = new BAlert(B_TRANSLATE("Success"),
            B_TRANSLATE("Keyring password set successfully."), B_TRANSLATE("OK"));
        alert->Go();
        PostMessage(B_QUIT_REQUESTED);
    } else {
        BString errorMsg;
        errorMsg.SetToFormat(B_TRANSLATE("Failed to set keyring password: %s"),
            strerror(err));
        BAlert* alert = new BAlert(B_TRANSLATE("Error"), errorMsg.String(), B_TRANSLATE("OK"));
        alert->Go();
    }
}
