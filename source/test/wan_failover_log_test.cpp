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

/* Regression coverage for log preservation on WAN link down.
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
extern volatile bool gPreservedLogsPending;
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

    /* Point the preserve folder at a temp dir holding one tarball. */
    std::string MakePreserveDirWithTarball()
    {
        char tmpl[] = "/tmp/preserveLogsXXXXXX";
        m_preserveDir = mkdtemp(tmpl);
        m_preserveDir += "/";
        std::ofstream(m_preserveDir + "AABBCCDDEEFF_Logs_test.tgz").put('x');
        gPreserveLogDir = m_preserveDir.c_str();
        return m_preserveDir;
    }
    void SetUp() override
    {
        PandMSSPTestFixture::SetUp();
        g_systemCallMock = new systemCallMock();
	gPreservedLogsPending = false;
    }

    void TearDown() override
    {
        delete g_systemCallMock;
        g_systemCallMock = nullptr;
        gWanStatus = false;
	gPreservedLogsPending = false;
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

/* WAN recovery after a preserve must upload the preserved tarballs from the preserve folder once. */
TEST_F(WanFailoverLogTest, WanStatusStarted_AfterStopped_UploadsPreservedLogsOnce)
{
    std::string dir = MakePreserveDirWithTarball();
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(1);
    EXPECT_CALL(*g_systemCallMock, system(AllOf(HasSubstr(kUploadCmd), HasSubstr("preserveLogs/")))).Times(1);

    EvtDispterWanStatusCallback("stopped");
    EvtDispterWanStatusCallback("stopping");
    EvtDispterWanStatusCallback("started");

    EvtDispterWanStatusCallback("started");
    EXPECT_FALSE(gPreservedLogsPending);
}

/* Recovery with nothing preserved must not start an upload. */
TEST_F(WanFailoverLogTest, WanStatusStarted_AfterStopped_NoPreservedLogs_DoesNotUpload)
{
    gWanStatus = true;
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kBackupCmd))).Times(1);
    EXPECT_CALL(*g_systemCallMock, system(HasSubstr(kUploadCmd))).Times(0);

    EvtDispterWanStatusCallback("stopped");
    EvtDispterWanStatusCallback("started");
}

/* wan-status started without a prior WAN down (e.g. boot) must not upload even if tarballs exist. */
TEST_F(WanFailoverLogTest, WanStatusStarted_WithoutPriorStop_DoesNotUpload)
{
    std::string dir = MakePreserveDirWithTarball();
    EXPECT_CALL(*g_systemCallMock, system(_)).Times(0);

    EvtDispterWanStatusCallback("started");
}
