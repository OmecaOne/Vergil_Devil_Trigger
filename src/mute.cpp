// The doppelganger never speaks. Design: mute.h.

#include "mute.h"

#include <CLibUtilsQTR/Hooks.hpp>

#include <atomic>

namespace
{
	// DialogueItem::DialogueItem(quest, topic, info, speaker): builds the item's responses (text, voice file, lip sync)
	using Ctor_t = RE::DialogueItem* (*)(RE::DialogueItem*, RE::TESQuest*, RE::TESTopic*, RE::TESTopicInfo*, RE::TESObjectREFR*);
	Ctor_t g_ctor = nullptr;

	std::atomic<int> g_logged{ 0 };
	constexpr int    kLogLimit = 20;  // per session: enough to see which lines the clone tried, without flooding the log

	// a copy of the player: a dynamic reference of the player's base that isn't the player (the doppelganger, or a leftover of it)
	bool IsPlayerCopy(RE::TESObjectREFR* a_ref)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		return a_ref && player && a_ref != player && a_ref->IsDynamicForm() && a_ref->GetBaseObject() == player->GetBaseObject();
	}

	RE::DialogueItem* Ctor(RE::DialogueItem* a_this, RE::TESQuest* a_quest, RE::TESTopic* a_topic, RE::TESTopicInfo* a_info,
		RE::TESObjectREFR* a_speaker)
	{
		auto* item = g_ctor(a_this, a_quest, a_topic, a_info, a_speaker);
		if (!item || !IsPlayerCopy(a_speaker)) {
			return item;
		}
		int lines = 0;
		for (auto* response : item->responses) {
			if (response) {
				response->text = "";
				response->voice = "";
				response->voiceSound = nullptr;
				response->soundLip = false;
				response->speakerIdle = nullptr;
				++lines;
			}
		}
		if (g_logged.fetch_add(1) < kLogLimit) {
			logger::info("mute: {:08X} line {:08X} (topic {:08X} \"{}\"): {} response(s) emptied", a_speaker->GetFormID(),
				a_info ? a_info->GetFormID() : 0, a_topic ? a_topic->GetFormID() : 0, a_topic ? a_topic->GetFormEditorID() : "", lines);
		}
		return item;
	}

	// TESNPC::GetActivateText: false = no prompt for a copy of the player
	struct ActivateText
	{
		static bool thunk(RE::TESNPC* a_this, RE::TESObjectREFR* a_ref, RE::BSString& a_dst)
		{
			if (IsPlayerCopy(a_ref)) {
				a_dst = "";
				return false;
			}
			return func(a_this, a_ref, a_dst);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace Mute
{
	bool Install()
	{
		const REL::Relocation<std::uintptr_t> target{ REL::RelocationID(34413, 35220) };
		g_ctor = reinterpret_cast<Ctor_t>(clib_utilsQTR::write_prologue_hook(target.address(), Ctor));
		if (!g_ctor) {
			logger::error("mute: DialogueItem hook not installed; the doppelganger can speak");
			return false;
		}
		logger::info("mute: DialogueItem hook installed");
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_TESNPC[0] };
		ActivateText::func = vtbl.write_vfunc(0x4C, ActivateText::thunk);
		logger::info("mute: crosshair prompt hook installed (TESNPC 0x4C)");
		return true;
	}
}
