/*
 * If not stated otherwise in this file or this component's Licenses.txt file the
 * following copyright and licenses apply:
 *
 * Copyright 2015 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
*/

/**********************************************************************
   Copyright [2014] [Cisco Systems, Inc.]
 
   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at
 
       http://www.apache.org/licenses/LICENSE-2.0
 
   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
**********************************************************************/

#if defined(_COSA_INTEL_USG_ARM_) || defined(_COSA_BCM_ARM_) || defined(_COSA_BCM_MIPS_)

#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include "sysevent/sysevent.h"
#include "utapi/utapi.h"
#include "utapi/utapi_util.h"
#include "cosa_drg_common.h"
#include "cosa_apis_util.h"

int commonSyseventFd = -1;
token_t commonSyseventToken;

static int openCommonSyseventConnection() {
    if (commonSyseventFd == -1) {
        commonSyseventFd = s_sysevent_connect(&commonSyseventToken);
    }
    return 0;
}

int commonSyseventSet(char* key, char* value){
    if(commonSyseventFd == -1) {
        openCommonSyseventConnection();
    }
    return sysevent_set(commonSyseventFd, commonSyseventToken, key, value, 0);
}

int commonSyseventGet(char* key, char* value, int valLen){
    if(commonSyseventFd == -1) {
        openCommonSyseventConnection();
    }
    return sysevent_get(commonSyseventFd, commonSyseventToken, key, value, valLen);
}

int commonSyseventClose() {
    int retval;

    if(commonSyseventFd == -1) {
        return 0;
    }

    retval = sysevent_close(commonSyseventFd, commonSyseventToken);
    commonSyseventFd = -1;
    return retval;
}


int getOSStats(char* iface, POSStats stats)
{
    COSA_DML_IF_STATS ifstat;

    if (CosaUtilGetIfStats(iface, &ifstat) != TRUE)
        return -1;

    stats->rxBytes      = ifstat.BytesReceived;
    stats->rxPackets    = ifstat.PacketsReceived;
    stats->rxErrors     = ifstat.ErrorsReceived;
    stats->rxDrops      = ifstat.DiscardPacketsReceived;
    stats->rxMulticast  = ifstat.MulticastPacketsReceived;
    stats->txBytes      = ifstat.BytesSent;
    stats->txPackets    = ifstat.PacketsSent;
    stats->txErrors     = ifstat.ErrorsSent;
    stats->txDrops      = ifstat.DiscardPacketsSent;
    stats->txMulticast  = ifstat.MulticastPacketsSent;
    return 0;
}

#if defined(FEATURE_RDKB_MULTIWAN)
/**
 * @brief Get the WAN interface name used by P&M.
 *
 * Reads sysevent "current_wan_ifname", falling back to syscfg "wan_ifname".
 *
 * Thread-safety: no shared state; the caller owns the buffer.
 *
 * @param[out] wanInterface Caller buffer of at least BUFLEN_32 bytes.
 *                          Always NUL terminated (empty string if unresolved).
 */
void PandM_GetWanInterface(char *wanInterface)
{
    if (wanInterface == NULL)
    {
        return;
    }
    wanInterface[0] = '\0';

    commonSyseventGet(SYSEVENT_CURRENT_WAN_IFNAME, wanInterface, BUFLEN_32);
    if (wanInterface[0] == '\0')
    {
        syscfg_get(NULL, "wan_ifname", wanInterface, BUFLEN_32);
    }
    wanInterface[BUFLEN_32 - 1] = '\0';
}
#endif /* FEATURE_RDKB_MULTIWAN */

#endif
