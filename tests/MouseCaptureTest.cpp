#include <string>
#include "Main/MouseCapture.h"
#include "TestMain.h"

using namespace dice::hfe;

TEST(Viewer_MouseCaptureFollowsFocusAndMenuOwnership)
{
	// A gameplay window opened without focus acquires capture when focused.
	CHECK(!gameplayMouseCaptureWanted(true, false, false, false));
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));

	// Focus loss and pointer/menu ownership release it; returning to focused
	// gameplay reacquires it without requiring another pointer transition.
	CHECK(!gameplayMouseCaptureWanted(true, false, false, false));
	CHECK(!gameplayMouseCaptureWanted(true, true, false, true));
	CHECK(!gameplayMouseCaptureWanted(true, false, true, true));
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));
	CHECK(!gameplayMouseCaptureWanted(false, false, false, true));
}

TEST(Viewer_MouseCaptureChangesOnlyWithGameplayOwnership)
{
	// Window shown/restored/fullscreen/display-size changes don't alter ownership.
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));
	// Focus loss releases; focus return reacquires once wanted changes back.
	CHECK(!gameplayMouseCaptureWanted(true, false, false, false));
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));
	// Opening a pointer screen releases relative mode while it remains focused.
	CHECK(!gameplayMouseCaptureWanted(true, true, false, true));
	CHECK(gameplayMouseCaptureWanted(true, false, false, true));
}

TEST(Viewer_MouseCaptureBlockerNamesTheFlag)
{
	CHECK(std::string(mouseCaptureBlocker(true, false, false, true)) == "none");
	CHECK(std::string(mouseCaptureBlocker(false, false, false, true)) == "not-playing");
	CHECK(std::string(mouseCaptureBlocker(true, true, true, false)) == "pointer");
	CHECK(std::string(mouseCaptureBlocker(true, false, true, false)) == "menu");
	CHECK(std::string(mouseCaptureBlocker(true, false, false, false)) == "unfocused");
}

TEST(MouseCapture_DriverPitchIsNotPinnedBySoldierLimit)
{
	using dice::hfe::clampLookPitch;
	CHECK(clampLookPitch(5.0f, false, false) == 1.0f && clampLookPitch(-5.0f, false, false) == -1.2f);
	// Holding mouse-up far past the soldier limit and then reversing still moves the aim.
	float pitch = clampLookPitch(5.0f, false, true);
	CHECK(pitch == 5.0f);
	CHECK(clampLookPitch(pitch + 0.1f, false, true) - pitch > 0.09f);
	CHECK(clampLookPitch(pitch - 0.1f, false, true) - pitch < -0.09f);
}

// The comm rose and other in-game pointer screens confine the cursor;
// menus at which the game yields the mouse leave it free.
TEST(MouseCapture_InGamePointerStaysInTheWindow)
{
	using namespace dice::hfe;
	CHECK(gameplayPointerConfined(true, true, false, true, "comm-rose"));
	CHECK(gameplayPointerConfined(true, true, false, true, "deployment"));
	CHECK(!gameplayPointerConfined(true, true, false, true, "esc-menu"));
	CHECK(!gameplayPointerConfined(true, true, false, true, "end-of-round"));
	CHECK(!gameplayPointerConfined(true, true, false, false, "comm-rose"));
	CHECK(!gameplayPointerConfined(true, true, true, true, "comm-rose"));
	CHECK(!gameplayMouseCaptureWanted(true, true, false, true)); // relative mode is off on the rose
	CHECK(!gameplayPointerConfined(true, true, false, false, "deployment")); // focus loss frees it
}

// The commander screen draws the game's pointer, so the system cursor hides
// there (and on the rose) while confined; other pointer screens keep it.
TEST(MouseCapture_CommanderScreenHidesSystemCursor)
{
	using namespace dice::hfe;
	CHECK(gameplaySystemCursorHidden(true, "commander-screen"));
	CHECK(gameplaySystemCursorHidden(true, "comm-rose"));
	CHECK(!gameplaySystemCursorHidden(true, "deployment"));
	CHECK(!gameplaySystemCursorHidden(false, "commander-screen")); // unfocused or Esc menu
	CHECK(!gameplaySystemCursorHidden(true, nullptr));
}

TEST(MouseCapture_HeldRoseKeepsCursorHiddenUntilOwnershipChanges)
{
	CHECK(!gameplaySystemCursorVisible(true, false, nullptr)); // looking around
	for (int frame = 0; frame < 120; ++frame) {
		CHECK(!gameplaySystemCursorVisible(false, true, "comm-rose"));
	}
	CHECK(gameplaySystemCursorVisible(false, false, "comm-rose")); // focus lost
	CHECK(gameplaySystemCursorVisible(false, false, "esc-menu"));
	CHECK(gameplaySystemCursorVisible(false, true, "deployment"));
	CHECK(!gameplaySystemCursorVisible(false, true, "commander-screen"));
	CHECK(!gameplaySystemCursorVisible(true, false, nullptr)); // Q released
}

// Full screen, the cursor stays off the display's edges on every focused screen
// (the Esc menu too), so hot corners, the Dock and Universal Control never see it.
TEST(MouseCapture_FullscreenKeepsCursorOffDisplayEdges)
{
	CHECK(fullscreenEdgeInset(true, true) > 0);
	CHECK(fullscreenEdgeInset(false, true) == 0); // windowed: the Esc menu still lets go
	CHECK(fullscreenEdgeInset(true, false) == 0); // Cmd-Tab away frees it
}

// A click whose press and release fall in one frame is kept on the dead and
// man-down pointer screens too (RMB opens the spawn screen, LMB calls a medic).
TEST(Viewer_MousePressLatchedUnderPointerScreens)
{
	CHECK(latchMousePress(true, false));
	CHECK(!latchMousePress(true, true));  // the Esc menu has its own clicks
	CHECK(!latchMousePress(false, false));
}

// A macOS start as the system log showed it (2026-12-31): the first event poll makes the app the front one, its
// activation event comes about 10 ms later among the mouse's, and WindowServer empties a buffer left unread past 16 KB.
struct StartingApp {
	bool userLeft = false; // another app is in front: no activation comes
	bool focused = false;
	unsigned long long ms = 0;

	void poll()
	{
		if (activationAt == 0 && !userLeft) activationAt = ms + 10;
		focused = focused || activationQueued;
		activationQueued = false;
		unread = 0;
	}
	void pass(int milliseconds)
	{
		for (; milliseconds > 0; --milliseconds) {
			if (++ms == activationAt) activationQueued = true;
			if ((unread += 300) > 16384) {
				unread = 0;
				activationQueued = false;
			}
		}
	}
	bool settle()
	{
		return settleStartFocus([this] { return focused; }, [this] { poll(); pass(1); }, [this] { return ms; });
	}

private:
	unsigned long long activationAt = 0;
	bool activationQueued = false;
	int unread = 0;
};

TEST(Viewer_StartFocusIsReadBeforeTheFirstFrame)
{
	// The game's loop polls, then draws: a short first frame leaves the activation event in the buffer.
	StartingApp quick;
	quick.poll();
	quick.pass(40);
	quick.poll();
	CHECK(quick.focused);

	// A long one overflows it, unless the focus was read first.
	StartingApp app;
	app.settle();
	app.poll();
	app.pass(130);
	app.poll();
	CHECK(app.focused);

	// Already focused (the next level in the same window): no wait.
	const auto then = app.ms;
	CHECK(app.settle());
	CHECK(app.ms == then);

	// The user went to another app during the load: the start goes on without the focus.
	StartingApp left;
	left.userLeft = true;
	CHECK(!left.settle());
	CHECK(left.ms == 500);
}
