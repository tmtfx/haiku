/*
	Copyright 2026, Haiku, Inc. All rights reserved.
	Distributed under the terms of the MIT license.

	Authors:
	Fabio Tomat 2026
*/

#define MODULE_BIT 0x00000000

#include "acc_std.h"

#include <string.h>
#include <edid.h>


status_t
GET_EDID_INFO(void* info, size_t size, uint32* _version)
{
	if (!si->has_edid)
		return B_ERROR;
	if (size < sizeof(edid1_info))
		return B_BUFFER_OVERFLOW;

	memcpy(info, &si->edid_info, sizeof(edid1_info));
	*_version = EDID_VERSION_1;
	return B_OK;
}


status_t
SET_EDID_INFO(void* info, size_t size, uint32 version)
{
	if (version != EDID_VERSION_1)
		return B_NOT_SUPPORTED;
	if (info == NULL || size < sizeof(edid1_info))
		return B_BAD_VALUE;

	memcpy(&si->edid_info, info, sizeof(edid1_info));
	si->has_edid = true;
	si->bypass_edid = true;	/* no mode-list rebuild: out of scope here */
	return B_OK;
}
