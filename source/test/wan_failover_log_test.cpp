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
 * Log preservation is driven by the generic "wan-status" sysevent (set for
 * every WAN mode), handled by EvtDispterWanStatusCallback().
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
extern const char *gPreserveLogDir;
}

namespace
{
constexpr const char* kBackupCmd = "/rdklogger/backupLogs.sh";
constexpr const char* kUploadCmd = "/rdklogger/uploadRDKBLogs.sh";
}

class WanFailoverLogTest : public PandMSSPTestFixture
{
protected:
    std::string m_preserveDir;

    void MakePreserveDir()
    {
        char tmpl[] = "/tmp/preserveLogsXXXXXX";
        char* dir = mkdtemp(tmpl);
        ASSERT_NE(nullptr, dir);
        m_preserveDir = dir;
        m_preserveDir += "/";
        gPreserveLogDir = m_preserveDir.c_str();
    }

    void CreateTarball()
    {
        std::ofstream archive(m_preserveDir + "AABBCCDDEEFF_Logs_test.tgz");
        archive.put('x');
        ASSERT_TRUE(archive.good());
    }

    void SetUp() override
    {
        PandMSSPTestFixture::SetUp();
        g_systemCallMock = new systemCallMock();
        gWanStatus = false;
        ASSERT_NO_FATAL_FAILURE(MakePreserveDir());
    }

    void TearDown() override
    {
        delete g_systemCallMock;
        g_systemCallMock = nullptr;
        gWanStatus = false;
        if (!m_preserveDir.empty())
        {
            std::remove((m_preserveDir + "AABBCCDDEEFF_Logs_test.tgz").c_str());
            rmdir(m_preserveDir.c_str());
            m_preserveDir.clear();
        }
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
}

/* A repeated wan-status stopped must not preserve logs again. */
TEST_F(WanFailoverLogTest, WanStatusStopped_WhenAlreadyStopped_DoesNotPreserveLogs)
{
    gWanStatus = false;
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("stopped");

    EXPECT_FALSE(gWanStatus);
}

/* wan-status started must not preserve logs. */
TEST_F(WanFailoverLogTest, WanStatusStarted_DoesNotPreserveLogs)
{
    gWanStatus = false;
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("started");

    EXPECT_TRUE(gWanStatus);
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

/* WAN up with a preserved tarball present must upload from the preserve folder,
 * unless another upload is already running. */
TEST_F(WanFailoverLogTest, WanStatusStarted_WithPreservedLogs_Uploads)
{
    ASSERT_NO_FATAL_FAILURE(CreateTarball());
    EXPECT_CALL(*g_systemCallMock, system(AllOf(HasSubstr("pidof uploadRDKBLogs.sh"),
                                                HasSubstr(kUploadCmd),
                                                HasSubstr("preserveLogs/")))).Times(1);

    EvtDispterWanStatusCallback("started");
}

/* WAN up with an empty preserve folder must not start an upload. */
TEST_F(WanFailoverLogTest, WanStatusStarted_NoPreservedLogs_DoesNotUpload)
{
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("started");
}

/* A tarball created after an earlier WAN up is picked up by the next WAN up. */
TEST_F(WanFailoverLogTest, WanStatusStarted_ArchiveCreatedLate_UploadsOnNextStarted)
{
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kUploadCmd))).Times(1);

    EvtDispterWanStatusCallback("started");
    ASSERT_NO_FATAL_FAILURE(CreateTarball());
    EvtDispterWanStatusCallback("started");
}
