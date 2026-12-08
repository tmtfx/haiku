/*****************************************************************************\
 * Tseng Labs ET6000, ET6100 and ET6300 graphics driver for BeOS 5.
 * Copyright (c) 2003-2004, Evgeniy Vladimirovich Bobkov.
\*****************************************************************************/

#include "GlobalData.h"
#include "generic.h"
#include <edid.h>
#include <string.h>


/*****************************************************************************/
status_t GET_EDID_INFO(void* info, size_t size, uint32* _version) {
    if (!si->has_edid)
        return B_ERROR;
    if (size < sizeof(edid1_info))
        return B_BUFFER_OVERFLOW;
    memcpy(info, &si->edid_info, sizeof(edid1_info));
    *_version = EDID_VERSION_1;
    return B_OK;
}
/*****************************************************************************/
status_t SET_EDID_INFO(void* info, size_t size, uint32 version) {
    if (version != EDID_VERSION_1)
        return B_NOT_SUPPORTED;
    if (info == NULL || size < sizeof(edid1_info))
        return B_BAD_VALUE;
    memcpy(&si->edid_info, info, sizeof(edid1_info));
    si->has_edid = true;
    si->bypass_edid = true; /* no mode-list rebuild: this hardware has a
                                fixed mode table, EDID is identification
                                only (see DriverInterface.h) */
    return B_OK;
}
