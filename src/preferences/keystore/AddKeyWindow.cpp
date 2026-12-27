/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include "AddKeyWindow.h"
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
#define B_TRANSLATION_CONTEXT "AddKeyWindow"

static const uint32 MSG_ADD_KEY             = 'ADDK';
static const uint32 MSG_CANCEL_ADD          = 'ADKC';
static const uint32 MSG_TOGGLE_PASSWORD     = 'TGPW';
static const uint32 MSG_TOGGLE_CONFIRM      = 'TGCW';

// Must match KeyStoreWindow's MSG_KEYRING_SELECTED: reusing it tells the
// parent window to refresh the key list for the keyring that is already
// selected there, without exposing any of its private refresh methods.
static const uint32 MSG_KEYRING_SELECTED = 'KSEL';

AddKeyWindow::AddKeyWindow(BWindow* parent, const char* keyringArg,
    const char* keyringDisplayName)
    :
    BWindow(BRect(150, 150, 520, 370), B_TRANSLATE("Add Key"),
        B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS),
    fParent(parent),
    fKeyringArg(keyringArg)
{
    BString targetText;
    targetText.SetToFormat(B_TRANSLATE("Add a new password to the \"%s\" keyring:"),
        keyringDisplayName);
    BStringView* targetView = new BStringView("target", targetText.String());

    fIdentifierControl = new BTextControl("identifier",
        B_TRANSLATE("Identifier:"), "", nullptr);
    fSecondaryIdControl = new BTextControl("secondary_id",
        B_TRANSLATE("Secondary identifier (optional):"), "", nullptr);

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

    fAddButton = new BButton("add", B_TRANSLATE("Add"), new BMessage(MSG_ADD_KEY));
    fCancelButton = new BButton("cancel", B_TRANSLATE("Cancel"), new BMessage(MSG_CANCEL_ADD));

    BLayoutBuilder::Group<>(this, B_VERTICAL, 10)
        .SetInsets(15)
        .Add(targetView)
        .Add(fIdentifierControl)
        .Add(fSecondaryIdControl)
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
            .Add(fAddButton)
        .End()
    .End();

    fIdentifierControl->MakeFocus(true);
}

AddKeyWindow::~AddKeyWindow()
{
}

void AddKeyWindow::MessageReceived(BMessage* msg)
{
    switch (msg->what) {
        case MSG_ADD_KEY:
            _OnAdd();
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

void AddKeyWindow::_ToggleMask(BTextControl* control, BButton* toggleButton)
{
    bool masked = control->IsMasked();
    control->Mask(!masked);
    toggleButton->SetLabel(masked ? B_TRANSLATE("Hide") : B_TRANSLATE("Show"));
}

void AddKeyWindow::_OnAdd()
{
    BString identifier = fIdentifierControl->Text();
    BString secondaryId = fSecondaryIdControl->Text();
    BString password = fPasswordControl->Text();
    BString confirm = fConfirmControl->Text();

    if (identifier.IsEmpty()) {
        BAlert* alert = new BAlert(B_TRANSLATE("Error"),
            B_TRANSLATE("Identifier cannot be empty!"), B_TRANSLATE("OK"));
        alert->Go();
        return;
    }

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
    BPasswordKey key(password.String(), B_KEY_PURPOSE_GENERIC,
        identifier.String(), secondaryId.IsEmpty() ? NULL : secondaryId.String());

    status_t err = store.AddKey(fKeyringArg.String(), key);
    if (err == B_OK) {
        BMessenger(fParent).SendMessage(MSG_KEYRING_SELECTED);

        BAlert* alert = new BAlert(B_TRANSLATE("Success"),
            B_TRANSLATE("Password added successfully."), B_TRANSLATE("OK"));
        alert->Go();
        PostMessage(B_QUIT_REQUESTED);
    } else if (err == B_NAME_IN_USE) {
        BAlert* alert = new BAlert(B_TRANSLATE("Error"),
            B_TRANSLATE("A password with this identifier (and secondary "
                "identifier, if any) already exists in this keyring. "
                "Remove it first if you want to replace it."),
            B_TRANSLATE("OK"));
        alert->Go();
    } else {
        BString errorMsg;
        errorMsg.SetToFormat(B_TRANSLATE("Failed to add password: %s"), strerror(err));
        BAlert* alert = new BAlert(B_TRANSLATE("Error"), errorMsg.String(), B_TRANSLATE("OK"));
        alert->Go();
    }
}
