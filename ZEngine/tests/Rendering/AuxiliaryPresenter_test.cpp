#include <ZEngine/Hardwares/AuxiliaryPresenter.h>
#include <gtest/gtest.h>

using ZEngine::Hardwares::AuxiliaryFrame;
using ZEngine::Hardwares::AuxiliaryPresenter;

TEST(AuxiliaryPresenterTest, EmptyPresenterRejectsFrameOperationsAndShutsDown)
{
    AuxiliaryPresenter presenter = {};
    AuxiliaryFrame     frame     = {};
    frame.Generation             = 42;
    frame.Slot                   = 1;
    frame.ImageIndex             = 7;
    EXPECT_EQ(presenter.Initialize(VK_NULL_HANDLE, VK_NULL_HANDLE, nullptr, false), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(presenter.TryAcquire(&frame), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(frame.Generation, 42u);
    EXPECT_EQ(frame.Slot, 1u);
    EXPECT_EQ(frame.ImageIndex, 7u);
    EXPECT_EQ(presenter.Cancel(frame), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(presenter.PollFrame(frame), VK_ERROR_INITIALIZATION_FAILED);
    bool submitted = false;
    EXPECT_EQ(presenter.SubmitAndPresent(frame, VK_NULL_HANDLE, &submitted), VK_ERROR_INITIALIZATION_FAILED);
    EXPECT_EQ(presenter.TryShutdown(), VK_SUCCESS);
}
