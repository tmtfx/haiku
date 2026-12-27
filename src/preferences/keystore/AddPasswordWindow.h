/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#ifndef ADD_PASSWORD_WINDOW_H
#define ADD_PASSWORD_WINDOW_H

#include <Window.h>
#include <String.h>

class BTextControl;
class BButton;

// Sets (establishes) the unlock/lock password of a keyring, i.e. the
// equivalent of `keystore key set <keyring> <password>`. This is what
// BKeyStore::IsKeyringUnlocked()/LockKeyring() rely on: a keyring with no
// unlock key auto-reopens itself as soon as its content is touched again.
class AddPasswordWindow : public BWindow {
public:
    AddPasswordWindow(BWindow* parent, const char* keyringArg,
        const char* keyringDisplayName);
    virtual ~AddPasswordWindow();

    virtual void MessageReceived(BMessage* msg);

private:
    void _OnSetUnlockKey();
    void _ToggleMask(BTextControl* control, BButton* toggleButton);

    BTextControl* fPasswordControl;
    BButton*      fTogglePasswordButton;
    BTextControl* fConfirmControl;
    BButton*      fToggleConfirmButton;
    BButton*      fSetButton;
    BButton*      fCancelButton;
    BWindow*      fParent;
    BString       fKeyringArg;
};

#endif // ADD_PASSWORD_WINDOW_H
