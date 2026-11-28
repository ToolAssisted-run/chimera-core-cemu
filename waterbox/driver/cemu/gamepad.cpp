// The Wii U GamePad, as the console reads it (VPADRead): its controls are the
// frame's input (chimera_input.h). Upstream reads a host controller through
// its input manager, with dead zones, a host clock for the button repeat and
// the mouse for the touch screen; here every value reaches the console as the
// frame gave it, and the repeat counts the console's time.
//
// Everything here is the machine's: it is in the console's process, so a
// state carries it.
#include "chimera_input.h"

#include "imgui.h"

#include "input/InputManager.h"
#include "input/emulated/ProController.h"

#include "Cafe/OS/libs/vpad/vpad.h"
#include "Cafe/OS/libs/coreinit/coreinit_Time.h"

namespace
{
	using namespace chimera;

	uint64_t s_buttons = 0;
	int32_t s_axes[kPadAxisCount] = {0, 0, 0, 0, 32768, 32768};
	bool s_read = false;
	Screens s_screens = Screens::Both;
	Controller s_controller = Controller::GamePad;

	// what the console was told last: VPAD's trig and release are the change
	// from it, and the repeat counts from when it changed
	uint32 s_lastHold = 0;
	uint64 s_lastHoldChangeMs = 0, s_lastPulseMs = 0;
	// where the screen was last touched: a game may read it after the touch
	// ended (upstream keeps it for NGDK games)
	uint16 s_lastTouchX = 0, s_lastTouchY = 0;

	// What the imgui windows Cemu draws over the picture (the software
	// keyboard) read: a pointer and buttons for each of the two imgui
	// contexts, index 0 the TV's and 1 the GamePad's. A button pressed and
	// let go between two imgui frames (the game draws every second frame)
	// is kept for the next one, for this frame and the one before it.
	uint64_t s_newlyPressed[2] = {0, 0}, s_newlyPressedBefore[2] = {0, 0};
	bool s_imguiTouching[2] = {false, false};
	float s_imguiX[2] = {0, 0}, s_imguiY[2] = {0, 0};

	// the console's buttons (VPAD_BUTTON_*)
	enum : uint32
	{
		kVpadA = 0x8000, kVpadB = 0x4000, kVpadX = 0x2000, kVpadY = 0x1000,
		kVpadL = 0x0020, kVpadR = 0x0010, kVpadZL = 0x0080, kVpadZR = 0x0040,
		kVpadPlus = 0x0008, kVpadMinus = 0x0004, kVpadHome = 0x0002,
		kVpadUp = 0x0200, kVpadDown = 0x0100, kVpadLeft = 0x0800, kVpadRight = 0x0400,
		kVpadStickR = 0x00020000, kVpadStickL = 0x00040000,
		kVpadStickLUp = 0x10000000, kVpadStickLDown = 0x08000000, kVpadStickLLeft = 0x40000000, kVpadStickLRight = 0x20000000,
		kVpadStickRUp = 0x01000000, kVpadStickRDown = 0x00800000, kVpadStickRLeft = 0x04000000, kVpadStickRRight = 0x02000000,
		kVpadRepeat = 0x80000000,
	};

	constexpr uint32 kButtonFlags[kPadButtonCount] = {
		kVpadUp, kVpadDown, kVpadLeft, kVpadRight,
		kVpadA, kVpadB, kVpadX, kVpadY,
		kVpadL, kVpadR, kVpadZL, kVpadZR,
		kVpadPlus, kVpadMinus, kVpadHome,
		kVpadStickL, kVpadStickR,
		0, // Touch: the touch screen, not a button
	};

	bool Held(int button)
	{
		return (s_buttons >> button) & 1;
	}

	float Stick(int axis)
	{
		const float v = (float)s_axes[axis] / 32767.0f;
		return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
	}

	// a stick past half way is also a direction (upstream's thresholds: half
	// way on, a tenth to stay on)
	uint32 StickDirections(float x, float y, uint32 lastHold, uint32 left, uint32 right, uint32 down, uint32 up)
	{
		constexpr float kOn = 0.5f, kStay = 0.1f;
		uint32 hold = 0;
		if (x <= -kOn || ((lastHold & left) && x <= -kStay))
			hold |= left;
		else if (x >= kOn || ((lastHold & right) && x >= kStay))
			hold |= right;
		if (y <= -kOn || ((lastHold & down) && y <= -kStay))
			hold |= down;
		else if (y >= kOn || ((lastHold & up) && y >= kStay))
			hold |= up;
		return hold;
	}

	uint64 ConsoleMs()
	{
		return coreinit::OSGetTime() / (ESPRESSO_TIMER_CLOCK / 1000);
	}
}

namespace chimera
{
	void SetPadButtons(uint64_t mask)
	{
		for (int i = 0; i < 2; i++)
		{
			s_newlyPressedBefore[i] = s_newlyPressed[i];
			s_newlyPressed[i] = mask & ~s_buttons;
		}
		s_buttons = mask;
	}

	void SetPadAxis(int index, int32_t value)
	{
		if (index >= 0 && index < kPadAxisCount)
			s_axes[index] = value;
	}

	bool InputWasRead()
	{
		return s_read;
	}

	void BeginFrameInput()
	{
		s_read = false;
	}

	void SetScreens(Screens screens)
	{
		s_screens = screens;
	}

	Screens GetScreens()
	{
		return s_screens;
	}

	bool ShowsGamePad()
	{
		return s_screens != Screens::TV;
	}

	void PictureSize(int& w, int& h)
	{
		switch (s_screens)
		{
		case Screens::TV: w = 1280; h = 720; break;
		case Screens::GamePad: w = kPadWidth; h = kPadHeight; break;
		default: w = 1280; h = 720 + kPadHeight; break;
		}
	}

	void GamePadArea(int& x, int& y)
	{
		if (s_screens == Screens::GamePad)
		{
			x = 0;
			y = 0;
		}
		else
		{
			x = (1280 - kPadWidth) / 2;
			y = 720;
		}
	}
}

bool chimera_gamepad_connected(sint32 channel)
{
	return channel == 0;
}

// VPADRead's sample of the GamePad: upstream's VPADController::VPADRead, on
// the frame's controls and the console's clock.
void chimera_gamepad_read(VPADStatus_t& status, const BtnRepeat& repeat)
{
	s_read = true;
	chimera_input_polled();

	// with a Pro Controller the GamePad lies untouched: no button, the sticks
	// at rest, no touch
	const bool idle = s_controller == Controller::Pro;
	uint32 hold = 0;
	for (int i = 0; i < kPadButtonCount; i++)
		if (!idle && Held(i))
			hold |= kButtonFlags[i];

	const float lx = idle ? 0.0f : Stick(kAxisLeftX), ly = idle ? 0.0f : Stick(kAxisLeftY);
	const float rx = idle ? 0.0f : Stick(kAxisRightX), ry = idle ? 0.0f : Stick(kAxisRightY);
	status.leftStick.x = lx;
	status.leftStick.y = ly;
	status.rightStick.x = rx;
	status.rightStick.y = ry;
	hold |= StickDirections(lx, ly, s_lastHold, kVpadStickLLeft, kVpadStickLRight, kVpadStickLDown, kVpadStickLUp);
	hold |= StickDirections(rx, ry, s_lastHold, kVpadStickRLeft, kVpadStickRRight, kVpadStickRDown, kVpadStickRUp);
	status.hold = hold;

	// the repeat, in upstream's units (milliseconds) of the console's time
	const uint64 now = ConsoleMs();
	const uint32 currentHold = hold;
	if (currentHold != s_lastHold)
		s_lastHoldChangeMs = s_lastPulseMs = now;
	if (repeat.pulse > 0 && currentHold != 0 && s_lastHoldChangeMs + (uint64)repeat.delay <= now &&
		s_lastPulseMs + (uint64)repeat.pulse < now)
	{
		s_lastPulseMs = now;
		status.hold = hold | kVpadRepeat;
	}
	status.release = s_lastHold & ~currentHold;
	status.trig = ~s_lastHold & currentHold;
	s_lastHold = currentHold;

	// the touch screen: the point is a fraction of the whole picture; it
	// touches only where the picture shows the GamePad's screen
	status.tpData.touch = kTpTouchOff;
	status.tpData.validity = kTpInvalid;
	status.tpData.x = s_lastTouchX;
	status.tpData.y = s_lastTouchY;
	if (!idle && Held(kPadTouch) && ShowsGamePad())
	{
		int w, h, x0, y0;
		chimera::PictureSize(w, h);
		chimera::GamePadArea(x0, y0);
		const double px = (double)s_axes[kAxisTouchX] * w / 65536.0 - x0;
		const double py = (double)s_axes[kAxisTouchY] * h / 65536.0 - y0;
		if (px >= 0 && py >= 0 && px < kPadWidth && py < kPadHeight)
		{
			const float fx = (float)(px / kPadWidth), fy = (float)(py / kPadHeight);
			status.tpData.touch = kTpTouchOn;
			status.tpData.validity = kTpValid;
			status.tpData.x = s_lastTouchX = (uint16)(fx * 3883.0f + 92.0f);
			status.tpData.y = s_lastTouchY = (uint16)(4095.0f - fy * 3694.0f - 254.0f);
		}
	}
	status.tpProcessed1 = status.tpData;
	status.tpProcessed2 = status.tpData;

	// held still, face up (upstream's answer without a motion sensor)
	status.dir.x = {1, 0, 0};
	status.dir.y = {0, 1, 0};
	status.dir.z = {0, 0, 1};
	status.accXY = {1.0f, 0.0f};
}

// What Cemu's imgui windows (the software keyboard the game asks for) are
// given, in place of the host's mouse and controller (patch 0009). The touch
// screen is the mouse: a touch on the TV's part of the picture is a click in
// the TV's imgui context, one on the GamePad's part a click in the GamePad's.
// The GamePad's buttons move through the keys and press them, in one context
// only (a press in both would type every letter twice): A presses the key
// the D-pad or the left stick has moved to, B is the backspace key, Plus the
// return key.
void chimera_imgui_input(bool mainWindow, ImGuiIO& io)
{
	using namespace chimera;
	const int ctx = mainWindow ? 0 : 1;
	const uint64_t newly = s_newlyPressed[ctx] | s_newlyPressedBefore[ctx];
	s_newlyPressed[ctx] = s_newlyPressedBefore[ctx] = 0;
	const auto pressed = [&](int button) { return Held(button) || ((newly >> button) & 1); };

	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

	// the pointer: where the touch is in this context's screen
	bool touching = false;
	if (pressed(kPadTouch))
	{
		int w, h, x0, y0;
		PictureSize(w, h);
		GamePadArea(x0, y0);
		double px = (double)s_axes[kAxisTouchX] * w / 65536.0;
		double py = (double)s_axes[kAxisTouchY] * h / 65536.0;
		if (!mainWindow)
		{
			px -= x0;
			py -= y0;
		}
		const bool shown = mainWindow ? s_screens != Screens::GamePad : ShowsGamePad();
		const int sw = mainWindow ? 1280 : kPadWidth, sh = mainWindow ? 720 : kPadHeight;
		if (shown && px >= 0 && py >= 0 && px < sw && py < sh)
		{
			touching = true;
			s_imguiX[ctx] = (float)px;
			s_imguiY[ctx] = (float)py;
		}
	}
	// after a touch the pointer stays one more frame, where it was: a key
	// is pressed when the pointer lets go over it
	io.MousePos = (touching || s_imguiTouching[ctx]) ? ImVec2(s_imguiX[ctx], s_imguiY[ctx]) : ImVec2(-FLT_MAX, -FLT_MAX);
	io.MouseDown[0] = touching;
	s_imguiTouching[ctx] = touching;

	// the buttons: in the TV's context, or the GamePad's when that is all
	// the picture shows
	const bool navigates = ctx == (s_screens == Screens::GamePad ? 1 : 0);
	for (float& input : io.NavInputs)
		input = 0.0f;
	if (navigates)
	{
		const float lx = Stick(kAxisLeftX), ly = Stick(kAxisLeftY);
		io.NavInputs[ImGuiNavInput_Activate] = pressed(kPadA) ? 1.0f : 0.0f;
		// backspace and return are typed at every frame they are read in:
		// once for a press
		io.NavInputs[ImGuiNavInput_Cancel] = ((newly >> kPadB) & 1) ? 1.0f : 0.0f;
		io.NavInputs[ImGuiNavInput_Input] = ((newly >> kPadPlus) & 1) ? 1.0f : 0.0f;
		io.NavInputs[ImGuiNavInput_DpadLeft] = (pressed(kPadLeft) || lx <= -0.5f) ? 1.0f : 0.0f;
		io.NavInputs[ImGuiNavInput_DpadRight] = (pressed(kPadRight) || lx >= 0.5f) ? 1.0f : 0.0f;
		io.NavInputs[ImGuiNavInput_DpadUp] = (pressed(kPadUp) || ly >= 0.5f) ? 1.0f : 0.0f;
		io.NavInputs[ImGuiNavInput_DpadDown] = (pressed(kPadDown) || ly <= -0.5f) ? 1.0f : 0.0f;
	}
}

// The Wii U Pro Controller (the controller setting's "pro"): upstream's
// ProController, with its sticks, triggers and Home read from the frame's
// controls instead of a host controller's mappings. Its buttons reach the
// console through chimera_pro_hold (patch 0010), which upstream's WPADRead
// and KPADRead call in place of the mappings; KPADRead's repeat counts on the
// machine's clock there. It is player 0, the first Wii Remote channel.
namespace
{
	class ChimeraProController final : public ProController
	{
	public:
		ChimeraProController() : ProController(0) {}
		glm::vec2 get_axis() const override { return {Stick(kAxisLeftX), Stick(kAxisLeftY)}; }
		glm::vec2 get_rotation() const override { return {Stick(kAxisRightX), Stick(kAxisRightY)}; }
		glm::vec2 get_trigger() const override { return {Held(kPadZL) ? 1.0f : 0.0f, Held(kPadZR) ? 1.0f : 0.0f}; }
		bool is_home_down() const override { return Held(kPadHome); }
	};

	// the frame's buttons, in the package's order, as upstream's Pro
	// Controller names them
	constexpr uint32 kProIds[kPadStickR + 1] = {
		ProController::kButtonId_Up, ProController::kButtonId_Down, ProController::kButtonId_Left, ProController::kButtonId_Right,
		ProController::kButtonId_A, ProController::kButtonId_B, ProController::kButtonId_X, ProController::kButtonId_Y,
		ProController::kButtonId_L, ProController::kButtonId_R, ProController::kButtonId_ZL, ProController::kButtonId_ZR,
		ProController::kButtonId_Plus, ProController::kButtonId_Minus, ProController::kButtonId_Home,
		ProController::kButtonId_StickL, ProController::kButtonId_StickR,
	};
}

// What upstream's mappings loop gives: each held button's flag in the data
// format the game asked for.
uint32 chimera_pro_hold(const WPADController& controller, WPADDataFormat format)
{
	s_read = true;
	chimera_input_polled();
	uint32 hold = 0;
	for (int i = 0; i <= kPadStickR; i++)
		if (Held(i))
			hold |= controller.get_emulated_button_flag(format, kProIds[i]);
	return hold;
}

namespace chimera
{
	void SetController(Controller controller)
	{
		s_controller = controller;
		if (controller == Controller::Pro)
			InputManager::instance().set_controller(std::make_shared<ChimeraProController>());
	}

	Controller GetController()
	{
		return s_controller;
	}
}
