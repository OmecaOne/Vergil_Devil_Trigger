// Settings page (SKSE Menu Framework). Design: menu.h. Port of Dante's Devil Trigger menu.cpp.

#include "menu.h"

#include "input.h"
#include "settings.h"

#include <SKSEMCP/SKSEMenuFramework.hpp>

namespace
{
	const Settings::Option* g_captureFor = nullptr;  // the key option waiting for a press

	// a key option: the key's name + "Set key" (captures the next key / button; Esc cancels) + "Clear"
	void RenderKey(const Settings::Option& a_option)
	{
		if (g_captureFor == &a_option) {
			if (const auto code = Input::TakeCaptured()) {
				g_captureFor = nullptr;
				if (*code > 0) {
					Settings::Set(a_option, static_cast<float>(*code));
					Settings::Save(a_option);
				}
			} else if (!Input::IsCapturing()) {
				g_captureFor = nullptr;
			}
		}
		const bool capturing = g_captureFor == &a_option;
		ImGuiMCP::PushID(a_option.key);
		auto text = capturing ? std::string("press a key or button (Esc = cancel)") :
		                              Input::Describe(static_cast<int>(Settings::Get(a_option)));
		if (!capturing && Settings::Get(a_option) <= 0.0f) {  // keys whose "not set" means a game control
			if (std::string_view(a_option.key) == "doppelrecallkey") {
				text = "your Walk/Run key";
			} else if (std::string_view(a_option.key) == "doppelshiftkey") {
				text = "your Sprint key";
			}
		}
		ImGuiMCP::Text("%s: %s", a_option.label, text.c_str());
		if (a_option.help && *a_option.help) {
			ImGuiMCP::SetItemTooltip("%s", a_option.help);
		}
		ImGuiMCP::SameLine();
		if (ImGuiMCP::Button("Set key") && !capturing) {
			g_captureFor = &a_option;
			Input::BeginCapture();
		}
		ImGuiMCP::SameLine();
		if (ImGuiMCP::Button("Clear")) {
			g_captureFor = nullptr;
			Settings::Set(a_option, 0.0f);
			Settings::Save(a_option);
		}
		ImGuiMCP::PopID();
	}

	// the menu window takes the input while it is open: key presses for the capture come through here
	bool __stdcall OnMenuInput(RE::InputEvent* a_event)
	{
		return a_event && Input::IsCapturing() && Input::TryCapture(a_event);
	}

	// one row: slider (or checkbox) + Default button; a change is applied at once and saved when the control is released
	void RenderOption(const Settings::Option& a_option)
	{
		if (a_option.isKey) {
			RenderKey(a_option);
			return;
		}
		ImGuiMCP::PushID(a_option.key);
		float value = Settings::Get(a_option);
		bool  changed = false;
		bool  save = false;
		if (a_option.choices) {
			ImGuiMCP::Text("%s", a_option.label);
			int              current = static_cast<int>(value);
			int              i = 0;
			std::string_view rest = a_option.choices;
			while (!rest.empty()) {
				const auto       bar = rest.find('|');
				const std::string name(rest.substr(0, bar));
				rest = bar == std::string_view::npos ? std::string_view{} : rest.substr(bar + 1);
				ImGuiMCP::SameLine();
				if (ImGuiMCP::RadioButton(name.c_str(), &current, i)) {
					value = static_cast<float>(current);
					changed = save = true;
				}
				++i;
			}
		} else if (!a_option.format) {
			bool on = value != 0.0f;
			if (ImGuiMCP::Checkbox(a_option.label, &on)) {
				value = on ? 1.0f : 0.0f;
				changed = save = true;
			}
		} else {
			changed = ImGuiMCP::SliderFloat(a_option.label, &value, a_option.min, a_option.max, a_option.format);
			save = ImGuiMCP::IsItemDeactivatedAfterEdit();
		}
		if (a_option.help && *a_option.help) {
			ImGuiMCP::SetItemTooltip("%s", a_option.help);
		}
		ImGuiMCP::SameLine();
		if (ImGuiMCP::Button("Default")) {
			value = a_option.defaultValue;
			changed = save = true;
		}
		if (changed) {
			Settings::Set(a_option, value);
		}
		if (save) {
			Settings::Save(a_option);
		}
		ImGuiMCP::PopID();
	}

	// the options of one page; an option without its own page is on the one named like its INI section (none: [SinDevilTrigger])
	void RenderPage(std::string_view a_page)
	{
		for (const auto& option : Settings::Options()) {
			const char* page = option.page ? option.page : option.section;
			if (a_page == (page ? page : "")) {
				RenderOption(option);
			}
		}
	}

	void __stdcall RenderTransformation()
	{
		ImGuiMCP::TextWrapped("%s", "Changes apply at once and are saved to OmecaOneVergilSDT.ini. Effect bonuses (attack speed, movement, "
									"stamina, health regen, armor, resist, shout cooldown) and the size apply at the next transformation. "
									"Hover a setting for details.");
		RenderPage("");
	}

	void __stdcall RenderDoppelganger()
	{
		ImGuiMCP::TextWrapped("%s", "Changes apply at once and are saved to OmecaOneVergilSDT.ini ([Doppelganger]). Tap the shout to summon "
									"(weapon sheathed: human, drawn: devil) or banish. Hover a setting for details.");
		RenderPage("Doppelganger");
	}

	void __stdcall RenderTaunt()
	{
		ImGuiMCP::TextWrapped("%s", "Changes apply at once and are saved to OmecaOneVergilSDT.ini ([Doppelganger]). The effects below the key belong to "
									"the plain taunt (taunt key alone) with enemies around. Hover a setting for details.");
		RenderPage("Taunt");
	}
}

namespace Menu
{
	void Register()
	{
		// IsInstalled() only checks the file; on a runtime the framework doesn't support, SKSE doesn't load it and every call is a no-op.
		if (!SKSEMenuFramework::IsInstalled() || !REX::W32::GetModuleHandleW(L"SKSEMenuFramework")) {
			logger::info("menu: SKSE Menu Framework not installed or not loaded; no settings page");
			return;
		}
		SKSEMenuFramework::SetSection("Vergil's Devil Trigger");
		SKSEMenuFramework::AddSectionItem("Doppelganger", RenderDoppelganger);
		SKSEMenuFramework::AddSectionItem("Sin Devil Trigger", RenderTransformation);
		SKSEMenuFramework::AddSectionItem("Taunt", RenderTaunt);
		SKSEMenuFramework::AddInputEvent(OnMenuInput);
		logger::info("menu: settings page registered");
	}
}
