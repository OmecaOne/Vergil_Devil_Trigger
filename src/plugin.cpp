// VergilSinDevilTrigger: the SKSE plugin of "Vergil's Sin Devil Trigger" (OmecaOneVergilSDT.esp). No Papyrus scripts.
// This file: plugin entry and messaging. The modules:
// - Shout (shout.cpp): the all-in-one shout's tap / hold input, OAR clip requests and clip markers, the ScriptEffect hooks.
// - Transformation (transform.cpp): the Sin Devil Trigger form's stages, size, costume driver, end conditions, 1.3 save cleanup.
// - Magicka cost (cost.cpp): drain while transformed, activation cost.
// - Visual override (visual.cpp): the costume drawn over the worn gear, its fade in / out.
// - Yamato (yamato.cpp): Chaos Yamato's scabbard comes and goes with the sword; devil sword models in the form (optional).
// - Doppelganger (doppel.cpp): the summoned flag, spawn / banish of the player copy, gear, combat style, its keys and effects.
// - Mimic (mimic.cpp): the clone copies the player's moves, casts and OAR picks.
// - Mute (mute.cpp): the doppelganger never speaks (DialogueItem hook).
// - Input (input.cpp): the doppelganger's keys (recall / sync, shift, taunt) and the menu's key capture.
// - Settings (settings.cpp): the INI, written into the forms; changed live by the menu (menu.cpp, SKSE Menu Framework, optional).

#include <CLibUtilsQTR/Logging.hpp>

#include "cost.h"
#include "doppel.h"
#include "input.h"
#include "menu.h"
#include "mimic.h"
#include "mute.h"
#include "settings.h"
#include "shout.h"
#include "taunt.h"
#include "transform.h"
#include "visual.h"
#include "yamato.h"

namespace
{
	constexpr std::string_view kPlugin = "OmecaOneVergilSDT.esp";

	void Reset()
	{
		Visual::Reset();
		Cost::Reset();
		Transform::Reset();
		Shout::Reset();
		Doppel::Reset();
		Mimic::Reset();
		Yamato::Reset();
		Taunt::Reset();
	}

	// data loaded: INI + forms; before a load: reset; after a load / new game: per-save setup
	void OnMessage(SKSE::MessagingInterface::Message* a_message)
	{
		switch (a_message->type) {
		case SKSE::MessagingInterface::kPostLoad:
			Mimic::Install();  // after every plugin's load, so the clip hooks wrap OAR's
			break;
		case SKSE::MessagingInterface::kPostPostLoad:
			Doppel::OnPluginsLoaded();
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			Doppel::OnPluginsLoaded();  // retry: Precision's API isn't always ready at kPostPostLoad
			if (!RE::TESDataHandler::GetSingleton()->LookupModByName(kPlugin)) {
				logger::error("{} is not loaded; nothing to do", kPlugin);
				return;
			}
			Settings::Load();
			Visual::OnDataLoaded();
			Yamato::OnDataLoaded();
			Transform::OnDataLoaded();
			Doppel::OnDataLoaded();
			Shout::OnDataLoaded();
			Taunt::OnDataLoaded();
			Menu::Register();
			Input::Install();
			break;
		case SKSE::MessagingInterface::kSaveGame:
			Doppel::OnSave();
			Taunt::OnSave();
			if (Doppel::IsSummoned()) {  // check: the save's name carries the player's name, not base 0x7's
				logger::info("saved with the doppelganger out: {}", a_message->data ? static_cast<const char*>(a_message->data) : "?");
			}
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			Reset();
			break;
		case SKSE::MessagingInterface::kNewGame:
		case SKSE::MessagingInterface::kPostLoadGame:
			if (a_message->type == SKSE::MessagingInterface::kNewGame) {
				Reset();
			}
			Settings::OnGameLoaded();
			Shout::OnGameLoaded();
			Yamato::OnGameLoaded();  // before the costumes: the devil models
			Transform::OnGameLoaded();
			Doppel::OnGameLoaded();
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	// CommonLib-NG 16 opens <plugin>.log itself by default; SetupLog below would then fail to rotate the open file and throw
	// (SKSE: "fatal error occurred while loading plugin"). Logging is SetupLog's job. Trampoline: two call hooks each in visual.cpp, yamato.cpp and doppel.cpp (melee hit).
	SKSE::Init(a_skse, { .log = false, .trampoline = true, .trampolineSize = 128 });
	clib_utilsQTR::SetupLog();

	// names the build and the game version, so a bug report's log shows both
	logger::info("Plugin {} loaded: {} build on Skyrim {} ({})", SKSE::PluginDeclaration::GetSingleton()->GetVersion().string("."),
		PLUGIN_RUNTIME_NAME, REL::Module::get().version().string("."), REL::Module::IsSE() ? "SE" : "AE");

	if (!Visual::Install()) {
		logger::error("visual: hooks not installed; the costume won't be drawn");
	}
	Yamato::Install();
	Shout::Install();
	Mute::Install();
	Doppel::Install();
	if (!SKSE::GetMessagingInterface()->RegisterListener(OnMessage)) {
		logger::critical("Failed to register the SKSE message listener");
		return false;
	}
	return true;
}
