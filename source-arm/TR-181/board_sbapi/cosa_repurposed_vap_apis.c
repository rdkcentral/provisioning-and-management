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

/**************************************************************************

    module: cosa_repurposed_vap_apis.c

    description:

        Handles the repurposed 2.4GHz VAP (Hotspot Secure 2.4GHz, SSID.9)
        - Adds/removes its interface to/from the private LAN bridge when
          Device.WiFi.Repurposed2GVap.Status changes (runtime and boot-up).
          The interface name comes from PSM dmsb.l2net.<inst>.Members.OneWiFiRepurposed
          and bridgeUtils adds it only while sysevent repurposed_2g_vap_status is "1".
        - Disables/enables SSID.9 during Router <-> Bridge mode transitions.

**************************************************************************/

#if defined(RDK_ONEWIFI)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <telemetry_busmessage_sender.h>
#include "cosa_apis.h"
#include "ccsp_trace.h"
#include "ccsp_base_api.h"
#include "ccsp_psm_helper.h"
#include "syscfg/syscfg.h"
#include "secure_wrapper.h"
#include "cosa_drg_common.h"
#include "cosa_repurposed_vap_apis.h"

#define LOG_PREFIX                       "RDKB-68958 Repurposed2GVap"

#define T2_PRIVATE_BRIDGE_ADDED          "WIFI_INFO_Repurposed2GVap_PrivateBridge_Added"
#define T2_PRIVATE_BRIDGE_REMOVED        "WIFI_INFO_Repurposed2GVap_PrivateBridge_Removed"
#define T2_PRIVATE_BRIDGE_FAILED         "WIFI_ERROR_Repurposed2GVap_PrivateBridge_Failed"
#define T2_SSID9_DISABLED_BRIDGE_MODE    "WIFI_INFO_Repurposed2GVap_SSID9_Disabled_BridgeMode"
#define T2_SSID9_ENABLED_ROUTER_MODE     "WIFI_INFO_Repurposed2GVap_SSID9_Enabled_RouterMode"

#define PRIMARY_LAN_L2NET_EVENT          "primary_lan_l2net"
#define PRIMARY_LAN_L2NET_PSM            "dmsb.MultiLAN.PrimaryLAN_l2net"
#define L2NET_NAME_PSM                   "dmsb.l2net.%s.Name"
#define MULTINET_NAME_EVENT              "multinet_%s-name"
#define MULTINET_STATUS_EVENT            "multinet_%s-status"
#define MULTINET_SYNC_MEMBERS_EVENT      "multinet-syncMembers"
#define OVS_MODULE_PATH                  "/sys/module/openvswitch"

#define BOOT_STATUS_RETRY_COUNT          60
#define BOOT_STATUS_RETRY_INTERVAL_SEC   5
#define WAIT_STEP_SEC                    2
#define BRIDGE_READY_TIMEOUT_SEC         120
#define IFACE_UP_TIMEOUT_SEC             120
#define IFACE_RELEASE_TIMEOUT_SEC        30
#define MEMBERSHIP_TIMEOUT_SEC           30

extern ANSC_HANDLE bus_handle;
extern char        g_Subsystem[32];

static pthread_mutex_t               g_repVapLock    = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t                g_repVapCond    = PTHREAD_COND_INITIALIZER;
static bool                          g_workerStarted = false;
static bool                          g_pending       = false;
static bool                          g_statusKnown   = false;
static bool                          g_status        = false;
static CosaRepurposedVap_GetStatusFn g_getStatusFn   = NULL;

static int psmGetString(const char *pName, char *pValue, size_t len)
{
    char *pVal = NULL;

    pValue[0] = '\0';
    if ((PSM_Get_Record_Value2(bus_handle, g_Subsystem, (char *)pName, NULL, &pVal) != CCSP_SUCCESS) || (pVal == NULL))
    {
        return -1;
    }
    snprintf(pValue, len, "%s", pVal);
    ((CCSP_MESSAGE_BUS_INFO *)bus_handle)->freefunc(pVal);
    return 0;
}

static void trimSpaces(char *pStr)
{
    char *pStart = pStr;
    size_t len;

    while (*pStart == ' ' || *pStart == '\t' || *pStart == '\n')
        pStart++;
    if (pStart != pStr)
        memmove(pStr, pStart, strlen(pStart) + 1);
    len = strlen(pStr);
    while (len > 0 && (pStr[len - 1] == ' ' || pStr[len - 1] == '\t' || pStr[len - 1] == '\n' || pStr[len - 1] == '\r'))
        pStr[--len] = '\0';
}

static bool isBridgeMode(void)
{
    char buf[8] = {0};

    if (syscfg_get(NULL, "bridge_mode", buf, sizeof(buf)) != 0)
        return false;
    return (atoi(buf) != 0);
}

static int getPrivateLanInfo(char *pInst, size_t instLen, char *pBridge, size_t brLen)
{
    char name[64];

    commonSyseventGet(PRIMARY_LAN_L2NET_EVENT, pInst, (int)instLen);
    if (pInst[0] == '\0' && psmGetString(PRIMARY_LAN_L2NET_PSM, pInst, instLen) != 0)
    {
        snprintf(pInst, instLen, "1");
    }

    snprintf(name, sizeof(name), MULTINET_NAME_EVENT, pInst);
    commonSyseventGet(name, pBridge, (int)brLen);
    if (pBridge[0] == '\0')
    {
        snprintf(name, sizeof(name), L2NET_NAME_PSM, pInst);
        if (psmGetString(name, pBridge, brLen) != 0)
        {
            CcspTraceError(("%s: %s - private LAN bridge name not available for l2net %s\n", LOG_PREFIX, __FUNCTION__, pInst));
            return -1;
        }
    }
    return 0;
}

/* Only the first interface of the PSM list is tracked for verification and telemetry */
static int getRepurposedIfName(const char *pInst, char *pIfName, size_t len)
{
    char name[64];
    char value[128];
    char *pSave = NULL;
    char *pTok;

    snprintf(name, sizeof(name), REPURPOSED_2G_VAP_MEMBERS_PSM, pInst);
    if (psmGetString(name, value, sizeof(value)) != 0)
    {
        CcspTraceError(("%s: %s - %s not available\n", LOG_PREFIX, __FUNCTION__, name));
        return -1;
    }
    pTok = strtok_r(value, " ", &pSave);
    if (pTok == NULL)
    {
        CcspTraceError(("%s: %s - %s is empty\n", LOG_PREFIX, __FUNCTION__, name));
        return -1;
    }
    snprintf(pIfName, len, "%s", pTok);
    return 0;
}

static bool isIfaceUp(const char *pIfName)
{
    char path[128];
    struct stat st;

    snprintf(path, sizeof(path), "/sys/class/net/%s", pIfName);
    return (stat(path, &st) == 0);
}

/* Returns the bridge the interface is attached to, or empty string */
static void getIfaceBridge(const char *pIfName, char *pBridge, size_t len)
{
    char path[128];
    char linkPath[128] = {0};
    char *pBase;
    ssize_t n;
    FILE *fp;

    pBridge[0] = '\0';

    snprintf(path, sizeof(path), "/sys/class/net/%s/brport/bridge", pIfName);
    n = readlink(path, linkPath, sizeof(linkPath) - 1);
    if (n > 0)
    {
        linkPath[n] = '\0';
        pBase = strrchr(linkPath, '/');
        snprintf(pBridge, len, "%s", (pBase != NULL) ? pBase + 1 : linkPath);
        return;
    }

    if (access(OVS_MODULE_PATH, F_OK) == 0)
    {
        fp = v_secure_popen("r", "ovs-vsctl port-to-br %s 2>/dev/null", pIfName);
        if (fp != NULL)
        {
            if (fgets(pBridge, (int)len, fp) == NULL)
                pBridge[0] = '\0';
            v_secure_pclose(fp);
            trimSpaces(pBridge);
        }
    }
}

static bool isIfaceInBridge(const char *pIfName, const char *pBridge)
{
    char current[64];

    getIfaceBridge(pIfName, current, sizeof(current));
    return (strcmp(current, pBridge) == 0);
}

static bool waitForBridgeReady(const char *pInst)
{
    char name[64];
    char status[32];
    int waited;

    snprintf(name, sizeof(name), MULTINET_STATUS_EVENT, pInst);
    for (waited = 0; waited <= BRIDGE_READY_TIMEOUT_SEC; waited += WAIT_STEP_SEC)
    {
        status[0] = '\0';
        commonSyseventGet(name, status, sizeof(status));
        if (strcmp(status, "ready") == 0)
            return true;
        sleep(WAIT_STEP_SEC);
    }
    CcspTraceWarning(("%s: %s - %s not ready after %d sec\n", LOG_PREFIX, __FUNCTION__, name, BRIDGE_READY_TIMEOUT_SEC));
    return false;
}

static bool waitForIfaceUp(const char *pIfName)
{
    int waited;

    for (waited = 0; waited <= IFACE_UP_TIMEOUT_SEC; waited += WAIT_STEP_SEC)
    {
        if (isIfaceUp(pIfName))
            return true;
        sleep(WAIT_STEP_SEC);
    }
    CcspTraceWarning(("%s: %s - %s not present after %d sec\n", LOG_PREFIX, __FUNCTION__, pIfName, IFACE_UP_TIMEOUT_SEC));
    return false;
}

/* An interface can be in one bridge only; wait for it to leave any other bridge (e.g. Hotspot Secure) */
static bool waitForIfaceReleased(const char *pIfName, const char *pBridge)
{
    char current[64];
    int waited;

    for (waited = 0; waited <= IFACE_RELEASE_TIMEOUT_SEC; waited += WAIT_STEP_SEC)
    {
        getIfaceBridge(pIfName, current, sizeof(current));
        if (current[0] == '\0' || strcmp(current, pBridge) == 0)
            return true;
        sleep(WAIT_STEP_SEC);
    }
    CcspTraceWarning(("%s: %s - %s still in bridge %s after %d sec\n", LOG_PREFIX, __FUNCTION__, pIfName, current, IFACE_RELEASE_TIMEOUT_SEC));
    return false;
}

static bool waitForMembership(const char *pIfName, const char *pBridge, bool expected)
{
    int waited;

    for (waited = 0; waited <= MEMBERSHIP_TIMEOUT_SEC; waited += WAIT_STEP_SEC)
    {
        if (isIfaceInBridge(pIfName, pBridge) == expected)
            return true;
        sleep(WAIT_STEP_SEC);
    }
    return false;
}

static void applyStatus(bool status)
{
    char inst[16] = {0};
    char bridge[64] = {0};
    char ifName[64] = {0};
    bool wasMember;
    bool isMember;

    commonSyseventSet(REPURPOSED_2G_VAP_STATUS_EVENT, status ? "1" : "0");
    CcspTraceInfo(("%s: Status %s, sysevent %s set\n", LOG_PREFIX, status ? "true" : "false", REPURPOSED_2G_VAP_STATUS_EVENT));

    if (getPrivateLanInfo(inst, sizeof(inst), bridge, sizeof(bridge)) != 0)
        return;
    if (getRepurposedIfName(inst, ifName, sizeof(ifName)) != 0)
        return;

    if (isBridgeMode())
    {
        CcspTraceInfo(("%s: bridge mode, %s is not added to %s\n", LOG_PREFIX, ifName, bridge));
        return;
    }

    wasMember = isIfaceInBridge(ifName, bridge);
    if (status)
    {
        waitForBridgeReady(inst);
        waitForIfaceUp(ifName);
        waitForIfaceReleased(ifName, bridge);
    }

    CcspTraceInfo(("%s: syncing private LAN l2net %s (%s) for %s\n", LOG_PREFIX, inst, bridge, ifName));
    commonSyseventSet(MULTINET_SYNC_MEMBERS_EVENT, inst);

    if (!waitForMembership(ifName, bridge, status))
    {
        CcspTraceError(("%s: %s failed to %s private LAN bridge %s\n", LOG_PREFIX, ifName, status ? "add to" : "remove from", bridge));
        t2_event_d(T2_PRIVATE_BRIDGE_FAILED, 1);
        return;
    }

    isMember = status;
    if (!wasMember && isMember)
    {
        CcspTraceInfo(("%s: %s added to private LAN bridge %s\n", LOG_PREFIX, ifName, bridge));
        t2_event_d(T2_PRIVATE_BRIDGE_ADDED, 1);
    }
    else if (wasMember && !isMember)
    {
        CcspTraceInfo(("%s: %s removed from private LAN bridge %s\n", LOG_PREFIX, ifName, bridge));
        t2_event_d(T2_PRIVATE_BRIDGE_REMOVED, 1);
    }
    else
    {
        CcspTraceInfo(("%s: %s private LAN bridge membership unchanged (%s)\n", LOG_PREFIX, ifName, isMember ? "member" : "not member"));
    }
}

static void *repurposedVapWorker(void *arg)
{
    bool status;
    bool known;
    int i;

    (void)arg;
    pthread_detach(pthread_self());

    /* Boot-up: OneWifi may come up after PandM, retry until Status is readable or an event arrives */
    for (i = 0; (g_getStatusFn != NULL) && (i < BOOT_STATUS_RETRY_COUNT); i++)
    {
        pthread_mutex_lock(&g_repVapLock);
        known = g_statusKnown;
        pthread_mutex_unlock(&g_repVapLock);
        if (known)
            break;
        if (g_getStatusFn(&status) == 0)
        {
            CcspTraceInfo(("%s: boot-up Status %s\n", LOG_PREFIX, status ? "true" : "false"));
            CosaRepurposedVap_OnStatusChange(status);
            break;
        }
        sleep(BOOT_STATUS_RETRY_INTERVAL_SEC);
    }

    while (1)
    {
        pthread_mutex_lock(&g_repVapLock);
        while (!g_pending)
            pthread_cond_wait(&g_repVapCond, &g_repVapLock);
        g_pending = false;
        status = g_status;
        pthread_mutex_unlock(&g_repVapLock);

        applyStatus(status);
    }
    return NULL;
}

static void startWorker(void)
{
    pthread_t tid;
    bool start = false;

    pthread_mutex_lock(&g_repVapLock);
    if (!g_workerStarted)
    {
        g_workerStarted = true;
        start = true;
    }
    pthread_mutex_unlock(&g_repVapLock);

    if (start && pthread_create(&tid, NULL, repurposedVapWorker, NULL) != 0)
    {
        CcspTraceError(("%s: failed to create worker thread\n", LOG_PREFIX));
        pthread_mutex_lock(&g_repVapLock);
        g_workerStarted = false;
        pthread_mutex_unlock(&g_repVapLock);
    }
}

void CosaRepurposedVap_Init(CosaRepurposedVap_GetStatusFn getStatus)
{
    g_getStatusFn = getStatus;
    startWorker();
}

void CosaRepurposedVap_OnStatusChange(bool status)
{
    pthread_mutex_lock(&g_repVapLock);
    g_status = status;
    g_statusKnown = true;
    g_pending = true;
    pthread_cond_signal(&g_repVapCond);
    pthread_mutex_unlock(&g_repVapLock);

    startWorker();
}

static int ccspGetValue(char *pComponentName, char *pComponentPath, char *pParam, char *pValue, size_t len)
{
    parameterValStruct_t **ppVal = NULL;
    char *names[] = { pParam };
    int nval = 0;
    int ret;

    pValue[0] = '\0';
    ret = CcspBaseIf_getParameterValues(bus_handle, pComponentName, pComponentPath, names, 1, &nval, &ppVal);
    if (ret == CCSP_SUCCESS && nval > 0 && ppVal != NULL && ppVal[0]->parameterValue != NULL)
    {
        snprintf(pValue, len, "%s", ppVal[0]->parameterValue);
    }
    else
    {
        ret = (ret == CCSP_SUCCESS) ? CCSP_FAILURE : ret;
    }
    if (ppVal != NULL)
    {
        free_parameterValStruct_t(bus_handle, nval, ppVal);
    }
    return ret;
}

static bool getStatusForBridgeMode(char *pComponentName, char *pComponentPath)
{
    char value[16] = {0};

    if (ccspGetValue(pComponentName, pComponentPath, REPURPOSED_2G_VAP_STATUS_DM, value, sizeof(value)) == CCSP_SUCCESS)
    {
        return (strcmp(value, "true") == 0 || strcmp(value, "1") == 0);
    }
    CcspTraceWarning(("%s: %s get failed, using sysevent %s\n", LOG_PREFIX, REPURPOSED_2G_VAP_STATUS_DM, REPURPOSED_2G_VAP_STATUS_EVENT));
    commonSyseventGet(REPURPOSED_2G_VAP_STATUS_EVENT, value, sizeof(value));
    return (strcmp(value, "1") == 0);
}

void CosaRepurposedVap_HandleBridgeModeWifi(char *pComponentName, char *pComponentPath, char *pSsidEnable)
{
    char current[16] = {0};
    char *pFault = NULL;
    bool enable;
    int ret;
    parameterValStruct_t val[] = {{REPURPOSED_2G_VAP_SSID_ENABLE_DM, pSsidEnable, ccsp_boolean}};

    if (pComponentName == NULL || pComponentPath == NULL || pSsidEnable == NULL)
        return;

    if (!getStatusForBridgeMode(pComponentName, pComponentPath))
    {
        CcspTraceInfo(("%s: Status false, %s not changed\n", LOG_PREFIX, REPURPOSED_2G_VAP_SSID_ENABLE_DM));
        return;
    }

    enable = (strcmp(pSsidEnable, "true") == 0);
    if (ccspGetValue(pComponentName, pComponentPath, REPURPOSED_2G_VAP_SSID_ENABLE_DM, current, sizeof(current)) == CCSP_SUCCESS &&
        strcmp(current, pSsidEnable) == 0)
    {
        CcspTraceInfo(("%s: %s already %s\n", LOG_PREFIX, REPURPOSED_2G_VAP_SSID_ENABLE_DM, pSsidEnable));
        return;
    }

    ret = CcspBaseIf_setParameterValues(bus_handle, pComponentName, pComponentPath, 0, 0x0, val, 1, TRUE, &pFault);
    if (ret != CCSP_SUCCESS)
    {
        CcspTraceError(("%s: failed to set %s to %s, ret %d fault %s\n", LOG_PREFIX, REPURPOSED_2G_VAP_SSID_ENABLE_DM,
                        pSsidEnable, ret, pFault ? pFault : "NULL"));
        if (pFault)
            ((CCSP_MESSAGE_BUS_INFO *)bus_handle)->freefunc(pFault);
        return;
    }

    if (enable)
    {
        CcspTraceInfo(("%s: %s enabled during Bridge to Router mode transition\n", LOG_PREFIX, REPURPOSED_2G_VAP_SSID_ENABLE_DM));
        t2_event_d(T2_SSID9_ENABLED_ROUTER_MODE, 1);
        /* Re-sync and verify private LAN bridge membership once the router mode LAN is back */
        CosaRepurposedVap_OnStatusChange(true);
    }
    else
    {
        CcspTraceInfo(("%s: %s disabled during Router to Bridge mode transition\n", LOG_PREFIX, REPURPOSED_2G_VAP_SSID_ENABLE_DM));
        t2_event_d(T2_SSID9_DISABLED_BRIDGE_MODE, 1);
    }
}

#endif /* RDK_ONEWIFI */
