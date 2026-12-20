#include <gtest/gtest.h>

#include "activities/reader/RemoteTurnGate.h"
#include "util/RemoteButtonInput.h"

TEST(RemoteTurnGate, TurnsTheShownPage) { EXPECT_TRUE(remoteTurnAccepted(true, false, false)); }

TEST(RemoteTurnGate, LeavesAPageStillRenderingAlone) { EXPECT_FALSE(remoteTurnAccepted(true, true, false)); }

TEST(RemoteTurnGate, WaitsForTheFirstPage) { EXPECT_FALSE(remoteTurnAccepted(false, false, false)); }

// A toolbar, panel or end-of-book menu owns the device keys while it is shown; the book must not
// change behind it.
TEST(RemoteTurnGate, LeavesTheBookAloneUnderAToolbarOrMenu) {
  EXPECT_FALSE(remoteTurnAccepted(true, false, true));
  EXPECT_FALSE(remoteTurnAccepted(true, true, true));
}

TEST(RemoteTurnGate, ShownTimedPromptAcceptsControlsEvenWhilePainting) {
  EXPECT_FALSE(remoteClickAccepted(false, true, true, true));
  EXPECT_FALSE(remoteClickAccepted(true, false, true, false));
  EXPECT_FALSE(remoteClickAccepted(true, false, false, true));
  EXPECT_TRUE(remoteClickAccepted(true, false, false, false));
  RemoteButtonInput input;
  EXPECT_TRUE(remoteClickAccepted(true, true, true, true) && input.click(RemoteButton::Confirm));
  EXPECT_FALSE(input.click(RemoteButton::Next));
  EXPECT_EQ(input.button, RemoteButton::Confirm);
}

TEST(RemoteButtonInput, RejectsSecondClickUntilReset) {
  RemoteButtonInput input;
  EXPECT_FALSE(input.click(RemoteButton::None));
  EXPECT_TRUE(input.click(RemoteButton::Confirm));
  EXPECT_FALSE(input.click(RemoteButton::Back));
  EXPECT_EQ(input.button, RemoteButton::Confirm);
  input.reset();
  EXPECT_EQ(input.button, RemoteButton::None);
  EXPECT_TRUE(input.click(RemoteButton::Back));
  EXPECT_EQ(input.button, RemoteButton::Back);
}
