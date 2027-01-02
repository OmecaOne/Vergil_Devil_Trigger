// Doppelganger recall key and the menu's key capture. Design: input.h. Key names and codes as in Shadow Clone Jutsu's input.cpp.

#include "input.h"

#include "doppel.h"

#include <map>

namespace
{
	std::atomic<int>  g_recallKey{ 0 };      // 0 = the Walk/Run key
	std::atomic<int>  g_tauntKey{ 0 };
	std::atomic<int>  g_shiftKey{ 0 };       // 0 = the Sprint key
	bool              g_recallHeld = false;  // input thread: the recall key is down
	bool              g_shifted = false;     // input thread: a shift happened during this recall-key hold (no recall at the release)
	bool              g_syncOn = false;      // input thread: the recall key is held past kSyncHoldSecs: the clone moves with you (no recall at the release)
	constexpr float   kSyncHoldSecs = 0.3f;  // a shorter press is a tap (recall)
	std::atomic<bool> g_capturing{ false };
	std::atomic<int>  g_captured{ -1 };

	std::uint32_t GamepadCode(std::uint32_t a_mask)
	{
		switch (a_mask) {
		case 0x0001: return 266;  // D-pad up
		case 0x0002: return 267;
		case 0x0004: return 268;
		case 0x0008: return 269;
		case 0x0010: return 270;  // Start
		case 0x0020: return 271;  // Back
		case 0x0040: return 272;  // LS
		case 0x0080: return 273;  // RS
		case 0x0100: return 274;  // LB
		case 0x0200: return 275;  // RB
		case 0x1000: return 276;  // A
		case 0x2000: return 277;  // B
		case 0x4000: return 278;  // X
		case 0x8000: return 279;  // Y
		case 0x0009: return 280;  // LT
		case 0x000A: return 281;  // RT
		default: return 0;
		}
	}

	std::uint32_t CodeOf(const RE::ButtonEvent* a_event)
	{
		const auto id = a_event->GetIDCode();
		switch (a_event->GetDevice()) {
		case RE::INPUT_DEVICE::kKeyboard: return id;
		case RE::INPUT_DEVICE::kMouse: return id + 256;
		case RE::INPUT_DEVICE::kGamepad: return GamepadCode(id);
		default: return 0;
		}
	}

	const char* KeyName(int a_code)
	{
		static const std::map<int, const char*> names{ { 1, "Esc" }, { 2, "1" }, { 3, "2" }, { 4, "3" }, { 5, "4" }, { 6, "5" }, { 7, "6" },
			{ 8, "7" }, { 9, "8" }, { 10, "9" }, { 11, "0" }, { 12, "-" }, { 13, "=" }, { 14, "Backspace" }, { 15, "Tab" }, { 16, "Q" },
			{ 17, "W" }, { 18, "E" }, { 19, "R" }, { 20, "T" }, { 21, "Y" }, { 22, "U" }, { 23, "I" }, { 24, "O" }, { 25, "P" }, { 26, "[" },
			{ 27, "]" }, { 28, "Enter" }, { 29, "L-Ctrl" }, { 30, "A" }, { 31, "S" }, { 32, "D" }, { 33, "F" }, { 34, "G" }, { 35, "H" },
			{ 36, "J" }, { 37, "K" }, { 38, "L" }, { 39, ";" }, { 40, "'" }, { 41, "`" }, { 42, "L-Shift" }, { 43, "\\" }, { 44, "Z" },
			{ 45, "X" }, { 46, "C" }, { 47, "V" }, { 48, "B" }, { 49, "N" }, { 50, "M" }, { 51, "," }, { 52, "." }, { 53, "/" },
			{ 54, "R-Shift" }, { 56, "L-Alt" }, { 57, "Space" }, { 58, "Caps Lock" }, { 59, "F1" }, { 60, "F2" }, { 61, "F3" }, { 62, "F4" },
			{ 63, "F5" }, { 64, "F6" }, { 65, "F7" }, { 66, "F8" }, { 67, "F9" }, { 68, "F10" }, { 87, "F11" }, { 88, "F12" },
			{ 157, "R-Ctrl" }, { 184, "R-Alt" }, { 199, "Home" }, { 200, "Up" }, { 201, "PgUp" }, { 203, "Left" }, { 205, "Right" },
			{ 207, "End" }, { 208, "Down" }, { 209, "PgDn" }, { 210, "Insert" }, { 211, "Delete" }, { 256, "Mouse 1" }, { 257, "Mouse 2" },
			{ 258, "Mouse 3" }, { 259, "Mouse 4" }, { 260, "Mouse 5" }, { 261, "Mouse 6" }, { 262, "Mouse 7" }, { 263, "Mouse 8" },
			{ 264, "Wheel up" }, { 265, "Wheel down" }, { 266, "Pad Up" }, { 267, "Pad Down" }, { 268, "Pad Left" }, { 269, "Pad Right" },
			{ 270, "Pad Start" }, { 271, "Pad Back" }, { 272, "Pad LS" }, { 273, "Pad RS" }, { 274, "Pad LB" }, { 275, "Pad RB" },
			{ 276, "Pad A" }, { 277, "Pad B" }, { 278, "Pad X" }, { 279, "Pad Y" }, { 280, "Pad LT" }, { 281, "Pad RT" } };
		const auto it = names.find(a_code);
		return it != names.end() ? it->second : nullptr;
	}

	bool TryCaptureButton(const RE::ButtonEvent* a_button)
	{
		if (!g_capturing || !a_button->IsDown()) {
			return false;
		}
		const auto code = CodeOf(a_button);
		if (!code) {
			return false;
		}
		g_captured = code == 1 ? 0 : static_cast<int>(code);  // Esc cancels
		g_capturing = false;
		return true;
	}

	// the SKSE Menu Framework window takes the input without pausing the game: its export tells whether one is open
	bool MenuWindowOpen()
	{
		using Fn = bool (*)();
		static const auto fn = []() -> Fn {
			const auto module = REX::W32::GetModuleHandleW(L"SKSEMenuFramework");
			return module ? reinterpret_cast<Fn>(REX::W32::GetProcAddress(module, "IsAnyBlockingWindowOpened")) : nullptr;
		}();
		return fn && fn();
	}

	// the recall key: the set key, else the game's Walk/Run key (user event "Run")
	bool IsRecall(const RE::ButtonEvent* a_button, int a_code, int a_key)
	{
		return a_key > 0 ? a_code == a_key : a_button->QUserEvent() == RE::UserEvents::GetSingleton()->run;
	}

	// only in gameplay: not in a menu, the console or a paused game
	bool InGameplay()
	{
		auto* ui = RE::UI::GetSingleton();
		return ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::Console::MENU_NAME) && !ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME) &&
		       !MenuWindowOpen();
	}

	struct Sink : RE::BSTEventSink<RE::InputEvent*>
	{
		static Sink* GetSingleton()
		{
			static Sink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_events, RE::BSTEventSource<RE::InputEvent*>*) override
		{
			if (!a_events) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const int key = g_recallKey.load();
			const int taunt = g_tauntKey.load();
			const int shift = g_shiftKey.load();
			for (auto* e = *a_events; e; e = e->next) {
				const auto* button = e->AsButtonEvent();
				if (!button) {
					continue;
				}
				const int code = static_cast<int>(CodeOf(button));
				// recall key: a tap recalls at the release; held past kSyncHoldSecs the clone moves with your input until the release (1.3's
				// sync); the shift key pressed while it is held swaps places instead of the recall
				if (IsRecall(button, code, key) && button->IsUp()) {
					if (g_syncOn) {
						SKSE::GetTaskInterface()->AddTask([]() { Doppel::SyncHold(false); });
					} else if (g_recallHeld && !g_shifted && InGameplay()) {
						SKSE::GetTaskInterface()->AddTask([]() { Doppel::RecallByKey(); });
					}
					if (g_recallHeld) {
						SKSE::GetTaskInterface()->AddTask([]() { Doppel::SyncKey(false); });
					}
					g_recallHeld = false;
					g_syncOn = false;
					continue;
				}
				if (IsRecall(button, code, key) && button->IsHeld() && !button->IsDown() && g_recallHeld && !g_syncOn &&
					button->HeldDuration() >= kSyncHoldSecs && InGameplay()) {
					g_syncOn = true;
					SKSE::GetTaskInterface()->AddTask([]() { Doppel::SyncHold(true); });
					continue;
				}
				if (!button->IsDown()) {  // IsDown: the first frame of a press
					continue;
				}
				if (TryCaptureButton(button)) {
					continue;
				}
				if (IsRecall(button, code, key)) {
					g_recallHeld = InGameplay();
					g_shifted = false;
					if (g_recallHeld) {  // tap or hold, it's a sync: the player's sparks at the press, not at the release
						SKSE::GetTaskInterface()->AddTask([]() {
							Doppel::SyncKey(true);
							Doppel::RecallPressFx();
						});
					}
					continue;
				}
				if (g_recallHeld && !IsRecall(button, code, key)) {
					const bool sprint = shift <= 0 && button->QUserEvent() == RE::UserEvents::GetSingleton()->sprint;
					if ((shift > 0 && code == shift) || sprint) {
						g_shifted = true;
						if (InGameplay()) {
							SKSE::GetTaskInterface()->AddTask([]() { Doppel::ShiftByKey(); });
						}
						continue;
					}
				}
				// a taunt mod's hotkey stays the mod's own (also when ours is the same key), except with the recall key held; no recall at
				// that key's release then. Our key on another input: a plain taunt, with the recall key held the dance
				const int modTaunt = Doppel::TauntModKey();
				if (modTaunt > 0 && code == modTaunt) {
					if (g_recallHeld && InGameplay()) {
						g_shifted = true;
						SKSE::GetTaskInterface()->AddTask([]() { Doppel::TauntByMod("hotkey"); });
					}
				} else if (taunt > 0 && code == taunt && InGameplay()) {
					g_shifted = g_recallHeld;
					SKSE::GetTaskInterface()->AddTask([dance = g_recallHeld]() { dance ? Doppel::TauntByKey() : Doppel::PlainTaunt(); });
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
}

namespace Input
{
	void Install()
	{
		if (auto* devices = RE::BSInputDeviceManager::GetSingleton()) {
			devices->AddEventSink(Sink::GetSingleton());
			logger::info("input: sink installed (recall key {})", g_recallKey.load() > 0 ? Describe(g_recallKey.load()) : std::string("Walk/Run (not set)"));
		}
	}

	void SetRecallKey(int a_code)
	{
		if (g_recallKey.exchange(a_code) != a_code) {
			logger::info("input: doppelganger recall key {}", a_code > 0 ? Describe(a_code) : std::string("Walk/Run (not set)"));
		}
	}

	void SetShiftKey(int a_code)
	{
		if (g_shiftKey.exchange(a_code) != a_code) {
			logger::info("input: doppelganger shift key {}", a_code > 0 ? Describe(a_code) : std::string("Sprint (not set)"));
		}
	}

	void SetTauntKey(int a_code)
	{
		if (g_tauntKey.exchange(a_code) != a_code) {
			logger::info("input: doppelganger taunt key {}", Describe(a_code));
		}
	}

	void BeginCapture()
	{
		g_captured = -1;
		g_capturing = true;
	}

	bool IsCapturing() { return g_capturing; }

	std::optional<int> TakeCaptured()
	{
		const int c = g_captured.exchange(-1);
		return c >= 0 ? std::optional<int>(c) : std::nullopt;
	}

	bool TryCapture(const RE::InputEvent* a_events)
	{
		for (auto* e = a_events; e; e = e->next) {
			if (const auto* button = e->AsButtonEvent(); button && TryCaptureButton(button)) {
				return true;
			}
		}
		return false;
	}

	std::string Describe(int a_code)
	{
		if (a_code <= 0) {
			return "none";
		}
		const auto* name = KeyName(a_code);
		return name ? std::format("{} ({})", name, a_code) : std::format("Key {}", a_code);
	}
}
