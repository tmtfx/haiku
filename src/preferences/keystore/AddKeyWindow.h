/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef ADD_KEY_WINDOW_H
#define ADD_KEY_WINDOW_H

#include <Window.h>
#include <String.h>

class BTextControl;
class BButton;

// Adds a stored password credential (identifier + secret) to a keyring,
// i.e. `keystore add password [to <keyring>] <identifier>
// [<secondaryIdentifier>] <password>`. Not to be confused with
// AddPasswordWindow, which sets the keyring's own unlock/lock password.
class AddKeyWindow : public BWindow {
public:
    AddKeyWindow(BWindow* parent, const char* keyringArg,
        const char* keyringDisplayName);
    virtual ~AddKeyWindow();

    virtual void MessageReceived(BMessage* msg);

private:
    void _OnAdd();
    void _ToggleMask(BTextControl* control, BButton* toggleButton);

    BTextControl* fIdentifierControl;
    BTextControl* fSecondaryIdControl;
    BTextControl* fPasswordControl;
    BButton*      fTogglePasswordButton;
    BTextControl* fConfirmControl;
    BButton*      fToggleConfirmButton;
    BButton*      fAddButton;
    BButton*      fCancelButton;
    BWindow*      fParent;
    BString       fKeyringArg;
};

#endif // ADD_KEY_WINDOW_H
