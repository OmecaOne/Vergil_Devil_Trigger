#pragma once

// Doppelganger recall key ([Doppelganger] sdtdoppelrecallkey, 0 = none): a tap puts the shown clone where a summon shows it (beside the
// player, facing the player's way). Key codes in the SKSE scheme: keyboard DX scan code, mouse 256+, gamepad 266+.
// The menu's key capture (SKSE Menu Framework input callback while its window is open) and the game's input sink both feed the capture.

namespace Input
{
	void Install();               // at data load: the input event sink
	void SetRecallKey(int a_code);  // main thread (settings); 0 = the Walk/Run key
	void SetShiftKey(int a_code);   // [Doppelganger] sdtdoppelshiftkey: with the recall key held, swap places (0 = the Sprint key)
	void SetTauntKey(int a_code);   // [Doppelganger] sdtdoppeltauntkey: the SSS taunt (doppel.cpp)

	// menu: capture the next key or button (Esc cancels)
	void               BeginCapture();
	bool               IsCapturing();
	std::optional<int> TakeCaptured();  // 0 = cancelled
	bool               TryCapture(const RE::InputEvent* a_events);
	std::string        Describe(int a_code);
}
