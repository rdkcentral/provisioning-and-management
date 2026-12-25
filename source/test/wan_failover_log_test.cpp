/*****************************************************************************
* If not stated otherwise in this file or this component's LICENSE file the
* following copyright and licenses apply:
*
* Copyright 2024 RDK Management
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

/* Regression coverage for WAN-down log preservation and WAN-up upload.
 *
 * Both are driven by the generic "wan-status" sysevent (set for every WAN
 * mode), handled by EvtDispterWanStatusCallback().
 */

#include "pandmssp_mock.h"
#include "mocks/systemCallMock.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace testing;

extern "C"
{
#include "cosa_common_util.h"
extern volatile bool gWanStatus;
extern bool gPreservedLogsPending;
extern const char *gPreserveLogDir;
}

namespace
{
constexpr const char* kBackupCmd = "/rdklogger/backupLogs.sh";
constexpr const char* kTarball = "AABBCCDDEEFF_Logs_test.tgz";
}

class WanFailoverLogTest : public PandMSSPTestFixture
{
protected:
    std::string m_dir;

    void CreateTarball()
    {
        std::ofstream archive(m_dir + kTarball);
        archive.put('x');
        ASSERT_TRUE(archive.good());
    }

    void SetUp() override
    {
        PandMSSPTestFixture::SetUp();
        char tmpl[] = "/tmp/preserveLogsXXXXXX";
        char* dir = mkdtemp(tmpl);
        ASSERT_NE(nullptr, dir);
        m_dir = std::string(dir) + "/";
        gPreserveLogDir = m_dir.c_str();
        g_systemCallMock = new systemCallMock();
        gWanStatus = false;
        gPreservedLogsPending = false;
    }

    void TearDown() override
    {
        delete g_systemCallMock;
        g_systemCallMock = nullptr;
        gWanStatus = false;
        gPreservedLogsPending = false;
        std::remove((m_dir + kTarball).c_str());
        rmdir(m_dir.c_str());
        gPreserveLogDir = "/nvram2/preserveLogs/";
        PandMSSPTestFixture::TearDown();
    }
};

/* wan-status started -> stopped must preserve logs. */
TEST_F(WanFailoverLogTest, WanStatusStopped_AfterStarted_PreservesLogs)
{
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(1);

    EvtDispterWanStatusCallback("stopped");

    EXPECT_FALSE(gWanStatus);
    EXPECT_TRUE(gPreservedLogsPending);
}

/* A repeated wan-status stopped must not preserve logs again. */
TEST_F(WanFailoverLogTest, WanStatusStopped_WhenAlreadyStopped_DoesNotPreserveLogs)
{
    gWanStatus = false;
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("stopped");

    EXPECT_FALSE(gWanStatus);
    EXPECT_FALSE(gPreservedLogsPending);
}

/* Intermediate states (starting/stopping) must not preserve logs or change state. */
TEST_F(WanFailoverLogTest, WanStatusIntermediate_DoesNotPreserveLogs)
{
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("stopping");
    EvtDispterWanStatusCallback("starting");

    EXPECT_TRUE(gWanStatus);
}

/* Each WAN down after recovery must preserve logs. */
TEST_F(WanFailoverLogTest, WanStatusFlap_PreservesLogsOnEachDown)
{
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(2);

    EvtDispterWanStatusCallback("started");
    EvtDispterWanStatusCallback("stopped");
    EvtDispterWanStatusCallback("started");
    EvtDispterWanStatusCallback("stopped");
}

/* WAN up after an outage uploads once, keeping the normal DCM policy. */
TEST_F(WanFailoverLogTest, WanStatusStarted_AfterOutage_UploadsOnce)
{
    ASSERT_NO_FATAL_FAILURE(CreateTarball());
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(1);
    EXPECT_CALL(*g_systemCallMock, system(StrEq(
        "/rdklogger/uploadRDKBLogs.sh '' HTTP '' true '' /nvram2/logs//../preserveLogs/ false &"))).Times(1);

    EvtDispterWanStatusCallback("stopped");
    EvtDispterWanStatusCallback("started");
    EvtDispterWanStatusCallback("started");

    EXPECT_TRUE(gWanStatus);
    EXPECT_FALSE(gPreservedLogsPending);
}

/* Boot-time WAN up (no prior outage) must not start an upload. */
TEST_F(WanFailoverLogTest, WanStatusStarted_WithoutOutage_DoesNotUpload)
{
    ASSERT_NO_FATAL_FAILURE(CreateTarball());
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("started");

    EXPECT_TRUE(gWanStatus);
}

/* Tarball not there yet: skip the upload and keep it pending for the next WAN up. */
TEST_F(WanFailoverLogTest, WanStatusStarted_NoTarball_SkipsUploadAndRetainsFlag)
{
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(1);

    EvtDispterWanStatusCallback("stopped");
    EvtDispterWanStatusCallback("started");

    EXPECT_TRUE(gPreservedLogsPending);
}
