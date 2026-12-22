/*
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

// Tests for the LAN IP / DHCPv4 "lan" webconfig subdoc in cosa_dhcpv4_webconfig_apis.c.

#include "pandmssp_mock.h"
#include <arpa/inet.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "cosa_apis.h"
#include "webconfig_framework.h"
#include "lan_webconfig_param.h"

#ifndef EMPTY_BLOB
#define EMPTY_BLOB 199
#endif

// Same layout as Dhcpv4_Cache_t in cosa_dhcpv4_webconfig_apis.h.
typedef struct Dhcpv4Cache {
    char cmd[32];
    char val[256];
} Dhcpv4_Cache_t;

extern Dhcpv4_Cache_t g_dhcpv4bkup_cache[1024];
extern int g_numOfbkupCacheParam;

int CheckIpIsValid(char *ipAddress);
char *ConvertErrCodeToErrMsg(int errCode);
int Dhcpv4_Reset_Cache();
int Dhcpv4_UnsetAllDbValues(Dhcpv4_Cache_t *pCache, int numOfCacheParam);
int Dhcpv4_Cache_ApplyAllToDb(Dhcpv4_Cache_t *pCache, int numOfCacheParam);
int Dhcpv4_Lan_MutexLock();
int Dhcpv4_Lan_MutexUnLock();
int Dhcpv4_Lan_MutexTryLock();
int Dhcpv4_Lan_BackupFromDb(Dhcpv4_Cache_t *pCache, int *pNumOfParam);
int Dhcpv4_Lan_UpdateConfToCache(landoc_t *pConf, Dhcpv4_Cache_t *pCache, int *pNumOfParam);
BOOL Dhcpv4_Lan_CheckIsValidLeaseTime(uint32_t leasetime);
BOOL Dhcpv4_Lan_CheckIpIsValidUnicast(unsigned int gw, unsigned int mask, unsigned int ipaddr);
BOOL Dhcpv4_Lan_Ip_IsInPrivate_Blocked_AddrRange(ULONG addr);
BOOL Dhcpv4_Lan_Ip_ispublic_addr(ULONG addr);
int Get_LanParameters_ValidityCheckStatus(lanparam_t *pLanParam);
int Dhcpv4_Lan_Validate(landoc_t *pConf);
int Dhcpv4_Lan_Synchronize();
pErr Process_Lan_WebConfigRequest(void *Data);
int rollback_Lan();
void FreeResources_Lan(void *arg);
}

using namespace testing;

extern PCOSA_BACKEND_MANAGER_OBJECT g_pCosaBEManager;
extern SyscfgMock *g_syscfgMock;
// Defined in portForwardingWebconfigGtest.cpp; used by its __wrap_system.
extern int (*g_systemHook)(const char *);

namespace {

// State behind the stubbed COSA data model calls used by Dhcpv4_Lan_Synchronize().
struct SyncStub {
    PCOSA_CONTEXT_LINK_OBJECT lanLink = nullptr;
    PCOSA_CONTEXT_LINK_OBJECT poolLink = nullptr;
    ANSC_STATUS lanStatus = ANSC_STATUS_SUCCESS;
    ANSC_STATUS poolStatus = ANSC_STATUS_SUCCESS;
    int lookups = 0;
};

SyncStub g_sync;
std::vector<std::string> g_commands;
const landoc_t *g_destroyedDoc = nullptr;
int g_destroyCount = 0;

int captureCommand(const char *command)
{
    g_commands.emplace_back(command);
    return 0;
}

const char *const kLanKeys[] = {"lan_ipaddr", "lan_netmask", "dhcp_server_enabled",
                                "dhcp_start", "dhcp_end", "dhcp_lease_time"};
const size_t kLanKeyCount = sizeof(kLanKeys) / sizeof(kLanKeys[0]);

ULONG addr(const char *ip)
{
    return ntohl(inet_addr(ip));
}

using ErrorPtr = std::unique_ptr<Err, decltype(&free)>;

// Owns the strings referenced by lanparam_t. The defaults are a valid configuration.
struct LanDoc {
    char ip[32] = "192.168.1.1";
    char mask[32] = "255.255.255.0";
    char start[32] = "192.168.1.2";
    char end[32] = "192.168.1.254";
    lanparam_t param{};
    landoc_t doc{};

    LanDoc()
    {
        param.dhcp_server_enable = true;
        param.lan_ip_address = ip;
        param.lan_subnet_mask = mask;
        param.dhcp_start_ip_address = start;
        param.dhcp_end_ip_address = end;
        param.leasetime = 86400;
        doc.param = &param;
        doc.entries_count = 1;
    }

    LanDoc(const LanDoc &) = delete;
    LanDoc &operator=(const LanDoc &) = delete;

    void set(char *field, const char *value)
    {
        snprintf(field, 32, "%s", value);
    }
};

class LanIpWebconfigTest : public PandMSSPTestFixture {
protected:
    PCOSA_BACKEND_MANAGER_OBJECT previousManager = nullptr;
    void *lanContext = nullptr;
    void *poolContext = nullptr;
    LanDoc lan;

    void SetUp() override
    {
        previousManager = g_pCosaBEManager;
        g_pCosaBEManager = static_cast<PCOSA_BACKEND_MANAGER_OBJECT>(
            calloc(1, sizeof(COSA_BACKEND_MANAGER_OBJECT)));
        ASSERT_NE(nullptr, g_pCosaBEManager);
        // Only checked for NULL by the code under test; the lookups themselves are stubbed.
        g_pCosaBEManager->hDhcpv4 = static_cast<ANSC_HANDLE>(calloc(1, 64));
        g_pCosaBEManager->hDeviceControl = static_cast<ANSC_HANDLE>(calloc(1, 64));

        lanContext = calloc(1, 4096);
        poolContext = calloc(1, 65536);
        g_sync = SyncStub();
        g_sync.lanLink = static_cast<PCOSA_CONTEXT_LINK_OBJECT>(
            calloc(1, sizeof(COSA_CONTEXT_LINK_OBJECT)));
        g_sync.poolLink = static_cast<PCOSA_CONTEXT_LINK_OBJECT>(
            calloc(1, sizeof(COSA_CONTEXT_LINK_OBJECT)));
        g_sync.lanLink->hContext = lanContext;
        g_sync.poolLink->hContext = poolContext;

        g_commands.clear();
        g_destroyedDoc = nullptr;
        g_destroyCount = 0;
        g_systemHook = captureCommand;
        Dhcpv4_Reset_Cache();
    }

    void TearDown() override
    {
        g_systemHook = nullptr;
        free(g_sync.lanLink);
        free(g_sync.poolLink);
        free(lanContext);
        free(poolContext);
        g_sync = SyncStub();
        free(g_pCosaBEManager->hDhcpv4);
        free(g_pCosaBEManager->hDeviceControl);
        free(g_pCosaBEManager);
        g_pCosaBEManager = previousManager;
    }

    // syscfg_get() succeeds for the given keys; any other key fails and leaves the buffer untouched.
    void stubSyscfgGet(const std::map<std::string, std::string> &values)
    {
        EXPECT_CALL(*g_syscfgMock, syscfg_get(IsNull(), _, _, _)).Times(AnyNumber())
            .WillRepeatedly(Invoke([values](const char *, const char *name, char *out, int size) {
                const auto it = values.find(name);
                if (it == values.end())
                    return -1;
                snprintf(out, size, "%s", it->second.c_str());
                return 0;
            }));
    }

    std::map<std::string, std::string> storedConfig() const
    {
        return {{"bridge_mode", "0"}, {"lan_ipaddr", "10.0.0.1"}, {"lan_netmask", "255.0.0.0"},
                {"dhcp_server_enabled", "1"}, {"dhcp_start", "10.0.0.2"},
                {"dhcp_end", "10.0.0.9"}, {"dhcp_lease_time", "3600"}};
    }

    void expectNoWrites()
    {
        EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).Times(0);
        EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).Times(0);
        EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);
    }

    // The new configuration, in the order Dhcpv4_Lan_UpdateConfToCache() writes it.
    void expectNewConfigWritten(Sequence &sequence)
    {
        const char *values[] = {"192.168.1.1", "255.255.255.0", "1", "192.168.1.2",
                                "192.168.1.254", "86400"};
        for (size_t i = 0; i < kLanKeyCount; ++i) {
            EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq(kLanKeys[i]), StrEq(values[i])))
                .InSequence(sequence).WillOnce(Return(0));
        }
    }

    void expectRestartCommands()
    {
        ASSERT_EQ(2u, g_commands.size());
        EXPECT_EQ("sysevent set lan-restart", g_commands[0]);
        EXPECT_EQ("sysevent set dhcp_server-restart", g_commands[1]);
    }

    void expectMutexReleased()
    {
        EXPECT_EQ(0, Dhcpv4_Lan_MutexTryLock());
        Dhcpv4_Lan_MutexUnLock();
    }
};

TEST_F(LanIpWebconfigTest, PublicAddressDetectionCoversPrivateRanges)
{
    EXPECT_FALSE(Dhcpv4_Lan_Ip_ispublic_addr(addr("10.0.0.1")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_ispublic_addr(addr("10.255.255.255")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_ispublic_addr(addr("172.16.0.1")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_ispublic_addr(addr("172.31.255.255")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_ispublic_addr(addr("192.168.1.1")));
    EXPECT_TRUE(Dhcpv4_Lan_Ip_ispublic_addr(addr("172.15.255.255")));
    EXPECT_TRUE(Dhcpv4_Lan_Ip_ispublic_addr(addr("172.32.0.1")));
    EXPECT_TRUE(Dhcpv4_Lan_Ip_ispublic_addr(addr("8.8.8.8")));
}

TEST_F(LanIpWebconfigTest, BlockedRangeIsOnly192_168_147)
{
    EXPECT_TRUE(Dhcpv4_Lan_Ip_IsInPrivate_Blocked_AddrRange(addr("192.168.147.0")));
    EXPECT_TRUE(Dhcpv4_Lan_Ip_IsInPrivate_Blocked_AddrRange(addr("192.168.147.255")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_IsInPrivate_Blocked_AddrRange(addr("192.168.146.255")));
    EXPECT_FALSE(Dhcpv4_Lan_Ip_IsInPrivate_Blocked_AddrRange(addr("192.168.148.0")));
}

TEST_F(LanIpWebconfigTest, LeaseTimeAcceptsSupportedUnitsAndRange)
{
    for (uint32_t valid : {60u, 120u, 999u, 3600u, 86400u, 604800u, 0xFFFFFFFFu})
        EXPECT_TRUE(Dhcpv4_Lan_CheckIsValidLeaseTime(valid)) << valid;
    for (uint32_t invalid : {1u, 59u, 61u, 119u, 1000u, 86401u})
        EXPECT_FALSE(Dhcpv4_Lan_CheckIsValidLeaseTime(invalid)) << invalid;
}

TEST_F(LanIpWebconfigTest, UnicastCheckRejectsReservedAddresses)
{
    const unsigned int gw = addr("192.168.1.1");
    const unsigned int mask = addr("255.255.255.0");

    EXPECT_TRUE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, addr("192.168.1.100")));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, addr("192.168.1.0")));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, addr("192.168.1.255")));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, gw));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, 0));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, addr("224.0.0.1")));
    EXPECT_FALSE(Dhcpv4_Lan_CheckIpIsValidUnicast(gw, mask, addr("127.0.0.1")));
}

TEST_F(LanIpWebconfigTest, CheckIpIsValidAcceptsOnlyIpv4Text)
{
    char valid[] = "192.168.1.1";
    char outOfRange[] = "192.168.1.256";
    char text[] = "not-an-ip";
    EXPECT_EQ(VALID_IP, CheckIpIsValid(valid));
    EXPECT_EQ(INVALID_IP, CheckIpIsValid(outOfRange));
    EXPECT_EQ(INVALID_IP, CheckIpIsValid(text));
    EXPECT_EQ(INVALID_IP, CheckIpIsValid(nullptr));
}

TEST_F(LanIpWebconfigTest, ErrorCodesMapToMessages)
{
    const struct {
        int code;
        const char *message;
    } cases[] = {
        {0, "Success"},
        {INVALID_IP, "Invalid IP"},
        {INVALID_MAC, "Invalid MAC"},
        {STATIC_IP_NOT_IN_LANRANGE, "Static IP not in Lan Min/Max Range"},
        {LAN_PARAM_IP_RANGE_INVALID, "Lan Min/Max IP Invalid"},
        {LAN_PARAM_NETMASK_INVALID, "Lan NetMask Invalid"},
        {LAN_PARAM_LEASETIME_INVALID, "Lan LeaseTime Invalid"},
        {COSA_SYNCHRONIZE_FAILED, "Cosa Object Sync Failed"},
        {LAN_PARAM_GATEWAY_IP_INVALID, "Lan Gateway IP Invalid"},
        {-12345, "Invalid Blob Input Parameters"},
    };
    for (const auto &item : cases)
        EXPECT_STREQ(item.message, ConvertErrCodeToErrMsg(item.code)) << item.code;
}

struct LanCase {
    const char *ip;
    const char *mask;
    const char *start;
    const char *end;
    uint32_t lease;
    int expected;
};

class LanParamValidityTest : public PandMSSPTestFixture,
                             public WithParamInterface<LanCase> {};

TEST_P(LanParamValidityTest, ReportsExpectedStatus)
{
    const LanCase &item = GetParam();
    LanDoc lan;
    lan.set(lan.ip, item.ip);
    lan.set(lan.mask, item.mask);
    lan.set(lan.start, item.start);
    lan.set(lan.end, item.end);
    lan.param.leasetime = item.lease;
    EXPECT_EQ(item.expected, Get_LanParameters_ValidityCheckStatus(&lan.param));
}

INSTANTIATE_TEST_SUITE_P(LanParams, LanParamValidityTest, Values(
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.2", "192.168.1.254", 86400, 0},
    LanCase{"10.0.0.1", "255.0.0.0", "10.0.0.2", "10.0.0.200", 3600, 0},
    LanCase{"172.16.0.1", "255.255.0.0", "172.16.0.2", "172.16.0.10", 120, 0},
    LanCase{"abc", "255.255.255.0", "192.168.1.2", "192.168.1.254", 86400, LAN_PARAM_GATEWAY_IP_INVALID},
    LanCase{"8.8.8.1", "255.255.255.0", "8.8.8.2", "8.8.8.9", 86400, LAN_PARAM_GATEWAY_IP_INVALID},
    LanCase{"172.32.0.1", "255.255.0.0", "172.32.0.2", "172.32.0.9", 86400, LAN_PARAM_GATEWAY_IP_INVALID},
    LanCase{"192.168.147.1", "255.255.255.0", "192.168.147.2", "192.168.147.9", 86400, LAN_PARAM_GATEWAY_IP_INVALID},
    LanCase{"192.168.1.2", "255.255.255.0", "192.168.1.3", "192.168.1.254", 86400, LAN_PARAM_GATEWAY_IP_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "999.1.1.1", "192.168.1.254", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.2", "x", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.100", "192.168.1.50", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.2.10", "192.168.2.20", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.2", "192.168.1.255", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.1", "192.168.1.20", 86400, LAN_PARAM_IP_RANGE_INVALID},
    LanCase{"192.168.1.1", "0.0.0.0", "192.168.1.2", "192.168.1.254", 86400, LAN_PARAM_NETMASK_INVALID},
    LanCase{"192.168.1.1", "255.255.255.255", "192.168.1.2", "192.168.1.254", 86400, LAN_PARAM_NETMASK_INVALID},
    LanCase{"192.168.1.1", "255.255.255.0", "192.168.1.2", "192.168.1.254", 1, LAN_PARAM_LEASETIME_INVALID}
));

TEST_F(LanIpWebconfigTest, ValidityCheckRejectsMissingParameters)
{
    EXPECT_EQ(-1, Get_LanParameters_ValidityCheckStatus(nullptr));

    char **fields[] = {&lan.param.lan_ip_address, &lan.param.lan_subnet_mask,
                       &lan.param.dhcp_start_ip_address, &lan.param.dhcp_end_ip_address};
    for (char **field : fields) {
        char *saved = *field;
        *field = nullptr;
        EXPECT_EQ(-1, Get_LanParameters_ValidityCheckStatus(&lan.param));
        *field = saved;
    }
}

TEST_F(LanIpWebconfigTest, ValidateRejectsMissingOrEmptyDocument)
{
    EXPECT_EQ(-1, Dhcpv4_Lan_Validate(nullptr));

    lan.doc.entries_count = 0;
    EXPECT_EQ(EMPTY_BLOB, Dhcpv4_Lan_Validate(&lan.doc));

    lan.doc.entries_count = 1;
    lan.doc.param = nullptr;
    EXPECT_EQ(EMPTY_BLOB, Dhcpv4_Lan_Validate(&lan.doc));
}

TEST_F(LanIpWebconfigTest, ValidateReturnsParameterStatus)
{
    EXPECT_EQ(0, Dhcpv4_Lan_Validate(&lan.doc));

    lan.set(lan.ip, "8.8.8.1");
    EXPECT_EQ(LAN_PARAM_GATEWAY_IP_INVALID, Dhcpv4_Lan_Validate(&lan.doc));
}

TEST_F(LanIpWebconfigTest, UpdateConfToCacheBuildsAllKeys)
{
    std::vector<Dhcpv4_Cache_t> cache(kLanKeyCount);
    int count = 0;
    lan.param.dhcp_server_enable = false;
    lan.param.leasetime = 604800;

    ASSERT_EQ(0, Dhcpv4_Lan_UpdateConfToCache(&lan.doc, cache.data(), &count));
    ASSERT_EQ(static_cast<int>(kLanKeyCount), count);

    const char *values[] = {"192.168.1.1", "255.255.255.0", "0", "192.168.1.2",
                            "192.168.1.254", "604800"};
    for (size_t i = 0; i < kLanKeyCount; ++i) {
        EXPECT_STREQ(kLanKeys[i], cache[i].cmd);
        EXPECT_STREQ(values[i], cache[i].val) << kLanKeys[i];
    }
}

TEST_F(LanIpWebconfigTest, UpdateConfToCacheRejectsMissingInput)
{
    std::vector<Dhcpv4_Cache_t> cache(kLanKeyCount);
    int count = 0;
    landoc_t empty{};

    EXPECT_EQ(-1, Dhcpv4_Lan_UpdateConfToCache(nullptr, cache.data(), &count));
    EXPECT_EQ(-1, Dhcpv4_Lan_UpdateConfToCache(&lan.doc, nullptr, &count));
    EXPECT_EQ(-1, Dhcpv4_Lan_UpdateConfToCache(&lan.doc, cache.data(), nullptr));
    EXPECT_EQ(-1, Dhcpv4_Lan_UpdateConfToCache(&empty, cache.data(), &count));
}

TEST_F(LanIpWebconfigTest, BackupFromDbReadsEveryStoredKey)
{
    stubSyscfgGet(storedConfig());
    std::vector<Dhcpv4_Cache_t> cache(kLanKeyCount);
    int count = 0;

    ASSERT_EQ(0, Dhcpv4_Lan_BackupFromDb(cache.data(), &count));
    ASSERT_EQ(static_cast<int>(kLanKeyCount), count);
    const char *values[] = {"10.0.0.1", "255.0.0.0", "1", "10.0.0.2", "10.0.0.9", "3600"};
    for (size_t i = 0; i < kLanKeyCount; ++i) {
        EXPECT_STREQ(kLanKeys[i], cache[i].cmd);
        EXPECT_STREQ(values[i], cache[i].val);
    }
}

TEST_F(LanIpWebconfigTest, BackupFromDbSkipsKeysWithoutValue)
{
    stubSyscfgGet({{"lan_ipaddr", "10.0.0.1"}, {"dhcp_lease_time", "3600"}});
    std::vector<Dhcpv4_Cache_t> cache(kLanKeyCount);
    int count = 0;

    ASSERT_EQ(0, Dhcpv4_Lan_BackupFromDb(cache.data(), &count));
    ASSERT_EQ(2, count);
    EXPECT_STREQ("lan_ipaddr", cache[0].cmd);
    EXPECT_STREQ("dhcp_lease_time", cache[1].cmd);
    EXPECT_STREQ("3600", cache[1].val);
}

TEST_F(LanIpWebconfigTest, BackupFromDbRejectsNullArguments)
{
    Dhcpv4_Cache_t cache[kLanKeyCount] = {};
    int count = 0;
    EXPECT_EQ(-1, Dhcpv4_Lan_BackupFromDb(nullptr, &count));
    EXPECT_EQ(-1, Dhcpv4_Lan_BackupFromDb(cache, nullptr));
}

TEST_F(LanIpWebconfigTest, UnsetAllRemovesEveryKeyThenCommits)
{
    std::vector<Dhcpv4_Cache_t> cache(2);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");
    snprintf(cache[1].cmd, sizeof(cache[1].cmd), "lan_netmask");

    Sequence sequence;
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), StrEq("lan_ipaddr")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), StrEq("lan_netmask")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));

    EXPECT_EQ(0, Dhcpv4_UnsetAllDbValues(cache.data(), 2));
}

TEST_F(LanIpWebconfigTest, UnsetAllReportsFailures)
{
    std::vector<Dhcpv4_Cache_t> cache(2);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");
    snprintf(cache[1].cmd, sizeof(cache[1].cmd), "lan_netmask");

    EXPECT_EQ(-1, Dhcpv4_UnsetAllDbValues(nullptr, 2));
    EXPECT_EQ(-1, Dhcpv4_UnsetAllDbValues(cache.data(), 0));

    EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);
    EXPECT_EQ(SYSCFG_FAILURE, Dhcpv4_UnsetAllDbValues(cache.data(), 2));
}

TEST_F(LanIpWebconfigTest, UnsetAllReportsCommitFailure)
{
    std::vector<Dhcpv4_Cache_t> cache(1);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");

    EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(-1));
    EXPECT_EQ(SYSCFG_FAILURE, Dhcpv4_UnsetAllDbValues(cache.data(), 1));
}

TEST_F(LanIpWebconfigTest, ApplyAllWritesEveryKeyThenCommits)
{
    std::vector<Dhcpv4_Cache_t> cache(2);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");
    snprintf(cache[0].val, sizeof(cache[0].val), "192.168.1.1");
    snprintf(cache[1].cmd, sizeof(cache[1].cmd), "lan_netmask");
    snprintf(cache[1].val, sizeof(cache[1].val), "255.255.255.0");

    Sequence sequence;
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("lan_ipaddr"), StrEq("192.168.1.1")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("lan_netmask"), StrEq("255.255.255.0")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));

    EXPECT_EQ(0, Dhcpv4_Cache_ApplyAllToDb(cache.data(), 2));
}

TEST_F(LanIpWebconfigTest, ApplyAllReportsFailures)
{
    std::vector<Dhcpv4_Cache_t> cache(2);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");
    snprintf(cache[1].cmd, sizeof(cache[1].cmd), "lan_netmask");

    EXPECT_EQ(-1, Dhcpv4_Cache_ApplyAllToDb(nullptr, 2));
    EXPECT_EQ(-1, Dhcpv4_Cache_ApplyAllToDb(cache.data(), 0));

    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);
    EXPECT_EQ(SYSCFG_FAILURE, Dhcpv4_Cache_ApplyAllToDb(cache.data(), 2));
}

TEST_F(LanIpWebconfigTest, ApplyAllReportsCommitFailure)
{
    std::vector<Dhcpv4_Cache_t> cache(1);
    snprintf(cache[0].cmd, sizeof(cache[0].cmd), "lan_ipaddr");

    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(-1));
    EXPECT_EQ(SYSCFG_FAILURE, Dhcpv4_Cache_ApplyAllToDb(cache.data(), 1));
}

TEST_F(LanIpWebconfigTest, MutexCanBeLockedOnlyOnce)
{
    ASSERT_EQ(0, Dhcpv4_Lan_MutexLock());
    EXPECT_NE(0, Dhcpv4_Lan_MutexTryLock());
    EXPECT_EQ(0, Dhcpv4_Lan_MutexUnLock());

    EXPECT_EQ(0, Dhcpv4_Lan_MutexTryLock());
    EXPECT_EQ(0, Dhcpv4_Lan_MutexUnLock());
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWithoutDataModelObjects)
{
    ANSC_HANDLE dhcpv4 = g_pCosaBEManager->hDhcpv4;
    g_pCosaBEManager->hDhcpv4 = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
    g_pCosaBEManager->hDhcpv4 = dhcpv4;

    ANSC_HANDLE deviceControl = g_pCosaBEManager->hDeviceControl;
    g_pCosaBEManager->hDeviceControl = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
    g_pCosaBEManager->hDeviceControl = deviceControl;
    EXPECT_EQ(0, g_sync.lookups);
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWithoutLanEntry)
{
    free(g_sync.lanLink);
    g_sync.lanLink = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWithoutLanContext)
{
    g_sync.lanLink->hContext = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
}

TEST_F(LanIpWebconfigTest, SynchronizeStopsWhenLanManagementReadFails)
{
    g_sync.lanStatus = ANSC_STATUS_FAILURE;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
    EXPECT_EQ(1, g_sync.lookups);
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWithoutPoolEntry)
{
    free(g_sync.poolLink);
    g_sync.poolLink = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWithoutPoolContext)
{
    g_sync.poolLink->hContext = nullptr;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
}

TEST_F(LanIpWebconfigTest, SynchronizeFailsWhenPoolReadFails)
{
    g_sync.poolStatus = ANSC_STATUS_FAILURE;
    EXPECT_EQ(-1, Dhcpv4_Lan_Synchronize());
}

TEST_F(LanIpWebconfigTest, SynchronizeRefreshesLanAndPoolObjects)
{
    EXPECT_EQ(0, Dhcpv4_Lan_Synchronize());
    EXPECT_EQ(2, g_sync.lookups);
}

TEST_F(LanIpWebconfigTest, ProcessRequestRejectsBridgeMode)
{
    stubSyscfgGet({{"bridge_mode", "2"}});
    expectNoWrites();

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(VALIDATION_FALIED, result->ErrorCode);
    EXPECT_STREQ("Lan Blob Not supported in bridge mode", result->ErrorMsg);
    EXPECT_TRUE(g_commands.empty());
}

TEST_F(LanIpWebconfigTest, ProcessRequestReportsValidationFailureWithoutWriting)
{
    stubSyscfgGet(storedConfig());
    expectNoWrites();
    lan.set(lan.ip, "8.8.8.1");

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(VALIDATION_FALIED, result->ErrorCode);
    EXPECT_STREQ("Lan Gateway IP Invalid", result->ErrorMsg);
    EXPECT_TRUE(g_commands.empty());
    expectMutexReleased();
}

TEST_F(LanIpWebconfigTest, ProcessRequestReplacesStoredConfigAndRestartsServices)
{
    stubSyscfgGet(storedConfig());

    Sequence sequence;
    for (size_t i = 0; i < kLanKeyCount; ++i) {
        EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), StrEq(kLanKeys[i])))
            .InSequence(sequence).WillOnce(Return(0));
    }
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));
    expectNewConfigWritten(sequence);
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(BLOB_EXEC_SUCCESS, result->ErrorCode);
    expectRestartCommands();
    expectMutexReleased();

    // The previous values are kept so the request can be rolled back.
    ASSERT_EQ(static_cast<int>(kLanKeyCount), g_numOfbkupCacheParam);
    EXPECT_STREQ("lan_ipaddr", g_dhcpv4bkup_cache[0].cmd);
    EXPECT_STREQ("10.0.0.1", g_dhcpv4bkup_cache[0].val);
}

TEST_F(LanIpWebconfigTest, ProcessRequestSkipsClearingWhenNothingIsStored)
{
    stubSyscfgGet({{"bridge_mode", "0"}});
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).Times(0);

    Sequence sequence;
    expectNewConfigWritten(sequence);
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(BLOB_EXEC_SUCCESS, result->ErrorCode);
    EXPECT_EQ(0, g_numOfbkupCacheParam);
    expectRestartCommands();
}

TEST_F(LanIpWebconfigTest, ProcessRequestReportsClearFailure)
{
    stubSyscfgGet(storedConfig());
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).Times(0);
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(SYSCFG_FAILURE, result->ErrorCode);
    EXPECT_STREQ("sysconfig failure while clearing entries", result->ErrorMsg);
    EXPECT_TRUE(g_commands.empty());
    expectMutexReleased();
}

TEST_F(LanIpWebconfigTest, ProcessRequestReportsApplyFailure)
{
    stubSyscfgGet(storedConfig());
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(_, _)).Times(static_cast<int>(kLanKeyCount))
        .WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).WillOnce(Return(-1));

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(SYSCFG_FAILURE, result->ErrorCode);
    EXPECT_STREQ("sysconfig failure while applying into db", result->ErrorMsg);
    EXPECT_TRUE(g_commands.empty());
    expectMutexReleased();
}

TEST_F(LanIpWebconfigTest, ProcessRequestReportsSynchronizeFailureButStillRestarts)
{
    stubSyscfgGet({{"bridge_mode", "0"}});
    g_sync.lanStatus = ANSC_STATUS_FAILURE;
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).Times(static_cast<int>(kLanKeyCount))
        .WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(0));

    ErrorPtr result(Process_Lan_WebConfigRequest(&lan.doc), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(COSA_SYNCHRONIZE_FAILED, result->ErrorCode);
    EXPECT_STREQ("Sync with Cosa object failure", result->ErrorMsg);
    expectRestartCommands();
}

TEST_F(LanIpWebconfigTest, RollbackRestoresBackupAndRestartsServices)
{
    snprintf(g_dhcpv4bkup_cache[0].cmd, sizeof(g_dhcpv4bkup_cache[0].cmd), "lan_ipaddr");
    snprintf(g_dhcpv4bkup_cache[0].val, sizeof(g_dhcpv4bkup_cache[0].val), "10.0.0.1");
    snprintf(g_dhcpv4bkup_cache[1].cmd, sizeof(g_dhcpv4bkup_cache[1].cmd), "lan_netmask");
    snprintf(g_dhcpv4bkup_cache[1].val, sizeof(g_dhcpv4bkup_cache[1].val), "255.0.0.0");
    g_numOfbkupCacheParam = 2;

    Sequence sequence;
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("lan_ipaddr"), StrEq("10.0.0.1")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("lan_netmask"), StrEq("255.0.0.0")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));

    EXPECT_EQ(0, rollback_Lan());
    expectRestartCommands();
    expectMutexReleased();
}

TEST_F(LanIpWebconfigTest, RollbackReturnsSynchronizeResult)
{
    g_sync.poolStatus = ANSC_STATUS_FAILURE;

    EXPECT_EQ(-1, rollback_Lan());
    expectRestartCommands();
    expectMutexReleased();
}

TEST_F(LanIpWebconfigTest, FreeResourcesDestroysDocumentAndExecData)
{
    execData *data = static_cast<execData *>(calloc(1, sizeof(execData)));
    ASSERT_NE(nullptr, data);
    data->user_data = &lan.doc;

    FreeResources_Lan(data);
    EXPECT_EQ(1, g_destroyCount);
    EXPECT_EQ(&lan.doc, g_destroyedDoc);
}

TEST_F(LanIpWebconfigTest, FreeResourcesToleratesMissingDocument)
{
    FreeResources_Lan(nullptr);
    EXPECT_EQ(0, g_destroyCount);

    execData *data = static_cast<execData *>(calloc(1, sizeof(execData)));
    ASSERT_NE(nullptr, data);
    FreeResources_Lan(data);
    EXPECT_EQ(0, g_destroyCount);
}

} // namespace

// Definitions for the COSA data model and document helpers the real file links against but that
// are not part of this test binary.
extern "C" {

void landoc_destroy(landoc_t *d)
{
    g_destroyedDoc = d;
    ++g_destroyCount;
}

void macbindingdoc_destroy(void *)
{
}

PCOSA_CONTEXT_LINK_OBJECT CosaSListGetEntryByInsNum(PSLIST_HEADER, ULONG)
{
    // Dhcpv4_Lan_Synchronize() looks up the LAN management entry first, then the DHCP pool.
    return g_sync.lookups++ == 0 ? g_sync.lanLink : g_sync.poolLink;
}

ANSC_STATUS CosaDmlLanMngm_GetEntryByIndex(ULONG, void *)
{
    return g_sync.lanStatus;
}

ANSC_STATUS CosaDmlDhcpsGetPool(ANSC_HANDLE, ULONG, PCOSA_DML_DHCPS_POOL_FULL)
{
    return g_sync.poolStatus;
}

ANSC_STATUS CosaDhcpv4RegSetDhcpv4Info(ANSC_HANDLE)
{
    return ANSC_STATUS_SUCCESS;
}

ULONG CosaDmlDhcpsGetNumberOfSaddr(ANSC_HANDLE, ULONG)
{
    return 0;
}

ANSC_STATUS CosaDmlDhcpsGetSaddr(ANSC_HANDLE, ULONG, ULONG, PCOSA_DML_DHCPS_SADDR)
{
    return ANSC_STATUS_SUCCESS;
}

ANSC_STATUS CosaDmlDhcpsSetSaddrValues(ANSC_HANDLE, ULONG, ULONG, ULONG, char *)
{
    return ANSC_STATUS_SUCCESS;
}

}
