/*
 * If not stated otherwise in this file or this component's Licenses.txt file the
 * following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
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

#ifndef _COSA_REPURPOSED_VAP_APIS_H
#define _COSA_REPURPOSED_VAP_APIS_H

#include <stdbool.h>

/*
 * Repurposed 2.4GHz VAP (Hotspot Secure 2.4GHz, SSID.9) handling:
 *  - private LAN bridge membership driven by Device.WiFi.Repurposed2GVap.Status
 *  - SSID.9 enable/disable during Router <-> Bridge mode transitions
 */
#define REPURPOSED_2G_VAP_STATUS_DM        "Device.WiFi.Repurposed2GVap.Status"
#define REPURPOSED_2G_VAP_SSID_ENABLE_DM   "Device.WiFi.SSID.9.Enable"
#define REPURPOSED_2G_VAP_STATUS_EVENT     "repurposed_2g_vap_status"
#define REPURPOSED_2G_VAP_MEMBERS_PSM      "dmsb.l2net.%s.Members.OneWiFiRepurposed"

typedef int (*CosaRepurposedVap_GetStatusFn)(bool *pStatus);

/* Starts the worker; getStatus (may be NULL) reads the initial Status at boot */
void CosaRepurposedVap_Init(CosaRepurposedVap_GetStatusFn getStatus);

/* Called on Device.WiFi.Repurposed2GVap.Status change; never blocks */
void CosaRepurposedVap_OnStatusChange(bool status);

/*
 * Called from bridge_mode_wifi_notifier_thread with the SSID enable value used for
 * the private SSIDs ("false" for bridge mode, "true" for router mode).
 * SSID.9 is changed only when Device.WiFi.Repurposed2GVap.Status is true.
 */
void CosaRepurposedVap_HandleBridgeModeWifi(char *pComponentName, char *pComponentPath, char *pSsidEnable);

#endif /* _COSA_REPURPOSED_VAP_APIS_H */
