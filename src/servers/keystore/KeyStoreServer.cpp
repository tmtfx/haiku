/*
 * Copyright 2012, Michael Lotz, mmlr@mlotz.ch. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


#include "KeyStoreServer.h"

#include "AppAccessRequestWindow.h"
#include "KeyRequestWindow.h"
#include "MasterPasswordRequestWindow.h"
#include "Keyring.h"

#include <KeyStoreDefs.h>

#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Messenger.h>
#include <Path.h>
#include <Roster.h>
#include <String.h>
#include <Volume.h>
#include <VolumeRoster.h>

#include "../fingerprint/defs.h"

#include <new>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <cstring>

#include <crypto/BCrypto.h>
#include <crypto/BCryptoDefs.h>
#include <crypto/BCryptoEngineSettings.h>

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/err.h>
#include <openssl/x509.h>

#include <fs_attr.h>


using namespace BPrivate;


static const char* kMasterKeyringName = "Master";
static const char* kKeyringKeysIdentifier = "Keyrings";

static const uint32 kKeyStoreFormatVersion = 1;

static const uint32 kFlagGetKey						= 0x0001;
static const uint32 kFlagEnumerateKeys				= 0x0002;
static const uint32 kFlagAddKey						= 0x0004;
static const uint32 kFlagRemoveKey					= 0x0008;
static const uint32 kFlagAddKeyring					= 0x0010;
static const uint32 kFlagRemoveKeyring				= 0x0020;
static const uint32 kFlagEnumerateKeyrings			= 0x0040;
static const uint32 kFlagSetUnlockKey				= 0x0080;
static const uint32 kFlagRemoveUnlockKey			= 0x0100;
static const uint32 kFlagAddKeyringsToMaster		= 0x0200;
static const uint32 kFlagRemoveKeyringsFromMaster	= 0x0400;
static const uint32 kFlagEnumerateMasterKeyrings	= 0x0800;
static const uint32 kFlagQueryLockState				= 0x1000;
static const uint32 kFlagLockKeyring				= 0x2000;
static const uint32 kFlagEnumerateApplications		= 0x4000;
static const uint32 kFlagRemoveApplications			= 0x8000;
static const uint32 kFlagFingerprintUnlock			= 0x10000;
static const uint32 kFlagForgetPassword				= 0x20000;

static const uint32 kDefaultAppFlags = kFlagGetKey | kFlagEnumerateKeys
	| kFlagAddKey | kFlagRemoveKey | kFlagAddKeyring | kFlagRemoveKeyring
	| kFlagEnumerateKeyrings | kFlagSetUnlockKey | kFlagRemoveUnlockKey
	| kFlagAddKeyringsToMaster | kFlagRemoveKeyringsFromMaster
	| kFlagEnumerateMasterKeyrings | kFlagQueryLockState | kFlagLockKeyring
	| kFlagEnumerateApplications | kFlagRemoveApplications;


// TODO RIMUOVERE FINITO IL DEBUG
#include <iomanip>
#include <sstream>

// Helper interno per stampare i buffer in esadecimale nei log
/*
static std::string _BufToHex(const uint8_t* buf, size_t len) {
	std::ostringstream ss;
	for (size_t i = 0; i < len; ++i)
		ss << std::hex << std::setw(2) << std::setfill('0') << (int)buf[i];
	return ss.str();
}*/

bool EnableLogDebug = false;


static void LogDebug(const char* format, ...) {
	if (EnableLogDebug){
		FILE* f = fopen("/boot/home/keystore_debug.log", "a");
		if (f == NULL) return;
		va_list args;
		va_start(args, format);
		vfprintf(f, format, args);
		va_end(args);
		fclose(f);
	}
}
// ********************************

KeyStoreServer::KeyStoreServer()
	:
	BApplication(kKeyStoreServerSignature),
	fMasterKeyring(NULL),
	fKeyrings(20),
	fHasSessionPassword(false),
	fSessionPasswordValidated(false)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;

	BDirectory settingsDir(path.Path());
	path.Append("system");
	if (!settingsDir.Contains(path.Path()))
		settingsDir.CreateDirectory(path.Path(), NULL);

	settingsDir.SetTo(path.Path());
	path.Append("keystore");
	if (!settingsDir.Contains(path.Path()))
		settingsDir.CreateDirectory(path.Path(), NULL);

	settingsDir.SetTo(path.Path());
	path.Append("keystore_database");

	fKeyStoreFile.SetTo(path.Path(), B_READ_WRITE
		| (settingsDir.Contains(path.Path()) ? 0 : B_CREATE_FILE));

	_ReadKeyStoreDatabase();

	if (fMasterKeyring == NULL) {
		fMasterKeyring = new(std::nothrow) Keyring(kMasterKeyringName);
		fKeyrings.BinaryInsert(fMasterKeyring, &Keyring::Compare);
	}
}


KeyStoreServer::~KeyStoreServer()
{
}


void
KeyStoreServer::MessageReceived(BMessage* message)
{
	BMessage reply;
	status_t result = B_UNSUPPORTED;
	app_info callingAppInfo;

	uint32 accessFlags = _AccessFlagsFor(message->what);
	if (accessFlags == 0)
		message->what = 0;

	if (message->what != 0) {
		result = _ResolveCallingApp(*message, callingAppInfo);
		if (result != B_OK)
			message->what = 0;
	}

	// Resolve the keyring for the relevant messages.
	Keyring* keyring = NULL;
	switch (message->what) {
		case KEY_STORE_GET_KEY:
		case KEY_STORE_GET_NEXT_KEY:
		case KEY_STORE_ADD_KEY:
		case KEY_STORE_REMOVE_KEY:
		case KEY_STORE_IS_KEYRING_UNLOCKED:
		case KEY_STORE_LOCK_KEYRING:
		case KEY_STORE_SET_UNLOCK_KEY:
		case KEY_STORE_REMOVE_UNLOCK_KEY:
		case KEY_STORE_ADD_KEYRING_TO_MASTER:
		case KEY_STORE_REMOVE_KEYRING_FROM_MASTER:
		case KEY_STORE_GET_NEXT_APPLICATION:
		case KEY_STORE_REMOVE_APPLICATION:
		case KEY_STORE_GET_ENCRYPTED_KEY:
		case KEY_STORE_ADD_ENCRYPTED_KEY:
		{
			BString keyringName;
			if (message->FindString("keyring", &keyringName) != B_OK)
				keyringName = "";

			keyring = _FindKeyring(keyringName);
			if (keyring == NULL) {
				result = B_BAD_VALUE;
				message->what = 0;
					// So that we don't do anything in the second switch.
				break;
			}

			switch (message->what) {
				case KEY_STORE_GET_KEY:
				case KEY_STORE_GET_NEXT_KEY:
				case KEY_STORE_ADD_KEY:
				case KEY_STORE_REMOVE_KEY:
				case KEY_STORE_SET_UNLOCK_KEY:
				case KEY_STORE_REMOVE_UNLOCK_KEY:
				case KEY_STORE_ADD_KEYRING_TO_MASTER:
				case KEY_STORE_GET_NEXT_APPLICATION:
				case KEY_STORE_REMOVE_APPLICATION:
				case KEY_STORE_GET_ENCRYPTED_KEY:
				case KEY_STORE_ADD_ENCRYPTED_KEY:
				{
					// These need keyring access to do anything.
					while (!keyring->IsUnlocked()) {
						status_t unlockResult = _UnlockKeyring(*keyring);
						if (unlockResult != B_OK) {
							result = unlockResult;
							message->what = 0;
							break;
						}
					}

					status_t validateResult = _ValidateAppAccess(*keyring,
						callingAppInfo, accessFlags);
					if (validateResult != B_OK) {
						result = validateResult;
						message->what = 0;
						break;
					}

					break;
				}
			}

			break;
		}
	}

	switch (message->what) {
		case KEY_STORE_GET_KEY:
		{
			BString identifier;
			if (message->FindString("identifier", &identifier) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			bool secondaryIdentifierOptional;
			if (message->FindBool("secondaryIdentifierOptional",
					&secondaryIdentifierOptional) != B_OK) {
				secondaryIdentifierOptional = false;
			}

			BString secondaryIdentifier;
			if (message->FindString("secondaryIdentifier",
					&secondaryIdentifier) != B_OK) {
				secondaryIdentifier = "";
				secondaryIdentifierOptional = true;
			}

			BMessage keyMessage;
			result = keyring->FindKey(identifier, secondaryIdentifier,
				secondaryIdentifierOptional, &keyMessage);
			if (result == B_OK)
				reply.AddMessage("key", &keyMessage);

			break;
		}

		case KEY_STORE_GET_NEXT_KEY:
		{
			BKeyType type;
			BKeyPurpose purpose;
			uint32 cookie;
			if (message->FindUInt32("type", (uint32*)&type) != B_OK
				|| message->FindUInt32("purpose", (uint32*)&purpose) != B_OK
				|| message->FindUInt32("cookie", &cookie) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			BMessage keyMessage;
			result = keyring->FindKey(type, purpose, cookie, keyMessage);
			if (result == B_OK) {
				cookie++;
				reply.AddUInt32("cookie", cookie);
				reply.AddMessage("key", &keyMessage);
			}

			break;
		}

		case KEY_STORE_ADD_KEY:
		{
			BMessage keyMessage;
			BString identifier;
			if (message->FindMessage("key", &keyMessage) != B_OK
				|| keyMessage.FindString("identifier", &identifier) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			BString secondaryIdentifier;
			if (keyMessage.FindString("secondaryIdentifier",
					&secondaryIdentifier) != B_OK) {
				secondaryIdentifier = "";
			}

			result = keyring->AddKey(identifier, secondaryIdentifier, keyMessage);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_REMOVE_KEY:
		{
			BMessage keyMessage;
			BString identifier;
			if (message->FindMessage("key", &keyMessage) != B_OK
				|| keyMessage.FindString("identifier", &identifier) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			result = keyring->RemoveKey(identifier, keyMessage);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_ADD_KEYRING:
		{
			BMessage keyMessage;
			BString keyring;
			if (message->FindString("keyring", &keyring) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			result = _AddKeyring(keyring);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_REMOVE_KEYRING:
		{
			BString keyringName;
			if (message->FindString("keyring", &keyringName) != B_OK)
				keyringName = "";

			result = _RemoveKeyring(keyringName);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_GET_NEXT_KEYRING:
		{
			uint32 cookie;
			if (message->FindUInt32("cookie", &cookie) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			keyring = fKeyrings.ItemAt(cookie);
			if (keyring == NULL) {
				result = B_ENTRY_NOT_FOUND;
				break;
			}

			cookie++;
			reply.AddUInt32("cookie", cookie);
			reply.AddString("keyring", keyring->Name());
			result = B_OK;
			break;
		}

		case KEY_STORE_IS_KEYRING_UNLOCKED:
		{
			reply.AddBool("unlocked", keyring->IsUnlocked());
			result = B_OK;
			break;
		}

		case KEY_STORE_LOCK_KEYRING:
		{
			keyring->Lock();
			result = B_OK;
			break;
		}

		case KEY_STORE_SET_UNLOCK_KEY:
		{
			BMessage keyMessage;
			if (message->FindMessage("key", &keyMessage) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			result = keyring->SetUnlockKey(keyMessage);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			// TODO: Update the key in the master if this keyring was added.
			break;
		}

		case KEY_STORE_REMOVE_UNLOCK_KEY:
		{
			result = keyring->RemoveUnlockKey();
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_ADD_KEYRING_TO_MASTER:
		case KEY_STORE_REMOVE_KEYRING_FROM_MASTER:
		{
			// We also need access to the master keyring.
			while (!fMasterKeyring->IsUnlocked()) {
				status_t unlockResult = _UnlockKeyring(*fMasterKeyring);
				if (unlockResult != B_OK) {
					result = unlockResult;
					message->what = 0;
					break;
				}
			}

			if (message->what == 0)
				break;

			BString secondaryIdentifier = keyring->Name();
			BMessage keyMessage = keyring->UnlockKey();
			keyMessage.RemoveName("identifier");
			keyMessage.AddString("identifier", kKeyringKeysIdentifier);
			keyMessage.RemoveName("secondaryIdentifier");
			keyMessage.AddString("secondaryIdentifier", secondaryIdentifier);

			switch (message->what) {
				case KEY_STORE_ADD_KEYRING_TO_MASTER:
					result = fMasterKeyring->AddKey(kKeyringKeysIdentifier,
						secondaryIdentifier, keyMessage);
					break;

				case KEY_STORE_REMOVE_KEYRING_FROM_MASTER:
					result = fMasterKeyring->RemoveKey(kKeyringKeysIdentifier,
						keyMessage);
					break;
			}

			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_GET_NEXT_APPLICATION:
		{
			uint32 cookie;
			if (message->FindUInt32("cookie", &cookie) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			BString signature;
			BString path;
			result = keyring->GetNextApplication(cookie, signature, path);
			if (result != B_OK)
				break;

			reply.AddUInt32("cookie", cookie);
			reply.AddString("signature", signature);
			reply.AddString("path", path);
			result = B_OK;
			break;
		}

		case KEY_STORE_REMOVE_APPLICATION:
		{
			const char* signature = NULL;
			const char* path = NULL;

			if (message->FindString("signature", &signature) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			if (message->FindString("path", &path) != B_OK)
				path = NULL;

			result = keyring->RemoveApplication(signature, path);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_GET_ENCRYPTED_KEY:
		{
			
			// Ensure we have the session password before decrypting.
			result = _GetOrAskSessionPassword();
			if (result != B_OK)
				break;

			BString identifier;
			if (message->FindString("identifier", &identifier) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			BString secondaryIdentifier;
			if (message->FindString("secondaryIdentifier",
					&secondaryIdentifier) != B_OK) {
				secondaryIdentifier = "";
			}

			BMessage keyMessage;
			result = keyring->FindKey(identifier, secondaryIdentifier, false,
				&keyMessage);
			if (result != B_OK)
				break;

			// Decrypt in-place before returning to caller.
			result = _DecryptKeyData(keyMessage);
			if (result == B_OK) {
				//fprintf(stderr,"decifratura andata a buon fine, rispondo al mittente\n");
				reply.AddMessage("key", &keyMessage);
			} else {
				fprintf(stderr, "decifratura fallita!!!\n");
			}

			break;
		}

		case KEY_STORE_ADD_ENCRYPTED_KEY:
		{
			// Ensure we have the session password before encrypting.
			result = _GetOrAskSessionPassword();
			if (result != B_OK)
				break;

			BMessage keyMessage;
			BString identifier;
			if (message->FindMessage("key", &keyMessage) != B_OK
					|| keyMessage.FindString("identifier", &identifier) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}
			
			BString secondaryIdentifier;
			if (keyMessage.FindString("secondaryIdentifier",
					&secondaryIdentifier) != B_OK) {
				secondaryIdentifier = "";
			}

			// Encrypt the key data with the session password.
			result = _EncryptKeyData(keyMessage);
			if (result != B_OK) {
				fprintf(stderr,"cifratura della chiave fallita\n");
				break;
			}

			result = keyring->AddKey(identifier, secondaryIdentifier, keyMessage);
			if (result == B_OK)
				_WriteKeyStoreDatabase();

			break;
		}

		case KEY_STORE_FORGET_PASSWORD:
		{
			// Clear the session password from memory.
			fSessionPassword.SetTo("");
			fHasSessionPassword = false;
			fSessionPasswordValidated = false;
			result = B_OK;
			break;
		}

		case KEY_STORE_ENABLE_FINGERPRINT_UNLOCK:
		{
			if (!fHasSessionPassword || !fSessionPasswordValidated) {
				result = _GetOrAskSessionPassword();
				if (result != B_OK)
					break;
			}

			int32 sequence[4];
			bool haveSequence = true;
			for (int32 i = 0; i < 4; i++) {
				if (message->FindInt32("sequence", i, &sequence[i]) != B_OK) {
					haveSequence = false;
					break;
				}
			}

			int32 stickDevice;
			if (!haveSequence
				|| message->FindInt32("device", &stickDevice) != B_OK) {
				result = B_BAD_VALUE;
				break;
			}

			result = _EnableFingerprintUnlock(sequence, (dev_t)stickDevice);
			break;
		}

		case KEY_STORE_DISABLE_FINGERPRINT_UNLOCK:
		{
			result = _DisableFingerprintUnlock();
			break;
		}

		case KEY_STORE_LIST_REMOVABLE_VOLUMES:
		{
			result = _ListRemovableVolumes(reply);
			break;
		}

		case 0:
		{
			// Just the error case from above.
			break;
		}

		default:
		{
			printf("unknown message received: %" B_PRIu32 " \"%.4s\"\n",
				message->what, (const char*)&message->what);
			break;
		}
	}

	if (message->IsSourceWaiting()) {
		if (result == B_OK)
			reply.what = KEY_STORE_SUCCESS;
		else {
			reply.what = KEY_STORE_RESULT;
			reply.AddInt32("result", result);
		}

		message->SendReply(&reply);
	}
}


status_t
KeyStoreServer::_ReadKeyStoreDatabase()
{
	BMessage keystore;
	status_t result = keystore.Unflatten(&fKeyStoreFile);
	if (result != B_OK) {
		printf("failed to read keystore database\n");
		_WriteKeyStoreDatabase();
			// Reinitializes the database.
		return result;
	}

	int32 index = 0;
	BMessage keyringData;
	while (keystore.FindMessage("keyrings", index++, &keyringData) == B_OK) {
		Keyring* keyring = new(std::nothrow) Keyring();
		if (keyring == NULL) {
			printf("no memory for allocating keyring\n");
			break;
		}

		status_t result = keyring->ReadFromMessage(keyringData);
		if (result != B_OK) {
			printf("failed to read keyring from data\n");
			delete keyring;
			continue;
		}

		if (strcmp(keyring->Name(), kMasterKeyringName) == 0)
			fMasterKeyring = keyring;

		fKeyrings.BinaryInsert(keyring, &Keyring::Compare);
	}

	return B_OK;
}


status_t
KeyStoreServer::_WriteKeyStoreDatabase()
{
	BMessage keystore;
	keystore.AddUInt32("format", kKeyStoreFormatVersion);

	for (int32 i = 0; i < fKeyrings.CountItems(); i++) {
		Keyring* keyring = fKeyrings.ItemAt(i);
		if (keyring == NULL)
			continue;

		BMessage keyringData;
		status_t result = keyring->WriteToMessage(keyringData);
		if (result != B_OK)
			return result;

		keystore.AddMessage("keyrings", &keyringData);
	}

	fKeyStoreFile.SetSize(0);
	fKeyStoreFile.Seek(0, SEEK_SET);
	return keystore.Flatten(&fKeyStoreFile);
}


uint32
KeyStoreServer::_AccessFlagsFor(uint32 command) const
{
	switch (command) {
		case KEY_STORE_GET_KEY:
		case KEY_STORE_GET_ENCRYPTED_KEY:
			return kFlagGetKey;
		case KEY_STORE_GET_NEXT_KEY:
			return kFlagEnumerateKeys;
		case KEY_STORE_ADD_KEY:
		case KEY_STORE_ADD_ENCRYPTED_KEY:
			return kFlagAddKey;
		case KEY_STORE_REMOVE_KEY:
			return kFlagRemoveKey;
		case KEY_STORE_ADD_KEYRING:
			return kFlagAddKeyring;
		case KEY_STORE_REMOVE_KEYRING:
			return kFlagRemoveKeyring;
		case KEY_STORE_GET_NEXT_KEYRING:
			return kFlagEnumerateKeyrings;
		case KEY_STORE_SET_UNLOCK_KEY:
			return kFlagSetUnlockKey;
		case KEY_STORE_REMOVE_UNLOCK_KEY:
			return kFlagRemoveUnlockKey;
		case KEY_STORE_ADD_KEYRING_TO_MASTER:
			return kFlagAddKeyringsToMaster;
		case KEY_STORE_REMOVE_KEYRING_FROM_MASTER:
			return kFlagRemoveKeyringsFromMaster;
		case KEY_STORE_GET_NEXT_MASTER_KEYRING:
			return kFlagEnumerateMasterKeyrings;
		case KEY_STORE_IS_KEYRING_UNLOCKED:
			return kFlagQueryLockState;
		case KEY_STORE_LOCK_KEYRING:
			return kFlagLockKeyring;
		case KEY_STORE_GET_NEXT_APPLICATION:
			return kFlagEnumerateApplications;
		case KEY_STORE_REMOVE_APPLICATION:
			return kFlagRemoveApplications;
		case KEY_STORE_ENABLE_FINGERPRINT_UNLOCK:
		case KEY_STORE_DISABLE_FINGERPRINT_UNLOCK:
		case KEY_STORE_LIST_REMOVABLE_VOLUMES:
			return kFlagFingerprintUnlock;
		case KEY_STORE_FORGET_PASSWORD:
			return kFlagForgetPassword;
	}

	return 0;
}


const char*
KeyStoreServer::_AccessStringFor(uint32 accessFlag) const
{
	switch (accessFlag) {
		case kFlagGetKey:
			return "Get keys from the keyring.";
		case kFlagEnumerateKeys:
			return "Enumerate and get keys from the keyring.";
		case kFlagAddKey:
			return "Add keys to the keyring.";
		case kFlagRemoveKey:
			return "Remove keys from the keyring.";
		case kFlagAddKeyring:
			return "Add new keyrings.";
		case kFlagRemoveKeyring:
			return "Remove keyrings.";
		case kFlagEnumerateKeyrings:
			return "Enumerate the available keyrings.";
		case kFlagSetUnlockKey:
			return "Set the unlock key of the keyring.";
		case kFlagRemoveUnlockKey:
			return "Remove the unlock key of the keyring.";
		case kFlagAddKeyringsToMaster:
			return "Add the keyring key to the master keyring.";
		case kFlagRemoveKeyringsFromMaster:
			return "Remove the keyring key from the master keyring.";
		case kFlagEnumerateMasterKeyrings:
			return "Enumerate keyrings added to the master keyring.";
		case kFlagQueryLockState:
			return "Query the lock state of the keyring.";
		case kFlagLockKeyring:
			return "Lock the keyring.";
		case kFlagEnumerateApplications:
			return "Enumerate the applications of the keyring.";
		case kFlagRemoveApplications:
			return "Remove applications from the keyring.";
	}

	return NULL;
}


status_t
KeyStoreServer::_ResolveCallingApp(const BMessage& message,
	app_info& callingAppInfo) const
{
	team_id callingTeam = message.ReturnAddress().Team();
	status_t result = be_roster->GetRunningAppInfo(callingTeam,
		&callingAppInfo);
	if (result != B_OK)
		return result;

	// Do some sanity checks.
	if (callingAppInfo.team != callingTeam)
		return B_ERROR;

	return B_OK;
}


status_t
KeyStoreServer::_ValidateAppAccess(Keyring& keyring, const app_info& appInfo,
	uint32 accessFlags)
{
	BMessage appMessage;
	BPath path(&appInfo.ref);
	status_t result = keyring.FindApplication(appInfo.signature,
		path.Path(), appMessage);
	if (result != B_OK && result != B_ENTRY_NOT_FOUND)
		return result;

	// TODO: Implement running image checksum mechanism.
	BString checksum = path.Path();

	bool appIsNew = false;
	bool appWasUpdated = false;
	uint32 appFlags = 0;
	BString appSum = "";
	if (result == B_OK) {
		if (appMessage.FindUInt32("flags", &appFlags) != B_OK
			|| appMessage.FindString("checksum", &appSum) != B_OK) {
			appIsNew = true;
			appFlags = 0;
		} else if (appSum != checksum) {
			appWasUpdated = true;
			appFlags = 0;
		}
	} else
		appIsNew = true;

	if ((accessFlags & appFlags) == accessFlags)
		return B_OK;

	const char* accessString = _AccessStringFor(accessFlags);
	bool allowAlways = false;
	result = _RequestAppAccess(keyring.Name(), appInfo.signature, path.Path(),
		accessString, appIsNew, appWasUpdated, accessFlags, allowAlways);
	if (result != B_OK || !allowAlways)
		return result;

	appMessage.MakeEmpty();
	appMessage.AddString("path", path.Path());
	appMessage.AddUInt32("flags", appFlags | accessFlags);
	appMessage.AddString("checksum", checksum);

	keyring.RemoveApplication(appInfo.signature, path.Path());
	if (keyring.AddApplication(appInfo.signature, appMessage) == B_OK)
		_WriteKeyStoreDatabase();

	return B_OK;
}


status_t
KeyStoreServer::_RequestAppAccess(const BString& keyringName,
	const char* signature, const char* path, const char* accessString,
	bool appIsNew, bool appWasUpdated, uint32 accessFlags, bool& allowAlways)
{
	AppAccessRequestWindow* requestWindow
		= new(std::nothrow) AppAccessRequestWindow(keyringName, signature, path,
			accessString, appIsNew, appWasUpdated);
	if (requestWindow == NULL)
		return B_NO_MEMORY;

	return requestWindow->RequestAppAccess(allowAlways);
}


Keyring*
KeyStoreServer::_FindKeyring(const BString& name)
{
	if (name.IsEmpty() || name == kMasterKeyringName)
		return fMasterKeyring;

	return fKeyrings.BinarySearchByKey(name, &Keyring::Compare);
}


status_t
KeyStoreServer::_AddKeyring(const BString& name)
{
	if (_FindKeyring(name) != NULL)
		return B_NAME_IN_USE;

	Keyring* keyring = new(std::nothrow) Keyring(name);
	if (keyring == NULL)
		return B_NO_MEMORY;

	if (!fKeyrings.BinaryInsert(keyring, &Keyring::Compare)) {
		delete keyring;
		return B_ERROR;
	}

	return B_OK;
}


status_t
KeyStoreServer::_RemoveKeyring(const BString& name)
{
	Keyring* keyring = _FindKeyring(name);
	if (keyring == NULL)
		return B_ENTRY_NOT_FOUND;

	if (keyring == fMasterKeyring) {
		// The master keyring can't be removed.
		return B_NOT_ALLOWED;
	}

	return fKeyrings.RemoveItem(keyring) ? B_OK : B_ERROR;
}


status_t
KeyStoreServer::_UnlockKeyring(Keyring& keyring)
{
	if (!keyring.HasUnlockKey())
		return keyring.Unlock(NULL);

	// If we are accessing a keyring that has been added to master access we
	// get the key from the master keyring and unlock with that.
	BMessage keyMessage;
	if (&keyring != fMasterKeyring && fMasterKeyring->IsUnlocked()) {
		if (fMasterKeyring->FindKey(kKeyringKeysIdentifier, keyring.Name(),
				false, &keyMessage) == B_OK) {
			// We found a key for this keyring, try to unlock with it.
			if (keyring.Unlock(&keyMessage) == B_OK)
				return B_OK;
		}
	}

	// No key, we need to request one from the user.
	status_t result = _RequestKey(keyring.Name(), keyMessage);
	if (result != B_OK)
		return result;

	return keyring.Unlock(&keyMessage);
}


status_t
KeyStoreServer::_RequestKey(const BString& keyringName, BMessage& keyMessage)
{
	KeyRequestWindow* requestWindow = new(std::nothrow) KeyRequestWindow();
	if (requestWindow == NULL)
		return B_NO_MEMORY;

	return requestWindow->RequestKey(keyringName, keyMessage);
}


// --- Session password + encrypted key helpers ---

static inline void
secure_memzero_server(void* p, size_t n)
{
	volatile unsigned char* cp = (volatile unsigned char*)p;
	while (n--) *cp++ = 0;
}
status_t
KeyStoreServer::_GetSalt(uint8* saltOut)
{
	BPath settingsDir;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsDir) != B_OK)
		return B_ERROR;

	BPath shadowPath(settingsDir.Path(), "shadow");
	BFile shadowFile(shadowPath.Path(), B_READ_ONLY);
	if (shadowFile.InitCheck() != B_OK)
		return shadowFile.InitCheck();

	BMessage shadowMsg;
	if (shadowMsg.Unflatten(&shadowFile) != B_OK)
		return B_ERROR;

	const void* shadowSalt = NULL;
	ssize_t saltLen = 0;
	if (shadowMsg.FindData("salt", B_RAW_TYPE, &shadowSalt, &saltLen) != B_OK || saltLen != 16) {
		return B_BAD_VALUE;
	}

	memcpy(saltOut, shadowSalt, 16);
	return B_OK;
}
status_t
KeyStoreServer::_GetHash(uint8* hashOut)
{
	BPath settingsDir;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsDir) != B_OK)
		return B_ERROR;

	BPath shadowPath(settingsDir.Path(), "shadow");
	BFile shadowFile(shadowPath.Path(), B_READ_ONLY);
	if (shadowFile.InitCheck() != B_OK)
		return shadowFile.InitCheck();

	BMessage shadowMsg;
	if (shadowMsg.Unflatten(&shadowFile) != B_OK)
		return B_ERROR;

	const void* shadowHash = NULL;
	ssize_t hashLen = 0;
	if (shadowMsg.FindData("hash", B_RAW_TYPE, &shadowHash, &hashLen) != B_OK || hashLen != 64) {
		return B_BAD_VALUE;
	}

	memcpy(hashOut, shadowHash, 64);
	return B_OK;
}
status_t
KeyStoreServer::_GetShadow(uint8* saltOut, uint8* hashOut)
{
	BPath settingsDir;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsDir) != B_OK)
		return B_ERROR;

	BPath shadowPath(settingsDir.Path(), "shadow");
	BFile shadowFile(shadowPath.Path(), B_READ_ONLY);
	if (shadowFile.InitCheck() != B_OK)
		return shadowFile.InitCheck();

	BMessage shadowMsg;
	if (shadowMsg.Unflatten(&shadowFile) != B_OK)
		return B_ERROR;

	const void* shadowSalt = NULL;
	ssize_t saltLen = 0;
	const void* shadowHash = NULL;
	ssize_t hashLen = 0;
	if (shadowMsg.FindData("hash", B_RAW_TYPE, &shadowHash, &hashLen) != B_OK || hashLen != 64) {
		return B_BAD_VALUE;
	}
	if (shadowMsg.FindData("salt", B_RAW_TYPE, &shadowSalt, &saltLen) != B_OK || saltLen != 16) {
		return B_BAD_VALUE;
	}

	memcpy(saltOut, shadowSalt, 16);
	memcpy(hashOut, shadowHash, 64);
	return B_OK;
}


static const uint8 kEmptyStringBlake2b64[64] = {
	0x0e, 0x57, 0x51, 0xc0, 0x26, 0xe5, 0x43, 0xb2,
	0xe8, 0xab, 0x2d, 0x12, 0xb1, 0x34, 0xd4, 0xfe,
	0x80, 0x6e, 0xc6, 0xb4, 0x16, 0x04, 0xfe, 0x6b,
	0x4e, 0xd9, 0x5b, 0xcf, 0x5f, 0x2e, 0x82, 0x51,
	0xb6, 0x37, 0xc3, 0x89, 0x82, 0xbf, 0xbf, 0x3f,
	0x07, 0x5d, 0x0f, 0x63, 0xb1, 0xb5, 0x96, 0xf4,
	0xd9, 0x30, 0xed, 0x9b, 0x95, 0x60, 0x11, 0xc2,
	0x30, 0xbd, 0xad, 0x69, 0x02, 0x9d, 0x65, 0x96
};

status_t
KeyStoreServer::_GetOrAskSessionPassword()
{
	//LogDebug("[DEBUG] Inizio _GetOrAskSessionPassword, fHasSessionPassword: %d\n", fHasSessionPassword);
	if (fHasSessionPassword && fSessionPasswordValidated)
		return B_OK;

	// Verifichiamo se l'utente ha configurato una password vuota all'installazione (oscuramento).
	// Se la password è vuota, l'hash memorizzato in shadow coincide con blake2b(salt).
	uint8 shadowSalt[16];
	uint8 shadowHash[64];
	
	if (_GetShadow(shadowSalt,shadowHash)!=B_OK) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] unable to extract salt and hash from shadow file.\n");
		else
			debug_printf("Keystore Server: unable to extract salt and hash from shadow file.\n");
	}
	char saltHex[33];
	for (int i = 0; i < 16; i++) sprintf(saltHex + i*2, "%02x", shadowSalt[i]);
	char hashHex[129];
	for (int i = 0; i < 64; i++) sprintf(hashHex + i*2, "%02x", shadowHash[i]);
	LogDebug("[DEBUG] shadow salt: %s\n", saltHex);
	LogDebug("[DEBUG] shadow hash: %s\n", hashHex);
	BCrypto crypto;
	if (crypto.InitCheck() == B_OK) {
		uint8 computedHash[64];
		if (crypto.Digest(B_CRYPTO_BLAKE2B, shadowSalt, 16, computedHash) == B_OK) {
			//char compHex[129];
			//for (int i = 0; i < 64; i++) sprintf(compHex + i*2, "%02x", computedHash[i]);
			//LogDebug("[DEBUG] computed hash: %s\n", compHex);
							
			if (memcmp(computedHash, shadowHash, 64) == 0) {
				LogDebug("[DEBUG] Match! Empty password detected. Setting fSessionPassword to \"\"\n");
				fSessionPassword = "";
				fHasSessionPassword = true;
				fSessionPasswordValidated = true;
				return B_OK;
			} else {
				LogDebug("[DEBUG] not an empty password hash.\n");
			}
		} else {
			if (EnableLogDebug)
				LogDebug("[DEBUG] BLAKE2B digest failed\n");
			else
				debug_printf("Keystore Server: BLAKE2B digest failed\n");
		}
	} else {
		if (EnableLogDebug)
			LogDebug("[DEBUG] BCrypto InitCheck failed\n");
		else
			debug_printf("Keystore Server: BCrypto InitCheck failed\n");
	}
	
	// Try fingerprint unlock before falling back to the typed-password
	// window. This never bypasses the shadow-hash check below - it only
	// supplies a candidate password string to it, exactly like a typed
	// one. See "Fase 1e (revisionata)" in the project plan for the full
	// security rationale: K lives only in fingerprint_server (gated on a
	// live, ordered 4-finger match), AES(K, password) lives only on a
	// user-chosen removable USB stick found via _FindFingerprintStick() -
	// never both on the same medium. If the stick isn't reachable right
	// now, this whole block is a no-op and falls straight through to the
	// password window below, silently, as decided with the user.
	BString fingerprintCandidate;
	bool haveFingerprintCandidate = false;
	{
		BPath markerPath;
		if (_FindFingerprintStick(markerPath) == B_OK) {
			BFile escrowFile(markerPath.Path(), B_READ_ONLY);
			if (escrowFile.InitCheck() == B_OK) {
				uint32 magic = 0;
				uint8 stickId[16];
				uint8 iv[16];
				uint32 cipherLen32 = 0;
				size_t off = 0;
				escrowFile.ReadAt(off, &magic, sizeof(magic));
				off += sizeof(magic);
				escrowFile.ReadAt(off, stickId, sizeof(stickId));
				off += sizeof(stickId);
				escrowFile.ReadAt(off, iv, sizeof(iv));
				off += sizeof(iv);
				escrowFile.ReadAt(off, &cipherLen32, sizeof(cipherLen32));
				off += sizeof(cipherLen32);

				if (magic == 0x4650574B /* 'FPWK' */ && cipherLen32 > 0
					&& cipherLen32 < 1024 * 1024) {
					uint8* cipher = new(std::nothrow) uint8[cipherLen32];
					if (cipher != NULL
						&& escrowFile.ReadAt(off, cipher, cipherLen32)
							== (ssize_t)cipherLen32) {
						BMessenger fpServer(FINGERPRINT_SERVER_SIGNATURE);
						BMessage verifyRequest(B_FP_SEQUENCE_VERIFY_START);
						BMessage verifyReply;
						status_t verifyStatus = fpServer.IsValid()
							? fpServer.SendMessage(&verifyRequest, &verifyReply)
							: B_NO_INIT;

						int32 verifyError = B_ERROR;
						verifyReply.FindInt32("error", &verifyError);

						if (verifyStatus == B_OK && verifyError == B_NO_INIT) {
							// fingerprint_server has no active sequence
							// escrow at all - most likely it got
							// invalidated there (e.g. a finger that was
							// part of the sequence got deleted). Our side
							// is now orphaned too: clean it up so the
							// preflet/next attempt doesn't keep finding a
							// stale, unusable marker.
							BEntry(markerPath.Path()).Remove();
							_ClearStickId();
						} else if (verifyStatus == B_OK && verifyError == B_OK) {
							BMessage escrowRequest(B_FP_GET_ESCROW);
							BMessage escrowReply;
							if (fpServer.SendMessage(&escrowRequest, &escrowReply)
									== B_OK) {
								int32 escrowError = B_ERROR;
								const uint8* key = NULL;
								ssize_t keyLen = 0;
								escrowReply.FindInt32("error", &escrowError);
								escrowReply.FindData("key", B_RAW_TYPE,
									(const void**)&key, &keyLen);

								if (escrowError == B_OK && keyLen == 32) {
									uint8 keyBuf[32];
									memcpy(keyBuf, key, 32);

									size_t plainBufSize = cipherLen32;
									uint8* plain = new(std::nothrow) uint8[plainBufSize];
									if (plain != NULL) {
#ifdef IS_PIRATI_BUILD
										bool useOpenSSL = bcrypto_runtime_use_openssl();
#else
										bool useOpenSSL = true;
#endif
										if (useOpenSSL) {
											EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
											int len = 0;
											int plainLen = 0;
											bool decryptOk = false;

											if (ctx != NULL
												&& EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, keyBuf, iv) == 1) {
												EVP_CIPHER_CTX_set_padding(ctx, 1);
												if (EVP_DecryptUpdate(ctx, plain, &len, cipher, (int)cipherLen32) == 1) {
													plainLen = len;
													if (EVP_DecryptFinal_ex(ctx, plain + len, &len) == 1) {
														plainLen += len;
														decryptOk = true;
													}
												}
											}

											if (ctx != NULL)
												EVP_CIPHER_CTX_free(ctx);

											secure_memzero_server(keyBuf, sizeof(keyBuf));

											if (decryptOk && plainLen >= 0) {
												fingerprintCandidate.SetTo((const char*)plain, plainLen);
												haveFingerprintCandidate = true;
											}
										}
#ifdef IS_PIRATI_BUILD
										else {
											// keystore.settings non chiede OpenSSL:
											// BCrypto e' il motore reale (stesso
											// algoritmo/padding gia' verificato
											// identico a OpenSSL byte-per-byte).
											BCrypto crypto;
											crypto.SetAlgorithm(B_CRYPTO_AES);
											crypto.SetMode(B_CRYPTO_MODE_CBC);
											crypto.SetPadding(true, B_CRYPTO_PKCS7);

											ssize_t plainLen = crypto.Decrypt(keyBuf,
												32, iv, sizeof(iv), cipher,
												cipherLen32, plain, plainBufSize);
											secure_memzero_server(keyBuf,
												sizeof(keyBuf));
											if (plainLen >= 0) {
												fingerprintCandidate.SetTo(
													(const char*)plain, plainLen);
												haveFingerprintCandidate = true;
											}
										}
#endif
										secure_memzero_server(plain, plainBufSize);
										delete[] plain;
									} else {
										secure_memzero_server(keyBuf, sizeof(keyBuf));
									}
								}
							}
						}
					}
					delete[] cipher;
				}
			}
		}
	}

	if (haveFingerprintCandidate) {
		const char* passw = fingerprintCandidate.String();
		size_t passLen = fingerprintCandidate.Length();
		size_t inputLen = passLen + 16;
		uint8* input = new(std::nothrow) uint8[inputLen];
		if (input != NULL) {
			memcpy(input, passw, passLen);
			memcpy(input + passLen, shadowSalt, 16);

			BCrypto fpCrypto;
			uint8 fpHash[64];
			bool matched = fpCrypto.InitCheck() == B_OK
				&& fpCrypto.Digest(B_CRYPTO_BLAKE2B, input, inputLen, fpHash)
					== B_OK
				&& memcmp(fpHash, shadowHash, 64) == 0;
			secure_memzero_server(input, inputLen);
			delete[] input;

			if (matched) {
				fSessionPassword = fingerprintCandidate;
				fHasSessionPassword = true;
				fSessionPasswordValidated = true;
				secure_memzero_server((void*)fingerprintCandidate.String(),
					fingerprintCandidate.Length());
				return B_OK;
			}
		}
		// Stale escrow (e.g. master password changed since enabling
		// fingerprint unlock) or decode failure - fall through to the
		// typed-password window below, same as if fingerprint unlock
		// had never been enabled.
	}

	MasterPasswordRequestWindow* window
		= new(std::nothrow) MasterPasswordRequestWindow();
	if (window == NULL) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] unable creating MasterPasswordRequestWindow\n");
		else
			debug_printf("Keystore Server: unable creating MasterPasswordRequestWindow\n");
		return B_NO_MEMORY;
	}
	
	BString password;
	status_t result = window->RequestPassword(password);
	if (result != B_OK) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] RequestPassword canceled or failed with code: %d\n", result);
		else
			debug_printf("Keystore Server: RequestPassword canceled or failed with code: %d\n", result);
		return result;
	}

	if (password.IsEmpty()) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] Empty password entered, but the saved hash is not that of an empty password.\n");
		else
			debug_printf("Keystore Server: Empty password entered, but the saved hash is not that of an empty password.\n");
		return B_BAD_VALUE;
	}
	
	fSessionPasswordValidated = false;
	// validazione password
	const char* passw = password.String();
	size_t passLen = strlen(passw);
	size_t inputLen = passLen + 16; //saltLen; saltLen è sempre 16
	uint8* input = new(std::nothrow) uint8[inputLen];
	if (input == NULL) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] Failed to allocate memory for the hashing buffer.\n");
		else
			debug_printf("Keystore Server: Failed to allocate memory for the hashing buffer.\n");
		return B_NO_MEMORY;
	}
	
	memcpy(input, passw, passLen);
	memcpy(input + passLen, shadowSalt, 16); //saltLen); saltLen è sempre 16
	
	/* ho già inizializzato crypto prima, proviamo a riusarlo?
	BCrypto crypto;
	status_t err = crypto.InitCheck();
	if (err != B_OK) {
		secure_memzero_server(input, inputLen);
		delete[] input;
		LogDebug("[DEBUG] BCrypto InitCheck fallito durante la validazione\n");
		return err;
	}*/

	uint8 hash[64];
	status_t err = crypto.Digest(B_CRYPTO_BLAKE2B, input, inputLen, hash);
	secure_memzero_server(input, inputLen);
	delete[] input; // Libera la memoria dinamica allocata

	if (err != B_OK) {
		if (EnableLogDebug)
			LogDebug("[DEBUG] Crypto Digest failed while validating\n");
		else
			debug_printf("[DEBUG] Crypto Digest failed while validating\n");
		return err;
	}

	// Logging esadecimale (facoltativo, con dimensione array corretta a 129)
	//char hashHex[129];
	//for (int i = 0; i < 64; i++) {
	//	sprintf(hashHex + i * 2, "%02x", hash[i]);
	//}
	//LogDebug("[DEBUG] Hash calcolato da input: %s\n", hashHex);
	
	// Confronto binario tra hash calcolato e shadowHash memorizzato
	if (memcmp(hash, shadowHash, 64) == 0) {
		LogDebug("[DEBUG] Password corretta! Validazione riuscita.\n");
		fSessionPassword = password;
		fHasSessionPassword = true;
		fSessionPasswordValidated = true;
		return B_OK;
	} else {
		LogDebug("[DEBUG] Password errata. Hash non corrispondente.\n");
		fSessionPassword = password;
		fHasSessionPassword = true;
		fSessionPasswordValidated = false;
		secure_memzero_server(hash, sizeof(hash));
		return B_PERMISSION_DENIED;
	}
	
	
	//fSessionPassword = password;
	//fSessionPasswordValidated = false;
	//fHasSessionPassword = true;
	//LogDebug("[DEBUG] Password impostata da finestra: %s\n", fSessionPassword.String());
	//return B_OK;
}


static const uint32 kFingerprintStickMagic = 0x4650574B; // 'FPWK'
// NOT dot-prefixed: Haiku's FAT driver returns B_UNSUPPORTED when creating
// a file whose name starts with '.' (confirmed live - a plain name works
// fine, a dot-prefixed one doesn't) - and FAT32 is a very common format
// for off-the-shelf USB sticks, so this would have broken the feature for
// most real-world "chiavette".
static const char* kFingerprintStickMarkerName = "fingerprint_escrow";


status_t
KeyStoreServer::_StickIdPath(BPath& outPath)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &outPath);
	if (status != B_OK)
		return status;

	outPath.Append("keystore_server");
	status = create_directory(outPath.Path(), 0700);
	if (status != B_OK && status != B_FILE_EXISTS)
		return status;

	outPath.Append("fingerprint_stick_id");
	return B_OK;
}


status_t
KeyStoreServer::_SaveStickId(const uint8* stickId)
{
	BPath path;
	status_t status = _StickIdPath(path);
	if (status != B_OK)
		return status;

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status = file.InitCheck();
	if (status != B_OK)
		return status;

	file.SetPermissions(0600);
	ssize_t written = file.Write(stickId, 16);
	if (written < 0)
		return (status_t)written;
	return written == 16 ? B_OK : B_IO_ERROR;
}


status_t
KeyStoreServer::_LoadStickId(uint8* outStickId)
{
	BPath path;
	status_t status = _StickIdPath(path);
	if (status != B_OK)
		return status;

	BFile file(path.Path(), B_READ_ONLY);
	status = file.InitCheck();
	if (status != B_OK)
		return status;

	ssize_t readBytes = file.Read(outStickId, 16);
	if (readBytes < 0)
		return (status_t)readBytes;
	return readBytes == 16 ? B_OK : B_IO_ERROR;
}


status_t
KeyStoreServer::_ClearStickId()
{
	BPath path;
	status_t status = _StickIdPath(path);
	if (status != B_OK)
		return status;

	BEntry entry(path.Path());
	if (!entry.Exists())
		return B_OK;
	return entry.Remove();
}


status_t
KeyStoreServer::_ListRemovableVolumes(BMessage& reply)
{
	BVolumeRoster roster;
	BVolume bootVolume;
	roster.GetBootVolume(&bootVolume);

	BVolume volume;
	roster.Rewind();
	while (roster.GetNextVolume(&volume) == B_OK) {
		if (volume.Device() == bootVolume.Device())
			continue;
		if (!volume.IsRemovable())
			continue;

		char name[B_FILE_NAME_LENGTH];
		if (volume.GetName(name) != B_OK)
			continue;

		reply.AddString("name", name);
		reply.AddInt32("device", (int32)volume.Device());
	}

	return B_OK;
}


status_t
KeyStoreServer::_FindFingerprintStick(BPath& outMarkerPath)
{
	uint8 expectedStickId[16];
	status_t status = _LoadStickId(expectedStickId);
	if (status != B_OK)
		return status; // not configured

	BVolumeRoster roster;
	BVolume bootVolume;
	roster.GetBootVolume(&bootVolume);

	BVolume volume;
	roster.Rewind();
	while (roster.GetNextVolume(&volume) == B_OK) {
		if (volume.Device() == bootVolume.Device())
			continue;
		if (!volume.IsRemovable())
			continue;

		BDirectory root;
		if (volume.GetRootDirectory(&root) != B_OK)
			continue;

		BEntry rootEntry;
		BPath markerPath;
		if (root.GetEntry(&rootEntry) != B_OK
			|| rootEntry.GetPath(&markerPath) != B_OK) {
			continue;
		}
		markerPath.Append(kFingerprintStickMarkerName);

		BFile file(markerPath.Path(), B_READ_ONLY);
		if (file.InitCheck() != B_OK)
			continue;

		uint32 magic = 0;
		uint8 stickId[16];
		if (file.ReadAt(0, &magic, sizeof(magic)) != (ssize_t)sizeof(magic)
			|| magic != kFingerprintStickMagic
			|| file.ReadAt(sizeof(magic), stickId, sizeof(stickId))
				!= (ssize_t)sizeof(stickId)) {
			continue;
		}

		if (memcmp(stickId, expectedStickId, sizeof(stickId)) == 0) {
			outMarkerPath = markerPath;
			return B_OK;
		}
	}

	return B_ENTRY_NOT_FOUND; // stick not currently reachable
}


#if 0
/*
 * TODO: Ripristinare questa implementazione una volta corretto il supporto ad AES_CBC in BCrypto.
 */
status_t
KeyStoreServer::_EnableFingerprintUnlock(const int32* sequence,
	dev_t stickDevice)
{
	// Only reachable with an already-unlocked, validated session (checked
	// by the caller) - fSessionPassword holds the plaintext master
	// password at this point.
	BVolume stickVolume(stickDevice);
	BDirectory stickRoot;
	BEntry stickRootEntry;
	BPath markerPath;
	if (stickVolume.InitCheck() != B_OK
		|| stickVolume.GetRootDirectory(&stickRoot) != B_OK
		|| stickRoot.GetEntry(&stickRootEntry) != B_OK
		|| stickRootEntry.GetPath(&markerPath) != B_OK) {
		return B_BAD_VALUE;
	}
	markerPath.Append(kFingerprintStickMarkerName);

	uint8 key[32];
	uint8 iv[16];
	uint8 stickId[16];
	BCrypto crypto;
	if (crypto.InitCheck() != B_OK)
		return B_ERROR;
	if (crypto.GetRandomBytes(key, sizeof(key)) != B_OK
		|| crypto.GetRandomBytes(iv, sizeof(iv)) != B_OK
		|| crypto.GetRandomBytes(stickId, sizeof(stickId)) != B_OK) {
		return B_ERROR;
	}

	crypto.SetAlgorithm(B_CRYPTO_AES);
	crypto.SetMode(B_CRYPTO_MODE_CBC);
	crypto.SetPadding(true, B_CRYPTO_PKCS7);

	const uint8* plainPtr = (const uint8*)fSessionPassword.String();
	size_t plainLen = (size_t)fSessionPassword.Length();

	size_t cipherBufSize = crypto.GetOutputSize(plainLen, B_CRYPTO_ENCRYPT);
	uint8* cipher = new(std::nothrow) uint8[cipherBufSize];
	if (cipher == NULL) {
		secure_memzero_server(key, sizeof(key));
		return B_NO_MEMORY;
	}

	ssize_t cipherLen = crypto.Encrypt(key, sizeof(key), iv, sizeof(iv),
		plainPtr, plainLen, cipher, cipherBufSize);
	if (cipherLen < 0) {
		secure_memzero_server(key, sizeof(key));
		delete[] cipher;
		return B_ERROR;
	}

	BFile file(markerPath.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = file.InitCheck();
	if (status == B_OK) {
		file.SetPermissions(0600);
		uint32 cipherLen32 = (uint32)cipherLen;
		size_t off = 0;
		file.WriteAt(off, &kFingerprintStickMagic, sizeof(kFingerprintStickMagic));
		off += sizeof(kFingerprintStickMagic);
		file.WriteAt(off, stickId, sizeof(stickId));
		off += sizeof(stickId);
		file.WriteAt(off, iv, sizeof(iv));
		off += sizeof(iv);
		file.WriteAt(off, &cipherLen32, sizeof(cipherLen32));
		off += sizeof(cipherLen32);
		file.WriteAt(off, cipher, cipherLen);
	}

	delete[] cipher;

	if (status != B_OK) {
		secure_memzero_server(key, sizeof(key));
		return status;
	}

	status = _SaveStickId(stickId);
	if (status != B_OK) {
		secure_memzero_server(key, sizeof(key));
		BEntry(markerPath.Path()).Remove();
		return status;
	}

	// Hand K and the ordered sequence to fingerprint_server. It never sees
	// the master password or the stick - only this opaque 32-byte key.
	BMessenger fpServer(FINGERPRINT_SERVER_SIGNATURE);
	if (!fpServer.IsValid()) {
		secure_memzero_server(key, sizeof(key));
		BEntry(markerPath.Path()).Remove();
		_ClearStickId();
		return B_NO_INIT;
	}

	BMessage request(B_FP_SET_SEQUENCE_ESCROW);
	for (int32 i = 0; i < 4; i++)
		request.AddInt32("sequence", sequence[i]);
	request.AddData("key", B_RAW_TYPE, key, sizeof(key));
	secure_memzero_server(key, sizeof(key));

	BMessage reply;
	status = fpServer.SendMessage(&request, &reply);
	int32 fpError = B_ERROR;
	reply.FindInt32("error", &fpError);
	if (status != B_OK || fpError != B_OK) {
		BEntry(markerPath.Path()).Remove();
		_ClearStickId();
		return status != B_OK ? status : fpError;
	}

	return B_OK;
}
#endif


status_t
KeyStoreServer::_EnableFingerprintUnlock(const int32* sequence,
	dev_t stickDevice)
{
	// Only reachable with an already-unlocked, validated session (checked
	// by the caller) - fSessionPassword holds the plaintext master
	// password at this point.
	BVolume stickVolume(stickDevice);
	BDirectory stickRoot;
	BEntry stickRootEntry;
	BPath markerPath;
	if (stickVolume.InitCheck() != B_OK
		|| stickVolume.GetRootDirectory(&stickRoot) != B_OK
		|| stickRoot.GetEntry(&stickRootEntry) != B_OK
		|| stickRootEntry.GetPath(&markerPath) != B_OK) {
		return B_BAD_VALUE;
	}
	markerPath.Append(kFingerprintStickMarkerName);

	uint8 key[32];
	uint8 iv[16];
	uint8 stickId[16];
	BCrypto crypto;
	if (crypto.InitCheck() != B_OK)
		return B_ERROR;
	if (crypto.GetRandomBytes(key, sizeof(key)) != B_OK
		|| crypto.GetRandomBytes(iv, sizeof(iv)) != B_OK
		|| crypto.GetRandomBytes(stickId, sizeof(stickId)) != B_OK) {
		return B_ERROR;
	}

	const unsigned char* plainPtr = (const unsigned char*)fSessionPassword.String();
	int plainLen = fSessionPassword.Length();

	// Dimensione massima buffer di cifratura OpenSSL AES-256-CBC con padding PKCS7
	size_t cipherBufSize = plainLen + 16;
	uint8* cipher = new(std::nothrow) uint8[cipherBufSize];
	if (cipher == NULL) {
		secure_memzero_server(key, sizeof(key));
		return B_NO_MEMORY;
	}

	int cipherLen = 0;
	bool encryptOk = false;

#ifdef IS_PIRATI_BUILD
	bool useOpenSSL = bcrypto_runtime_use_openssl();
#else
	bool useOpenSSL = true;
#endif

	if (useOpenSSL) {
		EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
		if (ctx == NULL) {
			secure_memzero_server(key, sizeof(key));
			delete[] cipher;
			return B_NO_MEMORY;
		}

		int len = 0;

		if (EVP_EncryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, key, iv) == 1) {
			EVP_CIPHER_CTX_set_padding(ctx, 1);
			if (EVP_EncryptUpdate(ctx, cipher, &len, plainPtr, plainLen) == 1) {
				cipherLen = len;
				if (EVP_EncryptFinal_ex(ctx, cipher + len, &len) == 1) {
					cipherLen += len;
					encryptOk = true;
				}
			}
		}

		EVP_CIPHER_CTX_free(ctx);
	}
#ifdef IS_PIRATI_BUILD
	else {
		// keystore.settings non chiede OpenSSL: BCrypto e' il motore
		// reale (stesso algoritmo/padding gia' verificato identico a
		// OpenSSL byte-per-byte, vedi Keyring.cpp).
		crypto.SetAlgorithm(B_CRYPTO_AES);
		crypto.SetMode(B_CRYPTO_MODE_CBC);
		crypto.SetPadding(true, B_CRYPTO_PKCS7);

		ssize_t bcLen = crypto.Encrypt(key, sizeof(key), iv, sizeof(iv),
			plainPtr, plainLen, cipher, cipherBufSize);
		if (bcLen >= 0) {
			cipherLen = (int)bcLen;
			encryptOk = true;
		}
	}
#endif

	if (!encryptOk) {
		secure_memzero_server(key, sizeof(key));
		delete[] cipher;
		return B_ERROR;
	}

	BFile file(markerPath.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = file.InitCheck();
	if (status == B_OK) {
		file.SetPermissions(0600);
		uint32 cipherLen32 = (uint32)cipherLen;
		size_t off = 0;
		file.WriteAt(off, &kFingerprintStickMagic, sizeof(kFingerprintStickMagic));
		off += sizeof(kFingerprintStickMagic);
		file.WriteAt(off, stickId, sizeof(stickId));
		off += sizeof(stickId);
		file.WriteAt(off, iv, sizeof(iv));
		off += sizeof(iv);
		file.WriteAt(off, &cipherLen32, sizeof(cipherLen32));
		off += sizeof(cipherLen32);
		file.WriteAt(off, cipher, cipherLen);
	}

	delete[] cipher;

	if (status != B_OK) {
		secure_memzero_server(key, sizeof(key));
		return status;
	}

	status = _SaveStickId(stickId);
	if (status != B_OK) {
		secure_memzero_server(key, sizeof(key));
		BEntry(markerPath.Path()).Remove();
		return status;
	}

	// Hand K and the ordered sequence to fingerprint_server. It never sees
	// the master password or the stick - only this opaque 32-byte key.
	BMessenger fpServer(FINGERPRINT_SERVER_SIGNATURE);
	if (!fpServer.IsValid()) {
		secure_memzero_server(key, sizeof(key));
		BEntry(markerPath.Path()).Remove();
		_ClearStickId();
		return B_NO_INIT;
	}

	BMessage request(B_FP_SET_SEQUENCE_ESCROW);
	for (int32 i = 0; i < 4; i++)
		request.AddInt32("sequence", sequence[i]);
	request.AddData("key", B_RAW_TYPE, key, sizeof(key));
	secure_memzero_server(key, sizeof(key));

	BMessage reply;
	status = fpServer.SendMessage(&request, &reply);
	int32 fpError = B_ERROR;
	reply.FindInt32("error", &fpError);
	if (status != B_OK || fpError != B_OK) {
		BEntry(markerPath.Path()).Remove();
		_ClearStickId();
		return status != B_OK ? status : fpError;
	}

	return B_OK;
}


status_t
KeyStoreServer::_DisableFingerprintUnlock()
{
	BPath markerPath;
	if (_FindFingerprintStick(markerPath) == B_OK)
		BEntry(markerPath.Path()).Remove(); // best-effort

	_ClearStickId();

	BMessenger fpServer(FINGERPRINT_SERVER_SIGNATURE);
	if (fpServer.IsValid()) {
		BMessage request(B_FP_CLEAR_SEQUENCE_ESCROW);
		BMessage reply;
		fpServer.SendMessage(&request, &reply); // best-effort
	}

	return B_OK;
}


status_t
KeyStoreServer::_EncryptKeyData(BMessage& keyMessage)
{
	//fprintf(stderr, "[DEBUG SERVER] === INIZIO _EncryptKeyData (OpenSSL RSA) ===\n");

	// 1. Recuperiamo i dati in chiaro dal messaggio
	const void* plainData = NULL;
	ssize_t plainLen = 0;
	if (keyMessage.FindData("data", B_RAW_TYPE, &plainData, &plainLen) != B_OK) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: No encryption data 'data' available.\n");
		return B_BAD_VALUE;
	}

	// 2. Troviamo il percorso del file 'master' (dove risiede la chiave pubblica)
	BPath settingsDir;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsDir) != B_OK) {
		return B_ERROR;
	}
	BPath keyPath(settingsDir.Path(), "system/keystore/master");

	BFile keyFile(keyPath.Path(), B_READ_ONLY);
	if (keyFile.InitCheck() != B_OK) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: Unable to open the master file for reading: %s\n", keyPath.Path());
		return keyFile.InitCheck();
	}

	// 3. Leggiamo la chiave pubblica DER dal file
	off_t fileSize = 0;
	keyFile.GetSize(&fileSize);
	if (fileSize <= 0) return B_BAD_DATA;

	unsigned char* pubKeyDer = new(std::nothrow) unsigned char[fileSize];
	if (pubKeyDer == NULL) return B_NO_MEMORY;

	if (keyFile.Read(pubKeyDer, fileSize) != fileSize) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: Partial read of public key.\n");
		delete[] pubKeyDer;
		return B_IO_ERROR;
	}

	// 4. Convertiamo il buffer DER in un oggetto EVP_PKEY di OpenSSL
	const unsigned char* p = pubKeyDer;
	EVP_PKEY* pubKey = d2i_PUBKEY(NULL, &p, fileSize);
	delete[] pubKeyDer;

	if (pubKey == NULL) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: d2i_PUBKEY failed. Is the master file corrupted?\n");
		ERR_print_errors_fp(stderr);
		return B_BAD_DATA;
	}

	// 5. Inizializziamo il contesto di cifratura OpenSSL
	EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(pubKey, NULL);
	EVP_PKEY_free(pubKey); // Controllato internamente dal contesto ora

	if (ctx == NULL || EVP_PKEY_encrypt_init(ctx) <= 0) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: Encryption context initialization failed.\n");
		EVP_PKEY_CTX_free(ctx);
		return B_ERROR;
	}

	// Impostiamo il padding RSA-OAEP con SHA-256 (lo standard crittografico moderno)
	if (EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) <= 0
			|| EVP_PKEY_CTX_set_rsa_oaep_md(ctx, EVP_sha256()) <= 0) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: OAEP padding configuration failed.\n");
		EVP_PKEY_CTX_free(ctx);
		return B_ERROR;
	}

	// 6. Calcoliamo la dimensione dell'output ed eseguiamo la cifratura
	size_t outLen = 0;
	if (EVP_PKEY_encrypt(ctx, NULL, &outLen, (const unsigned char*)plainData, plainLen) <= 0) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: ciphertext size calculation failed.\n");
		EVP_PKEY_CTX_free(ctx);
		return B_ERROR;
	}

	unsigned char* outBuf = new(std::nothrow) unsigned char[outLen];
	if (outBuf == NULL) {
		EVP_PKEY_CTX_free(ctx);
		return B_NO_MEMORY;
	}

	if (EVP_PKEY_encrypt(ctx, outBuf, &outLen, (const unsigned char*)plainData, plainLen) <= 0) {
		if (EnableLogDebug)
			debug_printf("[DEBUG SERVER] ERROR: Asymmetric RSA encryption failed.\n");
		ERR_print_errors_fp(stderr);
		delete[] outBuf;
		EVP_PKEY_CTX_free(ctx);
		return B_ERROR;
	}

	EVP_PKEY_CTX_free(ctx);

	// 7. Aggiorniamo il BMessage con il blob asimmetrico
	keyMessage.RemoveName("data");
	keyMessage.AddData("data", B_RAW_TYPE, outBuf, outLen);
	
	// Rimuoviamo rimasugli di nonce/IV legati al vecchio codice AES simmetrico
	keyMessage.RemoveName("enc_nonce"); 
	keyMessage.SetBool("encrypted", true);

	delete[] outBuf;
	//fprintf(stderr, "[DEBUG SERVER] Cifratura RSA completata con successo! Ciphertext len: %zu\n", outLen);
	//fprintf(stderr, "[DEBUG SERVER] === FINE _EncryptKeyData ===\n");
	return B_OK;
}
status_t
KeyStoreServer::_DecryptKeyData(BMessage& keyMessage)
{
	//fprintf(stderr, "[DEBUG CRYPTO-READ] === INIZIO _DecryptKeyData (RSA Asimmetrico) ===\n");

	// 1. Verifichiamo se il record è marcato come cifrato
	bool encrypted = false;
	if (keyMessage.FindBool("encrypted", &encrypted) != B_OK || !encrypted) {
		if (EnableLogDebug)
			debug_printf("[DEBUG CRYPTO-READ] This key is not marked as encrypted, quitting.\n");
		return B_OK; 
	}

	// 2. Recuperiamo il ciphertext (il blob cifrato asimmetricamente)
	const void* encData = NULL;
	ssize_t encLen = 0;
	if (keyMessage.FindData("data", B_RAW_TYPE, &encData, &encLen) != B_OK) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] ERROR: unable to retrieve 'data' field from the database!\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] ERROR: unable to retrieve 'data' field from the database!\n");
		return B_BAD_DATA;
	}

	//fprintf(stderr, "[DEBUG CRYPTO-READ] Ciphertext RSA recuperato (Len: %" B_PRIdSSIZE "): %s\n", 
	//	encLen, _BufToHex((const uint8_t*)encData, encLen).c_str());

	// ==========================================================
	// ESTRAZIONE VOLATILE DELLA CHIAVE PRIVATA RSA (ON-DEMAND)
	// ==========================================================
	EVP_PKEY* privateKey = _DecryptMasterPrivateKey();
	if (privateKey == NULL) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] CRITIC ERROR: Unable to unlick RSA private key from master file!\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] CRITIC ERROR: Unable to unlick RSA private key from master file!\n");
		return B_NOT_ALLOWED; 
	}
	//fprintf(stderr, "[DEBUG CRYPTO-READ] Chiave privata RSA sbloccata correttamente ed estratta in RAM.\n");

	// 3. Inizializziamo il contesto di decifratura OpenSSL EVP
	EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(privateKey, NULL);
	if (ctx == NULL || EVP_PKEY_decrypt_init(ctx) <= 0) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] ERROR: OpenSSL context initialization failed.\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] ERROR: OpenSSL context initialization failed.\n");
		ERR_print_errors_fp(stderr);
		EVP_PKEY_free(privateKey); // <--- Liberiamo subito la risorsa in memoria
		return B_ERROR;
	}

	// Configuriame lo stesso identico schema di padding usato in scrittura: RSA-OAEP con SHA-256
	if (EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) <= 0
			|| EVP_PKEY_CTX_set_rsa_oaep_md(ctx, EVP_sha256()) <= 0) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] ERROR: OAEP padding configuration failed.\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] ERROR: OAEP padding configuration failed.\n");
		EVP_PKEY_CTX_free(ctx);
		EVP_PKEY_free(privateKey);
		return B_ERROR;
	}

	// 4. Determiniamo la dimensione massima necessaria per il buffer in chiaro
	size_t outLen = 0;
	if (EVP_PKEY_decrypt(ctx, NULL, &outLen, (const unsigned char*)encData, encLen) <= 0) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] ERROR: Unable to determine maximum plaintext size.\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] ERROR: Unable to determine maximum plaintext size.\n");
		ERR_print_errors_fp(stderr);
		EVP_PKEY_CTX_free(ctx);
		EVP_PKEY_free(privateKey);
		return B_BAD_DATA;
	}

	unsigned char* plainData = new(std::nothrow) unsigned char[outLen];
	if (plainData == NULL) {
		EVP_PKEY_CTX_free(ctx);
		EVP_PKEY_free(privateKey);
		return B_NO_MEMORY;
	}

	// 5. Eseguiamo la reale decifratura RSA asimmetrica
	status_t result = B_OK;
	if (EVP_PKEY_decrypt(ctx, plainData, &outLen, (const unsigned char*)encData, encLen) <= 0) {
		if (EnableLogDebug)
			LogDebug("[DEBUG CRYPTO-READ] RSA DECRYPTION ERROR: wrong key or Chiave errata or altered data!\n");
		else
			debug_printf("[DEBUG CRYPTO-READ] RSA DECRYPTION ERROR: wrong key or Chiave errata or altered data!\n");
		ERR_print_errors_fp(stderr);
		secure_memzero_server(plainData, outLen);
		delete[] plainData;
		result = B_BAD_DATA;
	} else {
		// La decifratura è riuscita!
		if (EnableLogDebug)
			debug_printf("[DEBUG CRYPTO-READ] RSA DECRYPTION SUCCESSFULL! Retrieved data (Len: %zu)\n", outLen);
		
		// 6. Aggiorniamo il BMessage con il testo in chiaro e ripuliamo i metadati
		keyMessage.RemoveName("data");
		keyMessage.AddData("data", B_RAW_TYPE, plainData, outLen);
		keyMessage.RemoveName("enc_nonce"); // Rimuove eventuali vecchi rimasugli simmetrici
		keyMessage.SetBool("encrypted", false);

		secure_memzero_server(plainData, outLen);
		delete[] plainData;
	}

	// ==========================================================
	// DISTRUZIONE IMMEDIATA DELLE CHIAVI DALLA MEMORIA VOLATILE
	// ==========================================================
	EVP_PKEY_CTX_free(ctx);
	EVP_PKEY_free(privateKey); // <--- La chiave privata RSA non esiste più nella RAM del server
	
	//fprintf(stderr, "[DEBUG CRYPTO-READ] === FINE _DecryptKeyData (Memoria ripulita) ===\n");
	return result;
}

EVP_PKEY*
KeyStoreServer::_DecryptMasterPrivateKey()
{
	//LogDebug("[DEBUG] Inizio _DecryptMasterPrivateKey\n");
	status_t sessionCheck = _GetOrAskSessionPassword();
	
	if (sessionCheck != B_OK || !fHasSessionPassword) {
		LogDebug("[DEBUG] Sessione non sbloccata. sessionCheck: %d, fHasSessionPassword: %d\n", sessionCheck, fHasSessionPassword);
		return NULL;
	}

	// ==========================================
	// LIVELLO 1: Recupero Salt dallo Shadow per KDF
	// ==========================================
	uint8 shadowSalt[16];
	status_t saltResult = _GetSalt(shadowSalt);
	if (saltResult != B_OK) {
		LogDebug("[DEBUG] _GetSalt fallito con errore: %d\n", saltResult);
		return NULL;
	}
	
	char saltHex[33];
	for (int i = 0; i < 16; i++) sprintf(saltHex + i*2, "%02x", shadowSalt[i]);
	LogDebug("[DEBUG] Salt letto per KDF: %s\n", saltHex);

	BPath settingsDir;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settingsDir) != B_OK) {
		LogDebug("[DEBUG] find_directory settings fallito\n");
		return NULL;
	}

	// Rigeneriamo la chiave AES-256 (1000 round di SHA-256)
	size_t passLen = fSessionPassword.Length();
	size_t inputLen = passLen + 16;
	//LogDebug("[DEBUG] passLen: %zu, inputLen: %zu\n", passLen, inputLen);
	uint8_t* kdfInput = new(std::nothrow) uint8_t[inputLen];
	if (kdfInput == NULL) return NULL;

	memcpy(kdfInput, fSessionPassword.String(), passLen);
	memcpy(kdfInput + passLen, shadowSalt, 16);

	uint8_t aesKey[32];

#ifdef IS_PIRATI_BUILD
	bool useOpenSSLForKdf = bcrypto_runtime_use_openssl();
#else
	bool useOpenSSLForKdf = true;
#endif

	if (useOpenSSLForKdf) {
		unsigned int mdLen = 0;

		// Primo round
		EVP_Digest(kdfInput, inputLen, aesKey, &mdLen, EVP_sha256(), NULL);
		secure_memzero_server(kdfInput, inputLen);
		delete[] kdfInput;

		// Restanti 999 round
		for (int i = 1; i < 1000; i++) {
			EVP_Digest(aesKey, 32, aesKey, &mdLen, EVP_sha256(), NULL);
		}
	}
#ifdef IS_PIRATI_BUILD
	else {
		// keystore.settings non chiede OpenSSL: stesso KDF (SHA-256 x1000)
		// con BCrypto come motore reale -- identico pattern gia' usato in
		// Keyring.cpp::derive_key() e nell'installer.
		BCrypto kdfCrypto;
		if (kdfCrypto.InitCheck() != B_OK) {
			secure_memzero_server(kdfInput, inputLen);
			delete[] kdfInput;
			return NULL;
		}

		kdfCrypto.Digest(B_CRYPTO_SHA256, kdfInput, inputLen, aesKey);
		secure_memzero_server(kdfInput, inputLen);
		delete[] kdfInput;

		for (int i = 1; i < 1000; i++)
			kdfCrypto.Digest(B_CRYPTO_SHA256, aesKey, 32, aesKey);
	}
#endif

	char aesKeyHex[65];
	for (int i = 0; i < 32; i++) sprintf(aesKeyHex + i*2, "%02x", aesKey[i]);
	//LogDebug("[DEBUG] aesKey derivata: %s\n", aesKeyHex);

	// ==========================================
	// LIVELLO 2: Estrazione e Decifratura OpenSSL Nativa
	// ==========================================
	BPath keyPath(settingsDir.Path(), "system/keystore/master");
	BFile keyFile(keyPath.Path(), B_READ_ONLY);
	if (keyFile.InitCheck() != B_OK) {
		LogDebug("[DEBUG] Apertura master file fallita: %s\n", strerror(keyFile.InitCheck()));
		return NULL;
	}

	attr_info attrInfo;
	if (keyFile.GetAttrInfo("crypto:private_key", &attrInfo) != B_OK) {
		LogDebug("[DEBUG] GetAttrInfo fallito\n");
		return NULL;
	}
	//LogDebug("[DEBUG] Dimensione attributo crypto:private_key: %lld\n", attrInfo.size);

	uint8_t* attrData = new(std::nothrow) uint8_t[attrInfo.size];
	if (attrData == NULL) return NULL;

	if (keyFile.ReadAttr("crypto:private_key", B_RAW_TYPE, 0, attrData, attrInfo.size) != attrInfo.size) {
		LogDebug("[DEBUG] ReadAttr fallito\n");
		delete[] attrData;
		return NULL;
	}

	uint8_t iv[16];
	memcpy(iv, attrData, 16);
	size_t encPrivLen = attrInfo.size - 16;
	uint8_t* encPriv = attrData + 16;
	
	char ivHex[33];
	for (int i = 0; i < 16; i++) sprintf(ivHex + i*2, "%02x", iv[i]);
	//LogDebug("[DEBUG] IV letto: %s\n", ivHex);
	//LogDebug("[DEBUG] encPrivLen: %zu\n", encPrivLen);

	uint8_t* privDer = new(std::nothrow) uint8_t[encPrivLen];
	if (privDer == NULL) {
		delete[] attrData;
		return NULL;
	}

	int privLen = 0;

#ifdef IS_PIRATI_BUILD
	bool useOpenSSLForPriv = bcrypto_runtime_use_openssl();
#else
	bool useOpenSSLForPriv = true;
#endif

	if (useOpenSSLForPriv) {
		// --- DECIFRATURA DIRETTA CON EVP DI OPENSSL ---
		EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
		int len = 0;

		EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, aesKey, iv);
		// Abilitiamo il padding PKCS7 nativo di OpenSSL
		EVP_CIPHER_CTX_set_padding(ctx, 1);

		if (EVP_DecryptUpdate(ctx, privDer, &len, encPriv, encPrivLen) != 1) {
			LogDebug("[DEBUG] Errore in DecryptUpdate\n");
		}
		privLen = len;

		if (EVP_DecryptFinal_ex(ctx, privDer + len, &len) != 1) {
			LogDebug("[DEBUG] Errore in DecryptFinal (Padding non valido! Chiave errata?)\n");
			privLen = -1;
		} else {
			privLen += len;
		}

		EVP_CIPHER_CTX_free(ctx);
	}
#ifdef IS_PIRATI_BUILD
	else {
		// keystore.settings non chiede OpenSSL: BCrypto e' il motore
		// reale (stesso algoritmo/padding gia' verificato identico a
		// OpenSSL byte-per-byte, vedi Keyring.cpp).
		BCrypto crypto;
		if (crypto.InitCheck() == B_OK) {
			crypto.SetAlgorithm(B_CRYPTO_AES);
			crypto.SetMode(B_CRYPTO_MODE_CBC);
			crypto.SetPadding(true, B_CRYPTO_PKCS7);

			ssize_t bcLen = crypto.Decrypt(aesKey, sizeof(aesKey), iv,
				sizeof(iv), encPriv, encPrivLen, privDer, encPrivLen);
			privLen = (bcLen >= 0) ? (int)bcLen : -1;
			if (bcLen < 0)
				LogDebug("[DEBUG] BCrypto Decrypt fallito: %ld\n", (long)bcLen);
		} else {
			LogDebug("[DEBUG] BCrypto::InitCheck() fallito\n");
			privLen = -1;
		}
	}
#endif

	secure_memzero_server(aesKey, sizeof(aesKey));
	delete[] attrData;

	if (privLen < 0) {
		LogDebug("[DEBUG] Decrypt fallito, ritorno NULL\n");
		secure_memzero_server(privDer, encPrivLen);
		delete[] privDer;
		return NULL;
	}

	//LogDebug("[DEBUG] Decifrato con successo! Output len: %d\n", privLen);
	char derHex[13];
	for (int i = 0; i < 4 && i < privLen; i++) sprintf(derHex + i*2, "%02x", privDer[i]);
	//LogDebug("[DEBUG] Primi byte decifrati: %s\n", derHex);

	// Proviamo a ricostruire la chiave
	const unsigned char* p = privDer;
	EVP_PKEY* privKey = d2i_PrivateKey(EVP_PKEY_RSA, NULL, &p, privLen);
	if (privKey == NULL) {
		LogDebug("[DEBUG] d2i_PrivateKey fallito\n");
	} //else {
	//	LogDebug("[DEBUG] EVP_PKEY ricostruito con successo!\n");
	//}

	secure_memzero_server(privDer, privLen);
	delete[] privDer;

	return privKey;
}

int
main(int argc, char* argv[])
{
	KeyStoreServer* app = new(std::nothrow) KeyStoreServer();
	if (app == NULL)
		return 1;

	app->Run();
	delete app;
	return 0;
}
