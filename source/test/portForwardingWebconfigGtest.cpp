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

#include "pandmssp_mock.h"
#include <memory>
#include <limits>
#include <cerrno>

extern "C" {
#include "cosa_webconfig_api.h"
int process_portmappingdoc(portmappingdoc_t *document, int count, ...);
int CheckIfIpIsValid(char *ipAddress);
int CheckIfPortsAreValid(char *port, char *port_end_range);
// Renamed in Makefile.am because cosaWebconfigApisMock.cpp already defines the originals.
int real_get_base64_decodedbuffer(char *pString, char **buffer, int *size);
msgpack_unpack_return real_get_msgpack_unpack_status(char *decodedbuf, int size);
}

using namespace testing;

extern SyscfgMock *g_syscfgMock;
extern SafecLibMock *g_safecLibMock;
extern base64Mock *g_base64Mock;
extern msgpackMock *g_msgpackMock;
extern webconfigFwMock *g_webconfigFwMock;
extern parodusInterfaceMock *g_parodusInterfaceMock;
extern helpersMock *g_helpersMock;

// Newer syscfg headers inline syscfg_set() into syscfg_set_ns(), which the mock library lacks.
extern "C" int __wrap_syscfg_set_ns(const char *ns, const char *name, const char *value)
{
    return g_syscfgMock->syscfg_set(ns, name, value);
}

class PortForwardingPlatformMock {
public:
    MOCK_METHOD1(runCommand, int(const char *));
    MOCK_METHOD2(overlapsManagementPort, int(int, int));
    MOCK_METHOD0(initMaster, void());
};

static PortForwardingPlatformMock *g_portForwardingPlatformMock = nullptr;

// Never execute firewall or hotspot commands on the host running the tests.
extern "C" int __real_system(const char *command);

// Lets other suites (e.g. lanIpWebconfigGtest.cpp) capture system() calls through the same wrap.
int (*g_systemHook)(const char *) = nullptr;

// The link-time wraps apply to the whole binary, so other suites fall through to the real system()
// call; initMultiCompMaster has no definition in the test libraries, so it is a no-op there.
extern "C" int __wrap_system(const char *command)
{
    if (g_systemHook)
        return g_systemHook(command);
    if (!g_portForwardingPlatformMock)
        return __real_system(command);
    return g_portForwardingPlatformMock->runCommand(command);
}

extern "C" int IsPortOverlapWithManagementAccess(int start, int end)
{
    return g_portForwardingPlatformMock->overlapsManagementPort(start, end);
}

extern "C" void __wrap_initMultiCompMaster(void)
{
    if (g_portForwardingPlatformMock)
        g_portForwardingPlatformMock->initMaster();
}

namespace {

int copyString(char *destination, size_t size, const char *source)
{
    const int written = snprintf(destination, size, "%s", source);
    return written < 0 || static_cast<size_t>(written) >= size ? ESNOSPC : EOK;
}

using ErrorPtr = std::unique_ptr<Err, decltype(&free)>;

class PortForwardingWebconfigTest : public PandMSSPTestFixture {
protected:
    StrictMock<PortForwardingPlatformMock> platform;
    char ip[40] = "192.168.1.10";
    char enable[2] = "1";
    char start[8] = "8080";
    char end[8] = "8080";
    char protocol[16] = "TCP";
    char description[32] = "test-rule";
    portdoc_t entry{};
    portmappingdoc_t document{};

    void SetUp() override
    {
        g_portForwardingPlatformMock = &platform;
        entry = {ip, enable, end, protocol, description, start};
        document.entries = &entry;
        document.entries_count = 1;

        EXPECT_CALL(*g_safecLibMock, strcpy_s(_, _, _)).Times(AnyNumber())
            .WillRepeatedly(Invoke(copyString));
        EXPECT_CALL(*g_safecLibMock, _strcpy_s_chk(_, _, _, _)).Times(AnyNumber())
            .WillRepeatedly(Invoke([](char *dst, size_t size, const char *src, size_t) {
                return copyString(dst, size, src);
            }));
        EXPECT_CALL(*g_safecLibMock, sprintf_s(_, _, _)).Times(AnyNumber())
            .WillRepeatedly(Invoke([](char *dst, size_t size, const char *formatted) {
                return copyString(dst, size, formatted) == EOK ? static_cast<int>(strlen(dst)) : -1;
            }));
        EXPECT_CALL(*g_safecLibMock, _sprintf_s_chk(_, _, _, _)).Times(AnyNumber())
            .WillRepeatedly(Invoke([](char *dst, size_t size, size_t, const char *formatted) {
                return copyString(dst, size, formatted) == EOK ? static_cast<int>(strlen(dst)) : -1;
            }));

        clear_pf_cache(pf_cache);
        clear_pf_cache(pf_cache_bkup);
        const char zero[] = "0";
        EXPECT_CALL(*g_syscfgMock, syscfg_get(_, _, _, _)).Times(3)
            .WillRepeatedly(DoAll(SetArrayArgument<2>(zero, zero + sizeof(zero)), Return(0)));
        init_pf_cache(pf_cache);
        ASSERT_TRUE(Mock::VerifyAndClearExpectations(g_syscfgMock));
    }

    void TearDown() override
    {
        g_portForwardingPlatformMock = nullptr;
        clear_pf_cache(pf_cache);
        clear_pf_cache(pf_cache_bkup);
    }

    void allowValidRule()
    {
        EXPECT_CALL(platform, overlapsManagementPort(atoi(start), atoi(end)))
            .WillOnce(Return(0));
    }

    void expectNatBackup()
    {
        EXPECT_CALL(*g_syscfgMock, syscfg_get(IsNull(), StrEq("PortRangeForwardCount"), _, _))
            .WillOnce(Invoke([](const char *, const char *, char *value, int size) {
                return copyString(value, size, "0") == EOK ? 0 : -1;
            }));
    }

    void expectOldCacheCleared(int firewallRestarts = 1)
    {
        EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), _)).Times(2)
            .WillRepeatedly(Return(0));
        EXPECT_CALL(platform, runCommand(StrEq("sysevent set firewall-restart")))
            .Times(firewallRestarts).WillRepeatedly(Return(0));
    }

    void expectCacheValue(const char *key, const char *value)
    {
        for (const auto &item : pf_cache) {
            if (strcmp(item.cmd, key) == 0) {
                EXPECT_STREQ(value, item.val) << key;
                return;
            }
        }
        ADD_FAILURE() << "Missing cache key: " << key;
    }
};

TEST_F(PortForwardingWebconfigTest, SinglePortRuleCreatesExpectedCache)
{
    allowValidRule();
    ASSERT_EQ(0, set_portmap_conf(&document));
    expectCacheValue("SinglePortForward_1", "spf_1");
    expectCacheValue("spf_1::external_port", "8080");
    expectCacheValue("spf_1::to_ip", ip);
    expectCacheValue("spf_1::name", description);
    expectCacheValue("spf_1::enabled", "1");
    expectCacheValue("spf_1::protocol", "tcp");
    expectCacheValue("spf_1::internal_port", "0");
    expectCacheValue("SinglePortForwardCount", "1");
    expectCacheValue("PortRangeForwardCount", "0");
}

TEST_F(PortForwardingWebconfigTest, RangeRuleCreatesExpectedCache)
{
    strcpy(end, "8090");
    strcpy(protocol, "UDP/TCP");
    allowValidRule();
    ASSERT_EQ(0, set_portmap_conf(&document));
    expectCacheValue("PortRangeForward_1", "pfr_1");
    expectCacheValue("pfr_1::external_port_range", "8080 8090");
    expectCacheValue("pfr_1::public_ip", "0.0.0.0");
    expectCacheValue("pfr_1::internal_port_range_size", "0");
    expectCacheValue("pfr_1::protocol", "both");
    expectCacheValue("SinglePortForwardCount", "0");
    expectCacheValue("PortRangeForwardCount", "1");
}

TEST_F(PortForwardingWebconfigTest, EmptyDocumentClearsRuleCounts)
{
    document.entries_count = 0;
    ASSERT_EQ(0, set_portmap_conf(&document));
    expectCacheValue("SinglePortForwardCount", "0");
    expectCacheValue("PortRangeForwardCount", "0");
}

struct InvalidRule {
    const char *ip;
    const char *start;
    const char *end;
    const char *protocol;
    int error;
    const char *message;
};

class InvalidPortForwardingTest : public PortForwardingWebconfigTest,
                                  public WithParamInterface<InvalidRule> {};

TEST_P(InvalidPortForwardingTest, RequestReportsValidationFailureWithoutApplying)
{
    const auto &rule = GetParam();
    strcpy(ip, rule.ip);
    strcpy(start, rule.start);
    strcpy(end, rule.end);
    strcpy(protocol, rule.protocol);
    if (rule.error == INVALID_PROTOCOL)
        allowValidRule();

    expectNatBackup();
    expectOldCacheCleared(2);
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(2).WillRepeatedly(Return(0));
    // The restored backup is the initial cache: two unnamed entries with value "0".
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, StrEq("0")))
        .Times(2).WillRepeatedly(Return(0));
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(rule.error, result->ErrorCode);
    EXPECT_STREQ(rule.message, result->ErrorMsg);
}

INSTANTIATE_TEST_SUITE_P(InvalidRules, InvalidPortForwardingTest, Values(
    InvalidRule{"999.1.1.1", "8080", "8080", "TCP", INVALID_IP, "Invalid IP"},
    InvalidRule{"192.168.1.10", "", "8080", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "8080", "", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "0", "8080", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "8080", "65536", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "8090", "8080", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "80x", "8080", "TCP", INVALID_PORT, "Invalid Port"},
    InvalidRule{"192.168.1.10", "8080", "8080", "ICMP", INVALID_PROTOCOL, "Invalid Protocol"}
));

TEST_F(PortForwardingWebconfigTest, ManagementPortOverlapIsRejected)
{
    EXPECT_CALL(platform, overlapsManagementPort(8080, 8080)).WillOnce(Return(1));
    EXPECT_EQ(INVALID_PORT, set_portmap_conf(&document));
}

TEST_F(PortForwardingWebconfigTest, PortValidationAcceptsBoundaryValues)
{
    char minimum[] = "1";
    char maximum[] = "65535";
    EXPECT_EQ(0, CheckIfPortsAreValid(minimum, minimum));
    EXPECT_EQ(0, CheckIfPortsAreValid(maximum, maximum));
    EXPECT_EQ(0, CheckIfPortsAreValid(minimum, maximum));
}

TEST_F(PortForwardingWebconfigTest, IpValidationAcceptsIpv4AndIpv6)
{
    char ipv6[] = "2001:db8::1";
    EXPECT_EQ(VALID_IP, CheckIfIpIsValid(ip));
    EXPECT_EQ(VALID_IP, CheckIfIpIsValid(ipv6));
}

TEST_F(PortForwardingWebconfigTest, RequestAppliesRuleAndEnablesForwarding)
{
    expectNatBackup();
    Sequence sequence;
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), _))
        .Times(2).InSequence(sequence).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(platform, runCommand(StrEq("sysevent set firewall-restart")))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(platform, overlapsManagementPort(8080, 8080))
        .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set(StrEq("CosaNAT"), StrEq("port_forward_enabled"), StrEq("1")))
        .InSequence(sequence).WillOnce(Return(0));
    const t_cache expected[] = {
        {"SinglePortForward_1", "spf_1"},
        {"spf_1::external_port", "8080"},
        {"spf_1::to_ip", "192.168.1.10"},
        {"spf_1::name", "test-rule"},
        {"spf_1::enabled", "1"},
        {"spf_1::protocol", "tcp"},
        {"spf_1::internal_port", "0"},
        {"spf_1::to_ipv6", "x"},
        {"spf_1::prev_rule_enabled_state", "1"},
        {"SinglePortForwardCount", "1"},
        {"PortRangeForwardCount", "0"}
    };
    for (const auto &item : expected)
        EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq(item.cmd), StrEq(item.val)))
            .InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).InSequence(sequence).WillOnce(Return(0));
    EXPECT_CALL(platform, runCommand(StrEq("sysevent set firewall-restart")))
        .InSequence(sequence).WillOnce(Return(0));

    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    ASSERT_EQ(BLOB_EXEC_SUCCESS, result->ErrorCode) << result->ErrorMsg;
    expectCacheValue("spf_1::external_port", "8080");
}

TEST_F(PortForwardingWebconfigTest, EmptyRequestDisablesPreviouslyEnabledForwarding)
{
    const char one[] = "1";
    const char zero[] = "0";
    EXPECT_CALL(*g_syscfgMock, syscfg_get(StrEq("CosaNAT"), StrEq("port_forward_enabled"), _, _))
        .WillOnce(DoAll(SetArrayArgument<2>(one, one + sizeof(one)), Return(0)));
    EXPECT_CALL(*g_syscfgMock, syscfg_get(IsNull(), _, _, _)).Times(2)
        .WillRepeatedly(DoAll(SetArrayArgument<2>(zero, zero + sizeof(zero)), Return(0)));
    init_pf_cache(pf_cache);
    document.entries_count = 0;
    expectNatBackup();

    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), _)).Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(platform, runCommand(StrEq("sysevent set firewall-restart")))
        .Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set(StrEq("CosaNAT"), StrEq("port_forward_enabled"), StrEq("0")))
        .WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("SinglePortForwardCount"), StrEq("0")))
        .WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("PortRangeForwardCount"), StrEq("0")))
        .WillOnce(Return(0));
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(BLOB_EXEC_SUCCESS, result->ErrorCode);
}

TEST_F(PortForwardingWebconfigTest, RequestReportsOldCacheUnsetFailure)
{
    expectNatBackup();
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), _)).WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);
    EXPECT_CALL(*g_syscfgMock, syscfg_set(_, _, _)).Times(0);
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).Times(0);
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(SYSCFG_FAILURE, result->ErrorCode);
    EXPECT_STREQ("sysconfig failure while clearing old entries", result->ErrorMsg);
}

TEST_F(PortForwardingWebconfigTest, RequestReportsOldCacheCommitFailure)
{
    expectNatBackup();
    EXPECT_CALL(*g_syscfgMock, syscfg_unset(IsNull(), _)).Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_set(_, _, _)).Times(0);
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(_, _)).Times(0);
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(SYSCFG_FAILURE, result->ErrorCode);
    EXPECT_STREQ("sysconfig failure while clearing old entries", result->ErrorMsg);
}

TEST_F(PortForwardingWebconfigTest, RequestReportsEnableWriteFailure)
{
    expectNatBackup();
    expectOldCacheCleared();
    allowValidRule();
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set(StrEq("CosaNAT"), StrEq("port_forward_enabled"), StrEq("1")))
        .WillOnce(Return(-1));
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    EXPECT_EQ(SYSCFG_FAILURE, result->ErrorCode);
    EXPECT_STREQ("sysconfig failure while applying", result->ErrorMsg);
}

TEST_F(PortForwardingWebconfigTest, ApplyCacheStopsOnEntryWriteFailure)
{
    t_cache cache[1] = {{"SinglePortForwardCount", "1"}};
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("SinglePortForwardCount"), StrEq("1")))
        .WillOnce(Return(-1));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(0);
    EXPECT_EQ(SYSCFG_FAILURE, apply_pf_cache_ToDB(cache, 1, 0));
}

TEST_F(PortForwardingWebconfigTest, ApplyCacheReportsCommitFailure)
{
    t_cache cache[1] = {{"SinglePortForwardCount", "0"}};
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("SinglePortForwardCount"), StrEq("0")))
        .WillOnce(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(-1));
    EXPECT_EQ(SYSCFG_FAILURE, apply_pf_cache_ToDB(cache, 1, 0));
}

TEST_F(PortForwardingWebconfigTest, RollbackRestoresBackupAfterValidationFailure)
{
    strcpy(pf_cache[0].cmd, "SinglePortForwardCount");
    strcpy(pf_cache[0].val, "0");
    strcpy(pf_cache[1].cmd, "PortRangeForwardCount");
    strcpy(pf_cache[1].val, "0");
    strcpy(ip, "invalid");
    expectNatBackup();
    expectOldCacheCleared(2);
    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("SinglePortForwardCount"), StrEq("0")))
        .Times(2).WillRepeatedly(Return(0));
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns(StrEq("PortRangeForwardCount"), StrEq("0")))
        .Times(2).WillRepeatedly(Return(0));
    ErrorPtr result(Process_PF_WebConfigRequest(&document), &free);
    ASSERT_NE(nullptr, result);
    ASSERT_EQ(INVALID_IP, result->ErrorCode);

    EXPECT_CALL(*g_syscfgMock, syscfg_commit()).WillOnce(Return(0));
    EXPECT_CALL(platform, runCommand(StrEq("sysevent set firewall-restart"))).WillOnce(Return(0));
    EXPECT_EQ(0, rollback_PortForwarding());
    expectCacheValue("SinglePortForwardCount", "0");
    expectCacheValue("PortRangeForwardCount", "0");
}

TEST_F(PortForwardingWebconfigTest, GetBlobVersionReadsPersistedValue)
{
    char subdoc[] = "portforwarding";
    const char version[] = "123";
    EXPECT_CALL(*g_syscfgMock, syscfg_get(IsNull(), StrEq("portforwarding_version"), _, _))
        .WillOnce(DoAll(SetArrayArgument<2>(version, version + sizeof(version)), Return(0)));
    EXPECT_EQ(123u, getBlobVersion(subdoc));
}

TEST_F(PortForwardingWebconfigTest, GetBlobVersionReturnsZeroWhenMissing)
{
    char subdoc[] = "portforwarding";
    EXPECT_CALL(*g_syscfgMock, syscfg_get(IsNull(), StrEq("portforwarding_version"), _, _))
        .WillOnce(Return(-1));
    EXPECT_EQ(0u, getBlobVersion(subdoc));
}

TEST_F(PortForwardingWebconfigTest, SetBlobVersionPersistsFullUint32Range)
{
    char subdoc[] = "portforwarding";
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns_commit(StrEq("portforwarding_version"), StrEq("4294967295")))
        .WillOnce(Return(0));
    EXPECT_EQ(0, setBlobVersion(subdoc, std::numeric_limits<uint32_t>::max()));
}

TEST_F(PortForwardingWebconfigTest, SetBlobVersionReportsPersistenceFailure)
{
    char subdoc[] = "portforwarding";
    EXPECT_CALL(*g_syscfgMock, syscfg_set_nns_commit(StrEq("portforwarding_version"), StrEq("1")))
        .WillOnce(Return(-1));
    EXPECT_EQ(-1, setBlobVersion(subdoc, 1));
}

TEST_F(PortForwardingWebconfigTest, FrameworkRegistersSubdocumentsAndVersionCallbacks)
{
    EXPECT_CALL(*g_webconfigFwMock, register_sub_docs(_, 7, getBlobVersion, setBlobVersion))
        .WillOnce(Invoke([](blobRegInfo *data, int count, getVersion, setVersion) {
            const char *names[] = {"portforwarding", "wan", "macbinding", "lan",
                                   "hotspot", "connectedbuilding", "webui"};
            for (int i = 0; i < count; ++i)
                EXPECT_STREQ(names[i], data[i].subdoc_name);
            free(data);
        }));
    EXPECT_CALL(platform, initMaster()).Times(1);
    webConfigFrameworkInit();
}

TEST_F(PortForwardingWebconfigTest, Base64DecodeRejectsNullArguments)
{
    char input[] = "YWJj";
    char *buffer = nullptr;
    int size = 0;
    EXPECT_CALL(*g_base64Mock, b64_get_decoded_buffer_size(_)).Times(0);
    EXPECT_EQ(-1, real_get_base64_decodedbuffer(nullptr, &buffer, &size));
    EXPECT_EQ(-1, real_get_base64_decodedbuffer(input, nullptr, &size));
    EXPECT_EQ(-1, real_get_base64_decodedbuffer(input, &buffer, nullptr));
}

TEST_F(PortForwardingWebconfigTest, Base64DecodeReturnsAllocatedBytesAndSize)
{
    char input[] = "YWJj";
    const uint8_t decoded[] = {'a', 'b', 'c'};
    char *buffer = nullptr;
    int size = 0;
    EXPECT_CALL(*g_base64Mock, b64_get_decoded_buffer_size(4)).WillOnce(Return(3));
    EXPECT_CALL(*g_base64Mock, b64_decode(_, 4, _))
        .WillOnce(DoAll(SetArrayArgument<2>(decoded, decoded + sizeof(decoded)), Return(3)));
    EXPECT_CALL(*g_parodusInterfaceMock, getCurrentTime(_)).Times(2);
    // Only evaluated as a trace-macro argument, which the trace mock may skip.
    EXPECT_CALL(*g_parodusInterfaceMock, timeValDiff(_, _)).Times(AnyNumber()).WillRepeatedly(Return(0));
    ASSERT_EQ(0, real_get_base64_decodedbuffer(input, &buffer, &size));
    std::unique_ptr<char, decltype(&free)> ownedBuffer(buffer, &free);
    ASSERT_NE(nullptr, ownedBuffer);
    ASSERT_EQ(3, size);
    EXPECT_EQ(0, memcmp(buffer, decoded, sizeof(decoded)));
}

TEST_F(PortForwardingWebconfigTest, MsgpackRejectsMissingInput)
{
    char input[] = "data";
    EXPECT_CALL(*g_msgpackMock, msgpack_zone_init(_, _)).Times(0);
    EXPECT_EQ(MSGPACK_UNPACK_NOMEM_ERROR, real_get_msgpack_unpack_status(nullptr, 4));
    EXPECT_EQ(MSGPACK_UNPACK_NOMEM_ERROR, real_get_msgpack_unpack_status(input, 0));
}

class WebconfigUnpackTest : public PortForwardingWebconfigTest,
                           public WithParamInterface<msgpack_unpack_return> {};

TEST_P(WebconfigUnpackTest, PropagatesUnpackStatusAndDestroysZone)
{
    char input[] = "data";
    InSequence sequence;
    EXPECT_CALL(*g_msgpackMock, msgpack_zone_init(_, 2048)).WillOnce(Return(true));
    EXPECT_CALL(*g_msgpackMock, msgpack_unpack(input, 4, IsNull(), _, _))
        .WillOnce(Return(GetParam()));
    EXPECT_CALL(*g_msgpackMock, msgpack_zone_destroy(_)).Times(1);
    EXPECT_EQ(GetParam(), real_get_msgpack_unpack_status(input, 4));
}

INSTANTIATE_TEST_SUITE_P(UnpackResults, WebconfigUnpackTest, Values(
    MSGPACK_UNPACK_SUCCESS, MSGPACK_UNPACK_EXTRA_BYTES, MSGPACK_UNPACK_CONTINUE,
    MSGPACK_UNPACK_PARSE_ERROR, MSGPACK_UNPACK_NOMEM_ERROR
));

using PortMappingDocPtr = std::unique_ptr<portmappingdoc_t, decltype(&portmappingdoc_destroy)>;

msgpack_object portMappingString(const char *text)
{
    msgpack_object object{};
    object.type = MSGPACK_OBJECT_STR;
    object.via.str.ptr = text;
    object.via.str.size = strlen(text);
    return object;
}

class PortMappingDocTest : public PandMSSPTestFixture {
protected:
    msgpack_object_kv fields[9]{};
    msgpack_object rule{};
    msgpack_object rules{};
    msgpack_object subdoc = portMappingString("portforwarding");
    msgpack_object version{};
    msgpack_object transaction{};
    PortMappingDocPtr parsed{
        static_cast<portmappingdoc_t *>(calloc(1, sizeof(portmappingdoc_t))),
        &portmappingdoc_destroy};

    void SetUp() override
    {
        ASSERT_NE(nullptr, parsed);
        const char *keys[] = {
            "IgnoredField", "InternalClient", "Protocol", "Description",
            "Enable", "ExternalPortEndRange", "ExternalPort"
        };
        const char *values[] = {
            "ignored", "192.168.1.10", "TCP", "test-rule", "1", "8081", "8080"
        };
        // Non-string keys and values must not be interpreted as rule fields.
        fields[0].key.type = MSGPACK_OBJECT_NIL;
        fields[1].key = portMappingString("ExternalPort");
        fields[1].val.type = MSGPACK_OBJECT_NIL;
        for (size_t i = 0; i < 7; ++i) {
            fields[i + 2].key = portMappingString(keys[i]);
            fields[i + 2].val = portMappingString(values[i]);
        }
        rule.type = MSGPACK_OBJECT_MAP;
        rule.via.map.ptr = fields;
        rule.via.map.size = 9;
        rules.type = MSGPACK_OBJECT_ARRAY;
        rules.via.array.ptr = &rule;
        rules.via.array.size = 1;
        version.type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        version.via.u64 = 123;
        transaction.type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        transaction.via.u64 = 456;
    }

    int parse()
    {
        return process_portmappingdoc(parsed.get(), 4, &rules, &subdoc, &version, &transaction);
    }
};

TEST_F(PortMappingDocTest, ConvertDelegatesToHelperAndReturnsDocument)
{
    const char buffer[] = "encoded-document";
    EXPECT_CALL(*g_helpersMock, helper_convert(
        buffer, sizeof(buffer), sizeof(portmappingdoc_t), StrEq("portforwarding"),
        MSGPACK_OBJECT_ARRAY, true, NotNull(), NotNull()))
        .WillOnce(Return(parsed.get()));

    EXPECT_EQ(parsed.get(), portmappingdoc_convert(buffer, sizeof(buffer)));
}

TEST_F(PortMappingDocTest, ConvertPropagatesHelperFailure)
{
    const char buffer[] = "invalid-document";
    EXPECT_CALL(*g_helpersMock, helper_convert(
        buffer, sizeof(buffer), sizeof(portmappingdoc_t), StrEq("portforwarding"),
        MSGPACK_OBJECT_ARRAY, true, NotNull(), NotNull()))
        .WillOnce(Return(nullptr));

    EXPECT_EQ(nullptr, portmappingdoc_convert(buffer, sizeof(buffer)));
}

TEST_F(PortMappingDocTest, ParsesRuleFieldsAndDocumentMetadata)
{
    ASSERT_EQ(0, parse());
    ASSERT_EQ(1u, parsed->entries_count);
    ASSERT_NE(nullptr, parsed->entries);
    EXPECT_STREQ("portforwarding", parsed->subdoc_name);
    EXPECT_EQ(123u, parsed->version);
    EXPECT_EQ(456u, parsed->transaction_id);
    const portdoc_t &entry = parsed->entries[0];
    EXPECT_STREQ("8081", entry.external_port_end_range);
    EXPECT_STREQ("8080", entry.external_port);
    EXPECT_STREQ("192.168.1.10", entry.internal_client);
    EXPECT_STREQ("TCP", entry.protocol);
    EXPECT_STREQ("test-rule", entry.description);
    EXPECT_STREQ("1", entry.enable);
}

TEST_F(PortMappingDocTest, RejectsRuleWithMissingExternalPort)
{
    fields[8].key = portMappingString("UnknownField");
    EXPECT_EQ(-1, parse());
    ASSERT_NE(nullptr, parsed->entries);
    EXPECT_EQ(nullptr, parsed->entries[0].external_port);
}

TEST_F(PortMappingDocTest, RejectsNonMapEntryAfterParsedRule)
{
    msgpack_object entries[] = {rule, {}};
    entries[1].type = MSGPACK_OBJECT_NIL;
    rules.via.array.ptr = entries;
    rules.via.array.size = 2;

    const int result = parse();
    const int parseError = errno;
    EXPECT_EQ(-1, result);
    ASSERT_EQ(2u, parsed->entries_count);
    ASSERT_NE(nullptr, parsed->entries);
    EXPECT_STREQ("8080", parsed->entries[0].external_port);
    EXPECT_EQ(nullptr, parsed->entries[1].external_port);
    EXPECT_STREQ("Invalid 'value' array.", portmappingdoc_strerror(parseError));
}

TEST(PortMappingDocErrorsTest, ReportsKnownAndUnknownErrors)
{
    EXPECT_STREQ("No errors.", portmappingdoc_strerror(HELPERS_OK));
    EXPECT_STREQ("Out of memory.", portmappingdoc_strerror(HELPERS_OUT_OF_MEMORY));
    EXPECT_STREQ("Invalid first element.", portmappingdoc_strerror(HELPERS_INVALID_FIRST_ELEMENT));
    EXPECT_STREQ("Unknown error.", portmappingdoc_strerror(-1));
    portmappingdoc_destroy(nullptr);
}

} // namespace
