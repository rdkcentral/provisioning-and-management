/*****************************************************************************
* If not stated otherwise in this file or this component's LICENSE file the
* following copyright and licenses apply:
*
* Copyright 2025 RDK Management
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
*******************************************************************************/

#include "pandmssp_mock.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

extern "C"
{
    #include <gcov.h>
    #include "cosa_x_rdk_dns_failover_dml.h"
    #include "cosa_x_rdk_dns_failover_apis.h"

    extern char g_t2EventSMarker[128];
    extern char g_t2EventSValue[256];
    extern int  g_t2EventSCount;

    /* Provided by the linker through -Wl,--wrap=<symbol> (see Makefile.am). */
    FILE* __real_fopen(const char* path, const char* mode);
    int   __real_rename(const char* oldPath, const char* newPath);
    int   __real_unlink(const char* path);
    int   __real_open(const char* path, int flags, ...);
}

using namespace testing;

extern SafecLibMock*       g_safecLibMock;
extern SyscfgMock*         g_syscfgMock;
extern SecureWrapperMock*  g_securewrapperMock;

/*
 * File redirection.
 * The module under test uses hardcoded /nvram and /tmp paths. The wrappers below send
 * only those DNS failover paths to a scratch directory; every other path is untouched.
 */
static int CreateScratchDirectoryErrno = 0;

static std::string CreateScratchDirectory()
{
    char path[] = "/tmp/dnsfo_ut_XXXXXX";
    char* created = mkdtemp(path);
    if (!created)
    {
        CreateScratchDirectoryErrno = errno;
        return "";
    }
    return created;
}

static const std::string g_dnsfoScratchDir = CreateScratchDirectory();
static const std::string g_dnsfoConf =
    g_dnsfoScratchDir.empty() ? "" : g_dnsfoScratchDir + "/dns_failover.conf";
static const std::string g_dnsfoConfTmp =
    g_dnsfoScratchDir.empty() ? "" : g_dnsfoScratchDir + "/dns_failover.conf.tmp";
static const std::string g_dnsfoPid =
    g_dnsfoScratchDir.empty() ? "" : g_dnsfoScratchDir + "/dns_failover_manager.pid";
static const std::string g_dnsfoStatus =
    g_dnsfoScratchDir.empty() ? "" : g_dnsfoScratchDir + "/dns_failover_status.txt";

#define DNSFO_SCRATCH_DIR g_dnsfoScratchDir.c_str()
#define DNSFO_CONF        g_dnsfoConf.c_str()
#define DNSFO_CONF_TMP    g_dnsfoConfTmp.c_str()
#define DNSFO_PID         g_dnsfoPid.c_str()
#define DNSFO_STATUS      g_dnsfoStatus.c_str()

struct ScratchDirectoryCleanup
{
    ~ScratchDirectoryCleanup()
    {
        if (!g_dnsfoScratchDir.empty())
            rmdir(g_dnsfoScratchDir.c_str());
    }
};

static ScratchDirectoryCleanup g_scratchDirectoryCleanup;

static std::string g_failFopenPath;
static int         g_failFopenErrno = 0;
static std::string g_failRenamePath;
static bool        g_failOpenDir = false;

static std::string RedirectPath(const char* path)
{
    std::string p(path ? path : "");

    if (p == "/nvram") return DNSFO_SCRATCH_DIR;
    if (p.compare(0, 7, "/nvram/") == 0) return std::string(DNSFO_SCRATCH_DIR) + p.substr(6);
    if (p == "/tmp/dns_failover_status.txt" || p == "/tmp/dns_failover_manager.pid")
    {
        return std::string(DNSFO_SCRATCH_DIR) + p.substr(4);
    }
    return p;
}

extern "C" FILE* __wrap_fopen(const char* path, const char* mode)
{
    FILE* f;
    int savedErrno;
    {
        std::string target = RedirectPath(path);

        if (!g_failFopenPath.empty() && target == g_failFopenPath)
        {
            errno = g_failFopenErrno;
            return NULL;
        }
        f = __real_fopen(target.c_str(), mode);
        savedErrno = errno;
    }
    errno = savedErrno;
    return f;
}

extern "C" int __wrap_rename(const char* oldPath, const char* newPath)
{
    int rc;
    int savedErrno;
    {
        std::string from = RedirectPath(oldPath);
        std::string to = RedirectPath(newPath);

        if (!g_failRenamePath.empty() && to == g_failRenamePath)
        {
            errno = EIO;
            return -1;
        }
        rc = __real_rename(from.c_str(), to.c_str());
        savedErrno = errno;
    }
    errno = savedErrno;
    return rc;
}

extern "C" int __wrap_unlink(const char* path)
{
    int rc;
    int savedErrno;
    {
        std::string target = RedirectPath(path);
        rc = __real_unlink(target.c_str());
        savedErrno = errno;
    }
    errno = savedErrno;
    return rc;
}

extern "C" int __wrap_open(const char* path, int flags, ...)
{
    int mode = 0;
    int rc;
    int savedErrno;

    if (flags & O_CREAT)
    {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }

    {
        std::string target = RedirectPath(path);

        if (g_failOpenDir && target == DNSFO_SCRATCH_DIR)
        {
            errno = EACCES;
            return -1;
        }
        rc = __real_open(target.c_str(), flags, mode);
        savedErrno = errno;
    }
    errno = savedErrno;
    return rc;
}

/* Test helpers */

static errno_t RealStrcpyS(char* dest, rsize_t max, const char* src, size_t)
{
    if (!dest || !src) return ESNULLP;
    if (strlen(src) >= max) return ESNOSPC;
    strcpy(dest, src);
    return EOK;
}

static void WriteTextFile(const char* path, const std::string& content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
    ASSERT_GE(fd, 0) << "open failed for " << path << ": " << strerror(errno);

    FILE* f = fdopen(fd, "w");
    if (!f)
    {
        const int savedErrno = errno;
        close(fd);
        errno = savedErrno;
        FAIL() << "fdopen failed for " << path << ": " << strerror(errno);
        return;
    }

    EXPECT_EQ(fwrite(content.data(), 1, content.size(), f), content.size());
    EXPECT_EQ(fclose(f), 0);
}

static std::string ReadTextFile(const char* path)
{
    std::string out;
    char buf[256];
    size_t n;
    FILE* f = fopen(path, "r");

    if (!f) return out;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return out;
}

static bool FileExists(const char* path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static DNS_FAILOVER_CONFIG DefaultConfig()
{
    DNS_FAILOVER_CONFIG c;
    memset(&c, 0, sizeof(c));
    c.Enable = 1;
    strcpy(c.ResolverSource, "/etc/resolv.conf");
    c.ReplyDeadline = 2000;
    c.FailureEpisodeGap = 5000;
    c.FailureThreshold = 3;
    c.MonitorTick = 250;
    c.VerifyTimeout = 1500;
    c.VerifyAttempts = 1;
    c.VerifyCooldown = 10000;
    c.RecoveryInitial = 15000;
    c.RecoveryMax = 60000;
    c.RecoverySuccessThreshold = 2;
    c.ResolverReload = 5000;
    return c;
}

static void SetBoth(const DNS_FAILOVER_CONFIG& c)
{
    *DNSFailover_GetActiveConfig() = c;
    *DNSFailover_GetCandidateConfig() = c;
}

static void ClearTelemetry()
{
    g_t2EventSCount = 0;
    g_t2EventSMarker[0] = '\0';
    g_t2EventSValue[0] = '\0';
}

/* Makes sure the module finished its one-time load, then forces a known state. */
static void PrimeState(const DNS_FAILOVER_CONFIG& c)
{
    DNSFailover_EnsureLoaded();
    SetBoth(c);
    ClearTelemetry();
}

static void ExpectDeviceMode(const char* mode)
{
    EXPECT_CALL(*g_syscfgMock, syscfg_get(_, StrEq("Device_Mode"), _, _))
        .WillOnce(DoAll(SetArrayArgument<2>(mode, mode + strlen(mode) + 1), Return(0)));
}

static const char* kStartCmd = "systemctl --no-block start dns-failover-manager.service";
static const char* kStopCmd  = "systemctl --no-block stop dns-failover-manager.service unbound.service";

static volatile sig_atomic_t g_sigusr1Count = 0;
static void Sigusr1Handler(int) { g_sigusr1Count++; }
static int SigusrCount() { return (int)g_sigusr1Count; }

static void CleanScratchFiles()
{
    if (g_dnsfoScratchDir.empty())
        return;
    unlink(DNSFO_CONF);
    unlink(DNSFO_CONF_TMP);
    unlink(DNSFO_PID);
    unlink(DNSFO_STATUS);
}

static int FinishFreshLoadChild(int result)
{
    CleanScratchFiles();
    if (!g_dnsfoScratchDir.empty())
        rmdir(g_dnsfoScratchDir.c_str());
    __gcov_dump();
    return result;
}

class DNSFailoverTest : public PandMSSPTestFixture
{
protected:
    struct sigaction oldAction;
    bool signalHandlerSaved = false;

    void SetUp() override
    {
        signalHandlerSaved = false;
        ASSERT_FALSE(g_dnsfoScratchDir.empty())
            << "mkdtemp failed: " << strerror(CreateScratchDirectoryErrno);
        PandMSSPTestFixture::SetUp();
        CleanFiles();
        g_failFopenPath.clear();
        g_failFopenErrno = 0;
        g_failRenamePath.clear();
        g_failOpenDir = false;
        ClearTelemetry();

        /* The shared safec mock does not copy anything by default */
        EXPECT_CALL(*g_safecLibMock, _strcpy_s_chk(_, _, _, _))
            .WillRepeatedly(Invoke(RealStrcpyS));

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = Sigusr1Handler;
        ASSERT_EQ(sigaction(SIGUSR1, &sa, &oldAction), 0)
            << "sigaction failed: " << strerror(errno);
        signalHandlerSaved = true;
        g_sigusr1Count = 0;
    }

    void TearDown() override
    {
        if (signalHandlerSaved)
            sigaction(SIGUSR1, &oldAction, NULL);
        g_failFopenPath.clear();
        g_failRenamePath.clear();
        g_failOpenDir = false;
        CleanFiles();
        PandMSSPTestFixture::TearDown();
    }

    void CleanFiles()
    {
        CleanScratchFiles();
    }
};

/*
 * The cases below each need a brand new "first load", so every one runs in a fresh copy of
 * the test binary (gtest "threadsafe" death test style re-executes it), where the private
 * loaded flag is still FALSE. The child exits 0 when all checks pass.
 */
#define CHILD_CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "CHILD_CHECK failed: %s (line %d)\n", #cond, __LINE__); return FinishFreshLoadChild(1); } } while (0)

static int ChildFirstLoadOverrideFile()
{
    WriteTextFile(DNSFO_CONF,
        "Enable=0\n"
        "ResolverSource=/tmp/custom_resolv.conf\n"
        "ReplyDeadline=3000\n"
        "FailureEpisodeGap=5000\n"
        "FailureThreshold=3\n"
        "MonitorTick=250\n"
        "VerifyTimeout=1500\n"
        "VerifyAttempts=1\n"
        "VerifyCooldown=10000\n"
        "RecoveryInitial=15000\n"
        "RecoveryMax=60000\n"
        "RecoverySuccessThreshold=2\n"
        "ResolverReload=5000\n");
    ClearTelemetry();

    ULONG value = 0;
    CHILD_CHECK(DNSFailover_GetParamUlongValue(NULL, (char*)"ReplyDeadline", &value));
    CHILD_CHECK(value == 3000UL);
    CHILD_CHECK(DNSFailover_GetActiveConfig()->Enable == 0UL);
    CHILD_CHECK(strcmp(DNSFailover_GetActiveConfig()->ResolverSource,
                       "/tmp/custom_resolv.conf") == 0);
    CHILD_CHECK(strcmp(g_t2EventSMarker, DNS_FAILOVER_T2_DISABLED) == 0);
    CHILD_CHECK(strcmp(g_t2EventSValue, "override") == 0);
    return FinishFreshLoadChild(0);
}

static int ChildFirstLoadNoFile()
{
    unlink(DNSFO_CONF);
    ClearTelemetry();

    DNSFailover_EnsureLoaded();

    DNS_FAILOVER_CONFIG* active = DNSFailover_GetActiveConfig();
    CHILD_CHECK(active->Enable == 1UL);
    CHILD_CHECK(strcmp(active->ResolverSource, "/etc/resolv.conf") == 0);
    CHILD_CHECK(active->ReplyDeadline == 2000UL);
    CHILD_CHECK(memcmp(active, DNSFailover_GetCandidateConfig(), sizeof(*active)) == 0);
    CHILD_CHECK(g_t2EventSCount == 1);
    CHILD_CHECK(strcmp(g_t2EventSMarker, DNS_FAILOVER_T2_ENABLED) == 0);
    CHILD_CHECK(strcmp(g_t2EventSValue, "default") == 0);
    return FinishFreshLoadChild(0);
}

static int ChildFirstLoadUnparsableFile()
{
    WriteTextFile(DNSFO_CONF, "this line has no separator\n");
    ClearTelemetry();

    DNSFailover_EnsureLoaded();

    DNS_FAILOVER_CONFIG* active = DNSFailover_GetActiveConfig();
    CHILD_CHECK(active->Enable == 1UL);
    CHILD_CHECK(active->ReplyDeadline == 2000UL);
    CHILD_CHECK(memcmp(active, DNSFailover_GetCandidateConfig(), sizeof(*active)) == 0);
    /* one rejected event, then the enabled event for the fallback defaults */
    CHILD_CHECK(g_t2EventSCount == 2);
    CHILD_CHECK(strcmp(g_t2EventSMarker, DNS_FAILOVER_T2_ENABLED) == 0);
    CHILD_CHECK(strcmp(g_t2EventSValue, "default") == 0);
    return FinishFreshLoadChild(0);
}

static int ChildFirstLoadInvalidValues()
{
    WriteTextFile(DNSFO_CONF, "ReplyDeadline=0\n");
    ClearTelemetry();

    DNSFailover_EnsureLoaded();

    DNS_FAILOVER_CONFIG* active = DNSFailover_GetActiveConfig();
    CHILD_CHECK(active->ReplyDeadline == 2000UL);
    CHILD_CHECK(memcmp(active, DNSFailover_GetCandidateConfig(), sizeof(*active)) == 0);
    CHILD_CHECK(g_t2EventSCount == 2);
    CHILD_CHECK(strcmp(g_t2EventSValue, "default") == 0);
    return FinishFreshLoadChild(0);
}

static int ChildFirstLoadEnabledOverride()
{
    WriteTextFile(DNSFO_CONF, "Enable=1\nReplyDeadline=3000\n");
    ClearTelemetry();

    DNSFailover_EnsureLoaded();

    DNS_FAILOVER_CONFIG* active = DNSFailover_GetActiveConfig();
    CHILD_CHECK(active->Enable == 1UL);
    CHILD_CHECK(active->ReplyDeadline == 3000UL);
    CHILD_CHECK(memcmp(active, DNSFailover_GetCandidateConfig(), sizeof(*active)) == 0);
    CHILD_CHECK(g_t2EventSCount == 1);
    CHILD_CHECK(strcmp(g_t2EventSMarker, DNS_FAILOVER_T2_ENABLED) == 0);
    CHILD_CHECK(strcmp(g_t2EventSValue, "override") == 0);
    return FinishFreshLoadChild(0);
}

static int ChildSecondLoadIsNoop()
{
    unlink(DNSFO_CONF);
    DNSFailover_EnsureLoaded();
    ClearTelemetry();

    /* a bad file must be ignored once the module is loaded */
    WriteTextFile(DNSFO_CONF, "ReplyDeadline=0\n");
    DNSFailover_GetActiveConfig()->ReplyDeadline = 4321;
    DNSFailover_EnsureLoaded();

    CHILD_CHECK(DNSFailover_GetActiveConfig()->ReplyDeadline == 4321UL);
    CHILD_CHECK(g_t2EventSCount == 0);
    return FinishFreshLoadChild(0);
}

class DNSFailoverFreshLoadTest : public DNSFailoverTest
{
protected:
    void SetUp() override
    {
        DNSFailoverTest::SetUp();
        savedStyle = ::testing::FLAGS_gtest_death_test_style;
        ::testing::FLAGS_gtest_death_test_style = "threadsafe";
    }

    void TearDown() override
    {
        ::testing::FLAGS_gtest_death_test_style = savedStyle;
        DNSFailoverTest::TearDown();
    }

    std::string savedStyle;
};

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_FirstLoad_UsesOverrideFile)
{
    EXPECT_EXIT(_exit(ChildFirstLoadOverrideFile()), ::testing::ExitedWithCode(0), "");
}

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_NoFile_UsesDefaults)
{
    EXPECT_EXIT(_exit(ChildFirstLoadNoFile()), ::testing::ExitedWithCode(0), "");
}

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_UnparsableFile_FallsBackToDefaults)
{
    EXPECT_EXIT(_exit(ChildFirstLoadUnparsableFile()), ::testing::ExitedWithCode(0), "");
}

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_InvalidValues_FallsBackToDefaults)
{
    EXPECT_EXIT(_exit(ChildFirstLoadInvalidValues()), ::testing::ExitedWithCode(0), "");
}

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_EnabledOverride_UsesFileValues)
{
    EXPECT_EXIT(_exit(ChildFirstLoadEnabledOverride()), ::testing::ExitedWithCode(0), "");
}

TEST_F(DNSFailoverFreshLoadTest, EnsureLoaded_SecondCall_DoesNotReload)
{
    EXPECT_EXIT(_exit(ChildSecondLoadIsNoop()), ::testing::ExitedWithCode(0), "");
}

/* ---------------- apis.c helpers ---------------- */

TEST_F(DNSFailoverTest, ParseUlong_ValidNumber_Success)
{
    ULONG v = 0;
    EXPECT_TRUE(DNSFailover_ParseUlong("12345", &v));
    EXPECT_EQ(v, 12345UL);
}

TEST_F(DNSFailoverTest, ParseUlong_InvalidInputs_Fail)
{
    ULONG v = 7;
    EXPECT_FALSE(DNSFailover_ParseUlong(NULL, &v));
    EXPECT_FALSE(DNSFailover_ParseUlong("", &v));
    EXPECT_FALSE(DNSFailover_ParseUlong("-1", &v));
    EXPECT_FALSE(DNSFailover_ParseUlong("12a", &v));
    EXPECT_FALSE(DNSFailover_ParseUlong("99999999999999999999999999", &v));
    EXPECT_FALSE(DNSFailover_ParseUlong("5", NULL));
    EXPECT_EQ(v, 7UL);
}

TEST_F(DNSFailoverTest, CopyString_Success)
{
    char dst[16] = {0};
    EXPECT_TRUE(DNSFailover_CopyString(dst, sizeof(dst), "hello"));
    EXPECT_STREQ(dst, "hello");
}

TEST_F(DNSFailoverTest, CopyString_SafecFailure_ReturnsFalse)
{
    char dst[16] = {0};
    EXPECT_CALL(*g_safecLibMock, _strcpy_s_chk(_, _, _, _)).WillOnce(Return(ESNOSPC));
    EXPECT_FALSE(DNSFailover_CopyString(dst, sizeof(dst), "hello"));
}

TEST_F(DNSFailoverTest, ReturnString_Success)
{
    char dst[16] = {0};
    ULONG size = sizeof(dst);
    EXPECT_EQ(DNSFailover_ReturnString("abc", dst, &size), 0UL);
    EXPECT_STREQ(dst, "abc");
}

TEST_F(DNSFailoverTest, ReturnString_BufferTooSmall_ReportsRequiredSize)
{
    char dst[4] = {0};
    ULONG size = 2;
    EXPECT_EQ(DNSFailover_ReturnString("abcdef", dst, &size), 1UL);
    EXPECT_EQ(size, 7UL);
}

TEST_F(DNSFailoverTest, ReturnString_NullArguments_Fail)
{
    char dst[8];
    ULONG size = sizeof(dst);
    EXPECT_EQ(DNSFailover_ReturnString(NULL, dst, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailover_ReturnString("a", NULL, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailover_ReturnString("a", dst, NULL), (ULONG)-1);
}

TEST_F(DNSFailoverTest, UlongByName_AllParameters_RoundTrip)
{
    static const char* names[] = {
        "Enable", "ReplyDeadline", "FailureEpisodeGap", "FailureThreshold", "MonitorTick",
        "VerifyTimeout", "VerifyAttempts", "VerifyCooldown", "RecoveryInitial", "RecoveryMax",
        "RecoverySuccessThreshold", "ResolverReload"
    };
    DNS_FAILOVER_CONFIG c = DefaultConfig();

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        ULONG out = 0;
        EXPECT_TRUE(DNSFailover_SetUlongByName(&c, names[i], 100 + i)) << names[i];
        EXPECT_TRUE(DNSFailover_GetUlongByName(&c, names[i], &out)) << names[i];
        EXPECT_EQ(out, 100 + i) << names[i];
    }
}

TEST_F(DNSFailoverTest, UlongByName_UnknownName_Fail)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    ULONG out = 0;
    EXPECT_FALSE(DNSFailover_SetUlongByName(&c, "Bogus", 1));
    EXPECT_FALSE(DNSFailover_GetUlongByName(&c, "Bogus", &out));
}

TEST_F(DNSFailoverTest, ValidateConfig_Defaults_Pass)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    const char* invalid = NULL;
    EXPECT_TRUE(DNSFailover_ValidateConfig(&c, &invalid));
    EXPECT_TRUE(invalid == NULL);
}

TEST_F(DNSFailoverTest, ValidateConfig_ZeroValues_ReportOffendingParameter)
{
    static const char* names[] = {
        "ReplyDeadline", "FailureEpisodeGap", "FailureThreshold", "MonitorTick", "VerifyTimeout",
        "VerifyAttempts", "VerifyCooldown", "RecoveryInitial", "RecoveryMax",
        "RecoverySuccessThreshold", "ResolverReload"
    };

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        DNS_FAILOVER_CONFIG c = DefaultConfig();
        const char* invalid = NULL;
        DNSFailover_SetUlongByName(&c, names[i], 0);
        EXPECT_FALSE(DNSFailover_ValidateConfig(&c, &invalid)) << names[i];
        ASSERT_NE(invalid, nullptr) << names[i];
        EXPECT_STREQ(invalid, names[i]);
    }
}

TEST_F(DNSFailoverTest, ValidateConfig_EnableOutOfRange_Fail)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    const char* invalid = NULL;
    c.Enable = 2;
    EXPECT_FALSE(DNSFailover_ValidateConfig(&c, &invalid));
    EXPECT_STREQ(invalid, "Enable");
}

TEST_F(DNSFailoverTest, ValidateConfig_EmptyResolverSource_Fail)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    const char* invalid = NULL;
    c.ResolverSource[0] = '\0';
    EXPECT_FALSE(DNSFailover_ValidateConfig(&c, &invalid));
    EXPECT_STREQ(invalid, "ResolverSource");
}

TEST_F(DNSFailoverTest, ValidateConfig_InitialGreaterThanMax_Fail)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    const char* invalid = NULL;
    c.RecoveryInitial = c.RecoveryMax + 1;
    EXPECT_FALSE(DNSFailover_ValidateConfig(&c, &invalid));
    EXPECT_STREQ(invalid, "RecoveryInitial");
}

TEST_F(DNSFailoverTest, GetValidationReason_ReturnsExpectedText)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    EXPECT_STREQ(DNSFailover_GetValidationReason(&c, "Enable"), "Enable must be 0 or 1");
    EXPECT_STREQ(DNSFailover_GetValidationReason(&c, "ResolverSource"), "ResolverSource must not be empty");
    EXPECT_STREQ(DNSFailover_GetValidationReason(&c, "MonitorTick"),
        "numeric configuration values must be greater than zero");
    EXPECT_STREQ(DNSFailover_GetValidationReason(&c, "RecoveryInitial"),
        "numeric configuration values must be greater than zero");

    c.RecoveryInitial = c.RecoveryMax + 1;
    EXPECT_STREQ(DNSFailover_GetValidationReason(&c, "RecoveryInitial"),
        "RecoveryInitial must be less than or equal to RecoveryMax");
}

/* LoadConfig */

TEST_F(DNSFailoverTest, LoadConfig_NoFile_UsesDefaults)
{
    DNS_FAILOVER_CONFIG c;
    BOOL used = TRUE;
    EXPECT_TRUE(DNSFailover_LoadConfig(&c, &used));
    EXPECT_FALSE(used);
    EXPECT_EQ(c.Enable, 1UL);
    EXPECT_STREQ(c.ResolverSource, "/etc/resolv.conf");
    EXPECT_EQ(c.ReplyDeadline, 2000UL);
}

TEST_F(DNSFailoverTest, LoadConfig_ValidFile_AppliesOverrides)
{
    WriteTextFile(DNSFO_CONF, "Enable=0\r\nResolverSource=/tmp/r.conf\n\nMonitorTick=500\n");

    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_TRUE(DNSFailover_LoadConfig(&c, &used));
    EXPECT_TRUE(used);
    EXPECT_EQ(c.Enable, 0UL);
    EXPECT_STREQ(c.ResolverSource, "/tmp/r.conf");
    EXPECT_EQ(c.MonitorTick, 500UL);
    EXPECT_EQ(c.ReplyDeadline, 2000UL);
}

TEST_F(DNSFailoverTest, LoadConfig_LineWithoutSeparator_Fails)
{
    WriteTextFile(DNSFO_CONF, "Enable\n");
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

TEST_F(DNSFailoverTest, LoadConfig_UnknownKey_Fails)
{
    WriteTextFile(DNSFO_CONF, "Bogus=1\n");
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

TEST_F(DNSFailoverTest, LoadConfig_NonNumericValue_Fails)
{
    WriteTextFile(DNSFO_CONF, "MonitorTick=abc\n");
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

TEST_F(DNSFailoverTest, LoadConfig_EmptyResolverSource_Fails)
{
    WriteTextFile(DNSFO_CONF, "ResolverSource=\n");
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

TEST_F(DNSFailoverTest, LoadConfig_ResolverSourceCopyFails_Fails)
{
    WriteTextFile(DNSFO_CONF, "ResolverSource=/tmp/r.conf\n");
    EXPECT_CALL(*g_safecLibMock, _strcpy_s_chk(_, _, _, _)).WillOnce(Return(ESNOSPC));
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

TEST_F(DNSFailoverTest, LoadConfig_OpenError_Fails)
{
    g_failFopenPath = DNSFO_CONF;
    g_failFopenErrno = EACCES;
    DNS_FAILOVER_CONFIG c;
    BOOL used = FALSE;
    EXPECT_FALSE(DNSFailover_LoadConfig(&c, &used));
}

/* WriteConfig */

TEST_F(DNSFailoverTest, WriteConfig_Success_WritesAllFields)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    c.ReplyDeadline = 4321;

    EXPECT_TRUE(DNSFailover_WriteConfig(&c));

    std::string content = ReadTextFile(DNSFO_CONF);
    EXPECT_NE(content.find("Enable=1\n"), std::string::npos);
    EXPECT_NE(content.find("ResolverSource=/etc/resolv.conf\n"), std::string::npos);
    EXPECT_NE(content.find("ReplyDeadline=4321\n"), std::string::npos);
    EXPECT_NE(content.find("ResolverReload=5000\n"), std::string::npos);
    EXPECT_FALSE(FileExists(DNSFO_CONF_TMP));
}

TEST_F(DNSFailoverTest, WriteConfig_RoundTripsThroughLoadConfig)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    c.Enable = 0;
    c.MonitorTick = 777;
    ASSERT_TRUE(DNSFailover_WriteConfig(&c));

    DNS_FAILOVER_CONFIG loaded;
    BOOL used = FALSE;
    ASSERT_TRUE(DNSFailover_LoadConfig(&loaded, &used));
    EXPECT_TRUE(used);
    EXPECT_EQ(loaded.Enable, 0UL);
    EXPECT_EQ(loaded.MonitorTick, 777UL);
}

TEST_F(DNSFailoverTest, WriteConfig_TempFileOpenFails_ReturnsFalse)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    g_failFopenPath = DNSFO_CONF_TMP;
    g_failFopenErrno = EACCES;
    EXPECT_FALSE(DNSFailover_WriteConfig(&c));
    EXPECT_FALSE(FileExists(DNSFO_CONF));
}

TEST_F(DNSFailoverTest, WriteConfig_RenameFails_ReturnsFalseAndRemovesTemp)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    g_failRenamePath = DNSFO_CONF;
    EXPECT_FALSE(DNSFailover_WriteConfig(&c));
    EXPECT_FALSE(FileExists(DNSFO_CONF));
    EXPECT_FALSE(FileExists(DNSFO_CONF_TMP));
}

TEST_F(DNSFailoverTest, WriteConfig_DirectorySyncFails_StillSucceeds)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    g_failOpenDir = true;
    EXPECT_TRUE(DNSFailover_WriteConfig(&c));
    EXPECT_TRUE(FileExists(DNSFO_CONF));
}

/* ReadStatusFile */

TEST_F(DNSFailoverTest, ReadStatusFile_NoFile_ReturnsDefaults)
{
    DNS_FAILOVER_STATUS s;
    DNSFailover_ReadStatusFile(&s);
    EXPECT_STREQ(s.State, "Disabled");
    EXPECT_EQ(s.ActiveResolverCount, 0UL);
    EXPECT_STREQ(s.LastFailureTime, "0001-01-01T00:00:00Z");
    EXPECT_STREQ(s.LastRecoveryTime, "0001-01-01T00:00:00Z");
    EXPECT_STREQ(s.LastVerificationResult, "None");
}

TEST_F(DNSFailoverTest, ReadStatusFile_ValidFile_ParsesAllFields)
{
    WriteTextFile(DNSFO_STATUS,
        "# comment\n"
        "\n"
        "State = FailoverActive\n"
        "ActiveResolverCount=2\n"
        "LastFailureTime=2025-01-02T03:04:05Z\n"
        "LastRecoveryTime=2025-01-02T04:05:06Z\n"
        "LastVerificationResult=Success\n");

    DNS_FAILOVER_STATUS s;
    DNSFailover_ReadStatusFile(&s);
    EXPECT_STREQ(s.State, "FailoverActive");
    EXPECT_EQ(s.ActiveResolverCount, 2UL);
    EXPECT_STREQ(s.LastFailureTime, "2025-01-02T03:04:05Z");
    EXPECT_STREQ(s.LastRecoveryTime, "2025-01-02T04:05:06Z");
    EXPECT_STREQ(s.LastVerificationResult, "Success");
}

TEST_F(DNSFailoverTest, ReadStatusFile_InvalidValues_KeepDefaults)
{
    WriteTextFile(DNSFO_STATUS,
        "State=Bogus\n"
        "ActiveResolverCount=abc\n"
        "LastFailureTime=not-a-time\n"
        "LastRecoveryTime=2025-13-02 03:04:05\n"
        "LastVerificationResult=0123456789012345678901234567890123456789\n"
        "NoSeparatorLine\n"
        "Empty=\n");

    DNS_FAILOVER_STATUS s;
    DNSFailover_ReadStatusFile(&s);
    EXPECT_STREQ(s.State, "Disabled");
    EXPECT_EQ(s.ActiveResolverCount, 0UL);
    EXPECT_STREQ(s.LastFailureTime, "0001-01-01T00:00:00Z");
    EXPECT_STREQ(s.LastRecoveryTime, "0001-01-01T00:00:00Z");
    EXPECT_STREQ(s.LastVerificationResult, "None");
}

TEST_F(DNSFailoverTest, ReadStatusFile_OverlongLine_IsSkipped)
{
    std::string longLine(400, 'x');
    WriteTextFile(DNSFO_STATUS, "State=" + longLine + "\nState=Healthy\n");

    DNS_FAILOVER_STATUS s;
    DNSFailover_ReadStatusFile(&s);
    EXPECT_STREQ(s.State, "Healthy");
}

/* SetManagerEnabled */

TEST_F(DNSFailoverTest, SetManagerEnabled_EnableInRouterMode_StartsService)
{
    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(0));
    EXPECT_TRUE(DNSFailover_SetManagerEnabled(TRUE));
}

TEST_F(DNSFailoverTest, SetManagerEnabled_EnableInExtenderMode_SkipsStart)
{
    ExpectDeviceMode("1");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(_, _)).Times(0);
    EXPECT_TRUE(DNSFailover_SetManagerEnabled(TRUE));
}

TEST_F(DNSFailoverTest, SetManagerEnabled_DeviceModeReadFails_UsesRouterBehavior)
{
    EXPECT_CALL(*g_syscfgMock, syscfg_get(_, StrEq("Device_Mode"), _, _)).WillOnce(Return(-1));
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(0));
    EXPECT_TRUE(DNSFailover_SetManagerEnabled(TRUE));
}

TEST_F(DNSFailoverTest, SetManagerEnabled_StartRequestFails_ReturnsFalse)
{
    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(1));
    EXPECT_FALSE(DNSFailover_SetManagerEnabled(TRUE));
}

TEST_F(DNSFailoverTest, SetManagerEnabled_Disable_StopsManagerAndUnbound)
{
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStopCmd), _)).WillOnce(Return(0));
    EXPECT_TRUE(DNSFailover_SetManagerEnabled(FALSE));
}

TEST_F(DNSFailoverTest, SetManagerEnabled_StopRequestFails_ReturnsFalse)
{
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStopCmd), _)).WillOnce(Return(-1));
    EXPECT_FALSE(DNSFailover_SetManagerEnabled(FALSE));
}

/* NotifyManager: only this test process is ever signalled */

TEST_F(DNSFailoverTest, NotifyManager_ValidPid_SendsSigusr1)
{
    WriteTextFile(DNSFO_PID, std::to_string((long)getpid()) + "\n");
    DNSFailover_NotifyManager();
    EXPECT_EQ(SigusrCount(), 1);
}

TEST_F(DNSFailoverTest, NotifyManager_PidWithoutNewline_SendsSigusr1)
{
    WriteTextFile(DNSFO_PID, std::to_string((long)getpid()));
    DNSFailover_NotifyManager();
    EXPECT_EQ(SigusrCount(), 1);
}

TEST_F(DNSFailoverTest, NotifyManager_BadPidFiles_DoNotSignal)
{
    const std::string own = std::to_string((long)getpid());
    const char* bad[] = {
        "",                                 /* empty file */
        "abc\n",                            /* not a number */
        "0\n",                              /* pid too small */
        "1\n",                              /* init is never signalled */
        "99999999999999999999\n",           /* out of range */
        "1234567890123456789012345678901234567890", /* longer than the read buffer */
    };

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        WriteTextFile(DNSFO_PID, bad[i]);
        DNSFailover_NotifyManager();
    }

    WriteTextFile(DNSFO_PID, own + "\nextra\n");   /* extra data after the PID line */
    DNSFailover_NotifyManager();
    WriteTextFile(DNSFO_PID, own + " x\n");        /* trailing data on the PID line */
    DNSFailover_NotifyManager();

    EXPECT_EQ(SigusrCount(), 0);
}

TEST_F(DNSFailoverTest, NotifyManager_MissingPidFile_DoesNothing)
{
    DNSFailover_NotifyManager();
    EXPECT_EQ(SigusrCount(), 0);
}

TEST_F(DNSFailoverTest, NotifyManager_NonExistentProcess_DoesNotSignal)
{
    WriteTextFile(DNSFO_PID, "2147483647\n");
    DNSFailover_NotifyManager();
    EXPECT_EQ(SigusrCount(), 0);
}

/* ---------------- DML: Get ---------------- */

TEST_F(DNSFailoverTest, GetParamUlongValue_KnownParameter_ReturnsCandidateValue)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    c.ReplyDeadline = 1234;
    PrimeState(c);

    ULONG v = 0;
    EXPECT_TRUE(DNSFailover_GetParamUlongValue(NULL, (char*)"ReplyDeadline", &v));
    EXPECT_EQ(v, 1234UL);
}

TEST_F(DNSFailoverTest, GetParamUlongValue_InvalidInputs_Fail)
{
    PrimeState(DefaultConfig());
    ULONG v = 0;
    EXPECT_FALSE(DNSFailover_GetParamUlongValue(NULL, (char*)"Bogus", &v));
    EXPECT_FALSE(DNSFailover_GetParamUlongValue(NULL, NULL, &v));
    EXPECT_FALSE(DNSFailover_GetParamUlongValue(NULL, (char*)"Enable", NULL));
}

TEST_F(DNSFailoverTest, GetParamStringValue_ResolverSource_ReturnsValue)
{
    PrimeState(DefaultConfig());
    char buf[256] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, (char*)"ResolverSource", buf, &size), 0UL);
    EXPECT_STREQ(buf, "/etc/resolv.conf");
}

TEST_F(DNSFailoverTest, GetParamStringValue_BufferTooSmall_ReportsRequiredSize)
{
    PrimeState(DefaultConfig());
    char buf[4] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, (char*)"ResolverSource", buf, &size), 1UL);
    EXPECT_EQ(size, strlen("/etc/resolv.conf") + 1);
}

TEST_F(DNSFailoverTest, GetParamStringValue_InvalidInputs_Fail)
{
    PrimeState(DefaultConfig());
    char buf[256] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, (char*)"Bogus", buf, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, NULL, buf, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, (char*)"ResolverSource", NULL, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailover_GetParamStringValue(NULL, (char*)"ResolverSource", buf, NULL), (ULONG)-1);
}

/* ---------------- DML: Set ---------------- */

TEST_F(DNSFailoverTest, SetParamUlongValue_ValidValue_StagesCandidateOnly)
{
    PrimeState(DefaultConfig());
    EXPECT_TRUE(DNSFailover_SetParamUlongValue(NULL, (char*)"MonitorTick", 500));
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->MonitorTick, 500UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->MonitorTick, 250UL);
    EXPECT_EQ(g_t2EventSCount, 0);
}

TEST_F(DNSFailoverTest, SetParamUlongValue_EnableZero_IsAccepted)
{
    PrimeState(DefaultConfig());
    EXPECT_TRUE(DNSFailover_SetParamUlongValue(NULL, (char*)"Enable", 0));
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->Enable, 0UL);
}

TEST_F(DNSFailoverTest, SetParamUlongValue_ZeroNumericValue_RejectedAndReverted)
{
    PrimeState(DefaultConfig());
    EXPECT_FALSE(DNSFailover_SetParamUlongValue(NULL, (char*)"ReplyDeadline", 0));
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->ReplyDeadline, 2000UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "numeric configuration values must be greater than zero");
}

TEST_F(DNSFailoverTest, SetParamUlongValue_EnableAboveOne_RejectedAndReverted)
{
    PrimeState(DefaultConfig());
    EXPECT_FALSE(DNSFailover_SetParamUlongValue(NULL, (char*)"Enable", 2));
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->Enable, 1UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "Enable must be 0 or 1");
}

TEST_F(DNSFailoverTest, SetParamUlongValue_UnknownParameter_Rejected)
{
    PrimeState(DefaultConfig());
    EXPECT_FALSE(DNSFailover_SetParamUlongValue(NULL, (char*)"Bogus", 5));
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "unsupported numeric parameter");
}

TEST_F(DNSFailoverTest, SetParamUlongValue_RejectedValueKeepsOtherStagedChanges)
{
    PrimeState(DefaultConfig());
    ASSERT_TRUE(DNSFailover_SetParamUlongValue(NULL, (char*)"MonitorTick", 500));
    EXPECT_FALSE(DNSFailover_SetParamUlongValue(NULL, (char*)"ReplyDeadline", 0));
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->MonitorTick, 500UL);
}

TEST_F(DNSFailoverTest, SetParamStringValue_ValidSource_StagesCandidate)
{
    PrimeState(DefaultConfig());
    EXPECT_TRUE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", (char*)"/tmp/resolv.conf"));
    EXPECT_STREQ(DNSFailover_GetCandidateConfig()->ResolverSource, "/tmp/resolv.conf");
    EXPECT_STREQ(DNSFailover_GetActiveConfig()->ResolverSource, "/etc/resolv.conf");
}

TEST_F(DNSFailoverTest, SetParamStringValue_InvalidValues_Rejected)
{
    PrimeState(DefaultConfig());
    std::string tooLong(DNS_FAILOVER_RESOLVER_SOURCE_SIZE, 'a');
    char empty[] = "";
    char withEquals[] = "a=b";
    char withNewline[] = "a\nb";
    char withCarriageReturn[] = "a\rb";

    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", empty));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", withEquals));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", withNewline));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", withCarriageReturn));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", (char*)tooLong.c_str()));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", NULL));
    EXPECT_STREQ(DNSFailover_GetCandidateConfig()->ResolverSource, "/etc/resolv.conf");
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "ResolverSource");
}

TEST_F(DNSFailoverTest, SetParamStringValue_UnknownParameter_Rejected)
{
    PrimeState(DefaultConfig());
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"Bogus", (char*)"/tmp/r.conf"));
}

TEST_F(DNSFailoverTest, SetParamStringValue_CopyFails_ReturnsFalse)
{
    PrimeState(DefaultConfig());
    EXPECT_CALL(*g_safecLibMock, _strcpy_s_chk(_, _, _, _)).WillOnce(Return(ESNOSPC));
    EXPECT_FALSE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", (char*)"/tmp/r.conf"));
}

/* ---------------- DML: Validate / Commit / Rollback ---------------- */

TEST_F(DNSFailoverTest, Validate_ValidCandidate_ReturnsTrue)
{
    PrimeState(DefaultConfig());
    char name[64] = {0};
    ULONG len = sizeof(name);
    EXPECT_TRUE(DNSFailover_Validate(NULL, name, &len));
    EXPECT_EQ(g_t2EventSCount, 0);
}

TEST_F(DNSFailoverTest, Validate_InvalidCandidate_ReportsParameterName)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    PrimeState(c);
    DNSFailover_GetCandidateConfig()->MonitorTick = 0;

    char name[64] = {0};
    ULONG len = sizeof(name);
    EXPECT_FALSE(DNSFailover_Validate(NULL, name, &len));
    EXPECT_STREQ(name, "MonitorTick");
    EXPECT_EQ(len, strlen("MonitorTick") + 1);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
}

TEST_F(DNSFailoverTest, Validate_InvalidCandidateSmallBuffer_ReportsRequiredLength)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->MonitorTick = 0;

    char name[4] = {'x', 'x', 'x', '\0'};
    ULONG len = 3;
    EXPECT_FALSE(DNSFailover_Validate(NULL, name, &len));
    EXPECT_STREQ(name, "xxx");
    EXPECT_EQ(len, strlen("MonitorTick") + 1);
}

TEST_F(DNSFailoverTest, Validate_InvalidCandidateNullOutputs_ReturnsFalse)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->RecoveryInitial = DNSFailover_GetCandidateConfig()->RecoveryMax + 1;
    EXPECT_FALSE(DNSFailover_Validate(NULL, NULL, NULL));
    EXPECT_STREQ(g_t2EventSValue, "RecoveryInitial must be less than or equal to RecoveryMax");
}

TEST_F(DNSFailoverTest, Commit_ValidCandidate_WritesFileAndStartsService)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->ReplyDeadline = 3000;

    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(0));

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->ReplyDeadline, 3000UL);
    EXPECT_NE(ReadTextFile(DNSFO_CONF).find("ReplyDeadline=3000\n"), std::string::npos);
    EXPECT_EQ(g_t2EventSCount, 0);
}

TEST_F(DNSFailoverTest, Commit_EnableChangedToDisabled_StopsServiceAndReportsTelemetry)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->Enable = 0;

    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStopCmd), _)).WillOnce(Return(0));

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->Enable, 0UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_DISABLED);
    EXPECT_STREQ(g_t2EventSValue, "override");
}

TEST_F(DNSFailoverTest, Commit_EnableChangedToEnabled_ReportsTelemetry)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    c.Enable = 0;
    PrimeState(c);
    DNSFailover_GetCandidateConfig()->Enable = 1;

    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(0));

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_ENABLED);
}

TEST_F(DNSFailoverTest, Commit_ExtenderMode_SavesConfigWithoutStartingService)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->VerifyTimeout = 999;

    ExpectDeviceMode("1");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(_, _)).Times(0);

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->VerifyTimeout, 999UL);
}

TEST_F(DNSFailoverTest, Commit_ServiceRequestFails_ConfigStillSaved)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->VerifyTimeout = 999;

    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(1));

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->VerifyTimeout, 999UL);
    EXPECT_NE(ReadTextFile(DNSFO_CONF).find("VerifyTimeout=999\n"), std::string::npos);
}

TEST_F(DNSFailoverTest, Commit_InvalidCandidate_RejectedWithoutWriting)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->VerifyTimeout = 0;

    EXPECT_CALL(*g_securewrapperMock, v_secure_system(_, _)).Times(0);

    EXPECT_EQ(DNSFailover_Commit(NULL), 1UL);
    EXPECT_FALSE(FileExists(DNSFO_CONF));
    EXPECT_EQ(DNSFailover_GetActiveConfig()->VerifyTimeout, 1500UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "numeric configuration values must be greater than zero");
}

TEST_F(DNSFailoverTest, Commit_WriteFails_RejectedAndActiveUnchanged)
{
    PrimeState(DefaultConfig());
    DNSFailover_GetCandidateConfig()->ReplyDeadline = 3000;
    g_failFopenPath = DNSFO_CONF_TMP;
    g_failFopenErrno = EACCES;

    EXPECT_CALL(*g_securewrapperMock, v_secure_system(_, _)).Times(0);

    EXPECT_EQ(DNSFailover_Commit(NULL), 1UL);
    EXPECT_EQ(DNSFailover_GetActiveConfig()->ReplyDeadline, 2000UL);
    EXPECT_STREQ(g_t2EventSMarker, DNS_FAILOVER_T2_REJECTED);
    EXPECT_STREQ(g_t2EventSValue, "NVRAM write failed");
}

TEST_F(DNSFailoverTest, Commit_NotifiesRunningManager)
{
    PrimeState(DefaultConfig());
    WriteTextFile(DNSFO_PID, std::to_string((long)getpid()) + "\n");

    ExpectDeviceMode("0");
    EXPECT_CALL(*g_securewrapperMock, v_secure_system(StrEq(kStartCmd), _)).WillOnce(Return(0));

    EXPECT_EQ(DNSFailover_Commit(NULL), 0UL);
    EXPECT_EQ(SigusrCount(), 1);
}

TEST_F(DNSFailoverTest, Rollback_DiscardsStagedChanges)
{
    PrimeState(DefaultConfig());
    ASSERT_TRUE(DNSFailover_SetParamUlongValue(NULL, (char*)"MonitorTick", 999));
    ASSERT_TRUE(DNSFailover_SetParamStringValue(NULL, (char*)"ResolverSource", (char*)"/tmp/other.conf"));

    EXPECT_EQ(DNSFailover_Rollback(NULL), 0UL);
    EXPECT_EQ(DNSFailover_GetCandidateConfig()->MonitorTick, 250UL);
    EXPECT_STREQ(DNSFailover_GetCandidateConfig()->ResolverSource, "/etc/resolv.conf");
    EXPECT_EQ(DNSFailover_GetActiveConfig()->MonitorTick, 250UL);
}

/* ---------------- DML: Status ---------------- */

TEST_F(DNSFailoverTest, StatusGetUlong_ActiveResolverCount_ReadFromFile)
{
    PrimeState(DefaultConfig());
    WriteTextFile(DNSFO_STATUS, "ActiveResolverCount=3\n");

    ULONG v = 0;
    EXPECT_TRUE(DNSFailoverStatus_GetParamUlongValue(NULL, (char*)"ActiveResolverCount", &v));
    EXPECT_EQ(v, 3UL);
}

TEST_F(DNSFailoverTest, StatusGetUlong_NoStatusFile_ReturnsZero)
{
    PrimeState(DefaultConfig());
    ULONG v = 9;
    EXPECT_TRUE(DNSFailoverStatus_GetParamUlongValue(NULL, (char*)"ActiveResolverCount", &v));
    EXPECT_EQ(v, 0UL);
}

TEST_F(DNSFailoverTest, StatusGetUlong_InvalidInputs_Fail)
{
    PrimeState(DefaultConfig());
    ULONG v = 0;
    EXPECT_FALSE(DNSFailoverStatus_GetParamUlongValue(NULL, (char*)"Bogus", &v));
    EXPECT_FALSE(DNSFailoverStatus_GetParamUlongValue(NULL, NULL, &v));
    EXPECT_FALSE(DNSFailoverStatus_GetParamUlongValue(NULL, (char*)"ActiveResolverCount", NULL));
}

TEST_F(DNSFailoverTest, StatusGetString_State_ReturnsFileStateWhenEnabled)
{
    PrimeState(DefaultConfig());
    WriteTextFile(DNSFO_STATUS, "State=Healthy\n");

    char buf[64] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"State", buf, &size), 0UL);
    EXPECT_STREQ(buf, "Healthy");
}

TEST_F(DNSFailoverTest, StatusGetString_State_ReportsDisabledWhenFeatureOff)
{
    DNS_FAILOVER_CONFIG c = DefaultConfig();
    c.Enable = 0;
    PrimeState(c);
    WriteTextFile(DNSFO_STATUS, "State=Healthy\n");

    char buf[64] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"State", buf, &size), 0UL);
    EXPECT_STREQ(buf, "Disabled");
}

TEST_F(DNSFailoverTest, StatusGetString_TimesAndVerification_ReadFromFile)
{
    PrimeState(DefaultConfig());
    WriteTextFile(DNSFO_STATUS,
        "LastFailureTime=2025-02-03T04:05:06Z\n"
        "LastRecoveryTime=2025-02-03T05:06:07Z\n"
        "LastVerificationResult=Success\n");

    char buf[64] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"LastFailureTime", buf, &size), 0UL);
    EXPECT_STREQ(buf, "2025-02-03T04:05:06Z");

    size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"LastRecoveryTime", buf, &size), 0UL);
    EXPECT_STREQ(buf, "2025-02-03T05:06:07Z");

    size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"LastVerificationResult", buf, &size), 0UL);
    EXPECT_STREQ(buf, "Success");
}

TEST_F(DNSFailoverTest, StatusGetString_InvalidStateInFile_FallsBackToDefault)
{
    PrimeState(DefaultConfig());
    WriteTextFile(DNSFO_STATUS, "State=Bogus\n");

    char buf[64] = {0};
    ULONG size = sizeof(buf);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"State", buf, &size), 0UL);
    EXPECT_STREQ(buf, "Disabled");
}

TEST_F(DNSFailoverTest, StatusGetString_InvalidInputs_Fail)
{
    PrimeState(DefaultConfig());
    char buf[64] = {0};
    ULONG size = sizeof(buf);
    char small[2] = {0};
    ULONG smallSize = sizeof(small);

    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"Bogus", buf, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, NULL, buf, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"State", NULL, &size), (ULONG)-1);
    EXPECT_EQ(DNSFailoverStatus_GetParamStringValue(NULL, (char*)"State", small, &smallSize), 1UL);
}
