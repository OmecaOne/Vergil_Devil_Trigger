// The Sin Devil Trigger form: stages on / off, size, costume driver, mode end conditions, 1.3 save cleanup. Design: transform.h.
// Port of Dante's Devil Trigger (transform.cpp stages + lifecycle, main.cpp mode scan) for one form.

#include "transform.h"

#include "cost.h"
#include "doppel.h"
#include "shout.h"
#include "util.h"
#include "visual.h"

#include <atomic>
#include <fstream>
#include <mutex>
#include <set>
#include <unordered_map>

namespace
{
	using namespace Util;

	// ===== Forms =====

	struct Forms
	{
		RE::EffectSetting*      mode = nullptr;          // vsdtmodeMGEF 0x838 (also an OAR condition)
		RE::SpellItem*          modeSpell = nullptr;     // vsdtmodeSP 0x886: buffs, perk, cost effect
		RE::TESGlobal*          duration = nullptr;      // sdtmodeduration
		RE::BGSReferenceEffect* transformVFX = nullptr;  // vsdtransformVFX: the flash
		RE::SpellItem*          vfx4 = nullptr;          // vsdtvfx4SP: yamato flames (untransform clip)
		RE::SpellItem*          vfxExp = nullptr;        // vsdtvfxexpSP
		RE::TESForm*            flameOut = nullptr;      // JCE_outflame (copy in our ESP)
		RE::TESForm*            outOfMana = nullptr;     // outofmanasfx
		RE::TESForm*            uiActi = nullptr;        // JCE_UIacti
		RE::TESForm*            uiNote = nullptr;        // JCE_UInote (refused)
		RE::TESBoundObject*     explosion = nullptr;     // JCE010Intro_expl3
		RE::TESBoundObject*     legacyCostume = nullptr; // Vergilsindeviltrigger1: 1.3 equipped it
		RE::BGSListForm*        legacyOutfit = nullptr;  // equippedoutfit: 1.3 stored the worn armor here
	} g;

	bool g_ready = false;

	const char* Name(RE::Actor* a_actor) { return a_actor->GetName(); }

	float MagickaFraction(RE::Actor* a_actor)
	{
		auto*       av = a_actor->AsActorValueOwner();
		const float max = av->GetPermanentActorValue(RE::ActorValue::kMagicka);
		return max > 0.0f ? av->GetActorValue(RE::ActorValue::kMagicka) / max : 0.0f;
	}

	// ===== Flash and size =====

	// VisualEffect.Play done natively (a base form has no script object). The art (invisfxbody01_EDIT.nif, as Dante's) runs
	// BeginLoopEnd: ending it after 0.3 s plays its sharper end flash right with the clip.
	constexpr float kFlashSeconds = 0.3f;

	void PlayFlash(RE::Actor* a_actor)
	{
		if (auto* art = g.transformVFX ? g.transformVFX->data.artObject : nullptr) {
			a_actor->ApplyArtObject(art, kFlashSeconds);
		} else if (g.transformVFX && g.transformVFX->data.effectShader) {
			a_actor->ApplyEffectShader(g.transformVFX->data.effectShader, kFlashSeconds);
		}
	}

	// The form makes the actor larger by the size factor (INI sdtscale, default 1.2: the devil mesh is shorter than the human body, so
	// 1.3's 1.1 only matched the player's height); relative, so a race / mod scale other than 1 survives. Each actor keeps the factor it
	// got and its size before, so a slider change while transformed still undoes exactly that. After a save load while transformed
	// neither is known (no co-save): the shrink divides by the current setting.
	// The size ramps in refScale steps (percent, every kScaleStepMs) to the rounded target: the player grows while the costume fades in
	// and shrinks faster, while the dissolving armor still shows. g_scaleGen stops a running ramp.
	std::atomic<float>                            g_scale{ 1.2f };
	std::unordered_map<RE::FormID, float>         g_appliedScale;  // main thread
	std::unordered_map<RE::FormID, float>         g_scaleBase;     // main thread: refScale before the grow
	std::unordered_map<RE::FormID, std::uint32_t> g_scaleGen;      // main thread
	constexpr int                                 kScaleStepMs = 30;
	constexpr int                                 kGrowMs = 450;   // the costume's fade-in (holes 0.42 s + 0.05)
	constexpr int                                 kShrinkMs = 150;

	// refScale is in percent; rounded so that grow + shrink gives the old scale back
	void ScaleBy(RE::Actor* a_actor, float a_factor)
	{
		const float percent = std::round(static_cast<float>(a_actor->GetReferenceRuntimeData().refScale) * a_factor);
		a_actor->SetScale(percent / 100.0f);
	}

	void RampScale(RE::FormID a_id, std::uint32_t a_gen, float a_from, float a_to, int a_step, int a_steps)
	{
		auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
		if (!actor || g_scaleGen[a_id] != a_gen) {
			return;
		}
		const float percent = a_step >= a_steps ? a_to : std::round(a_from + (a_to - a_from) * a_step / a_steps);
		actor->SetScale(percent / 100.0f);
		if (a_step < a_steps) {
			Later(kScaleStepMs, [a_id, a_gen, a_from, a_to, a_step, a_steps]() { RampScale(a_id, a_gen, a_from, a_to, a_step + 1, a_steps); });
		}
	}

	// refScale (percent) to a_to over a_ms (0: at once)
	void ScaleTo(RE::Actor* a_actor, float a_to, int a_ms)
	{
		const auto  id = a_actor->GetFormID();
		const auto  gen = ++g_scaleGen[id];
		const float from = static_cast<float>(a_actor->GetReferenceRuntimeData().refScale);
		RampScale(id, gen, from, a_to, 1, std::max(1, a_ms / kScaleStepMs));
	}

	void Grow(RE::Actor* a_actor, int a_ms)
	{
		const auto  id = a_actor->GetFormID();
		const float factor = g_scale.load();
		const float base = static_cast<float>(a_actor->GetReferenceRuntimeData().refScale);
		g_appliedScale[id] = factor;
		g_scaleBase[id] = base;
		ScaleTo(a_actor, std::round(base * factor), a_ms);
	}

	// back to the size before the grow (a grow cut short shrinks from where it stopped)
	void Shrink(RE::Actor* a_actor, int a_ms)
	{
		const auto id = a_actor->GetFormID();
		float      factor = g_scale.load();
		if (const auto it = g_appliedScale.find(id); it != g_appliedScale.end()) {
			factor = it->second;
			g_appliedScale.erase(it);
		}
		float target = std::round(static_cast<float>(a_actor->GetReferenceRuntimeData().refScale) / factor);
		if (const auto it = g_scaleBase.find(id); it != g_scaleBase.end()) {
			target = it->second;
			g_scaleBase.erase(it);
		}
		ScaleTo(a_actor, target, a_ms);
	}

	// ===== Dante's Devil Trigger (cross-check) =====

	// Dante's forms (OmecaOneDanteSDT.esp, optional) and this one exclude each other: this stage on removes Dante's DT / SDT ability
	// and undoes Dante's SDT size (his INI sdtscale); a Dante form that starts while this one is on ends this one (Rescan).
	constexpr std::string_view kDantePlugin = "OmecaOneDanteSDT.esp";
	constexpr const char*      kDanteIni = "Data/OmecaOneDanteSDT.ini";

	struct DanteForms
	{
		RE::EffectSetting* mode[2] = {};       // dsdtmodeAMGEF 0x802 (DT), dsdtmodeBMGEF 0x838 (SDT)
		RE::SpellItem*     modeSpell[2] = {};  // 0x803, 0x847
	} g_dante;

	bool g_danteReady = false;

	void LookUpDante()
	{
		g_danteReady = false;
		if (!RE::TESDataHandler::GetSingleton()->LookupModByName(kDantePlugin)) {
			logger::info("transform: {} not loaded; no cross-check with Dante's forms", kDantePlugin);
			return;
		}
		bool ok = true;
		g_dante.mode[0] = Lookup<RE::EffectSetting>(0x802, kDantePlugin, ok);
		g_dante.mode[1] = Lookup<RE::EffectSetting>(0x838, kDantePlugin, ok);
		g_dante.modeSpell[0] = Lookup<RE::SpellItem>(0x803, kDantePlugin, ok);
		g_dante.modeSpell[1] = Lookup<RE::SpellItem>(0x847, kDantePlugin, ok);
		g_danteReady = ok;
		logger::info("transform: cross-check with Dante's forms {}", ok ? "on" : "off (forms missing)");
	}

	// -1 none, 0 DT, 1 SDT
	int DanteMode(RE::Actor* a_actor)
	{
		if (!g_danteReady) {
			return -1;
		}
		return Has(a_actor, g_dante.mode[1]) ? 1 : Has(a_actor, g_dante.mode[0]) ? 0 : -1;
	}

	// Dante's [SinDevilTrigger] sdtscale (his default 1.1), read when needed: his menu writes the INI at once
	float DanteScale()
	{
		float         scale = 1.1f;
		std::ifstream in(kDanteIni);
		std::string   line;
		bool          sdt = false;
		while (in && std::getline(in, line)) {
			line.erase(0, line.find_first_not_of(" \t"));
			if (!line.empty() && line[0] == '[') {
				sdt = _strnicmp(line.c_str(), "[SinDevilTrigger]", 17) == 0;
			} else if (sdt && _strnicmp(line.c_str(), "sdtscale", 8) == 0 && line.find('=') != std::string::npos) {
				try {
					scale = std::stof(line.substr(line.find('=') + 1));
				} catch (...) {}
			}
		}
		return std::clamp(scale, 0.5f, 2.0f);
	}

	// main thread: end Dante's form without his clip or sounds (this transform clip plays)
	void EndDanteForm(RE::Actor* a_actor)
	{
		const int mode = DanteMode(a_actor);
		if (mode < 0) {
			return;
		}
		a_actor->RemoveSpell(g_dante.modeSpell[0]);
		a_actor->RemoveSpell(g_dante.modeSpell[1]);
		float scale = 1.0f;
		if (mode == 1) {
			scale = DanteScale();
			ScaleBy(a_actor, 1.0f / scale);
		}
		logger::info("{} {:08X}: Dante's {} ended by this form{}", a_actor->GetName(), a_actor->GetFormID(), mode ? "SDT" : "DT",
			mode ? std::format(" (his size x{:.2f} undone)", scale) : "");
	}

	// ===== Mode end =====

	std::set<RE::FormID> g_ending;  // main thread: an end is under way (no second one until the mode is gone)

	// duration over / out of magicka: flames + stage off, then the untransform clip as animation (its payload lines bring the yamato
	// flames; without the clip they are cast here). a_animate false (dying): no clip.
	void EndMode(RE::Actor* a_actor, bool a_animate, const char* a_why)
	{
		const auto id = a_actor->GetFormID();
		if (!Transform::IsTransformed(a_actor) || g_ending.contains(id)) {
			return;
		}
		g_ending.insert(id);
		logger::info("{} {:08X}: the form ends ({})", Name(a_actor), id, a_why);
		Cast(a_actor, g.vfxExp);
		Transform::Deactivate(a_actor);
		const bool clip = a_animate && a_actor->IsPlayerRef() && !a_actor->IsDead() && Shout::PlayUntransformClip();
		if (!clip) {
			Cast(a_actor, g.vfx4);
		}
	}

	// per mode effect instance (effect updates run on worker threads)
	struct ModeState
	{
		RE::FormID    actor = 0;
		std::uint16_t uniqueID = 0;
		float         elapsed = 0.0f;
		bool          done = false;
	};
	std::mutex                                       g_lock;
	std::unordered_map<RE::ActiveEffect*, ModeState> g_modeState;

	void Forget(RE::FormID a_actor)
	{
		g_ending.erase(a_actor);
		std::scoped_lock lock(g_lock);
		std::erase_if(g_modeState, [a_actor](const auto& a_entry) { return a_entry.second.actor == a_actor; });
	}

	// ===== Costume driver (mode effect on / off) =====

	bool g_playerTransformed = false;  // the player's last scanned state

	// main thread: carry weight +/- 0.1 makes a SpeedMult change apply at once (engine quirk)
	void NudgeCarryWeight(RE::Actor* a_actor)
	{
		auto* av = a_actor->AsActorValueOwner();
		av->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kCarryWeight, 0.1f);
		av->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kCarryWeight, -0.1f);
	}

	// main thread: costume follows the mode effect; an untransformed actor's state is dropped
	void Rescan(RE::Actor* a_actor)
	{
		// both forms on: Dante's came later (this stage on removes his), so this one ends; no untransform clip (his clip plays)
		if (Transform::IsTransformed(a_actor) && DanteMode(a_actor) >= 0) {
			logger::info("{} {:08X}: Dante's {} started; this form ends", Name(a_actor), a_actor->GetFormID(), DanteMode(a_actor) ? "SDT" : "DT");
			Transform::Deactivate(a_actor);
		}
		const bool on = Transform::IsTransformed(a_actor);
		Visual::SetCostume(a_actor, on, a_actor->IsPlayerRef());  // the player's costume forms / dissolves (fade)
		if (!on) {
			Cost::Forget(a_actor->GetFormID());
			Forget(a_actor->GetFormID());
		}
		if (a_actor->IsPlayerRef() && on != g_playerTransformed) {
			g_playerTransformed = on;
			logger::info("Sin Devil Trigger {}", on ? "started" : "ended");
			NudgeCarryWeight(a_actor);
		}
	}

	std::mutex           g_pendingLock;
	std::set<RE::FormID> g_pending;  // actors whose effects changed this frame

	void ProcessPending()
	{
		std::set<RE::FormID> pending;
		{
			std::scoped_lock lock(g_pendingLock);
			pending.swap(g_pending);
		}
		for (const auto id : pending) {
			if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(id)) {
				Rescan(actor);
			}
		}
	}

	// ===== Events =====

	class EventSink final :
		public RE::BSTEventSink<RE::TESActiveEffectApplyRemoveEvent>,
		public RE::BSTEventSink<RE::TESDeathEvent>
	{
	public:
		static EventSink* GetSingleton()
		{
			static EventSink sink;
			return &sink;
		}

		// any effect applied / removed on an actor: rescan it (one task per frame)
		RE::BSEventNotifyControl ProcessEvent(const RE::TESActiveEffectApplyRemoveEvent* a_event,
			RE::BSTEventSource<RE::TESActiveEffectApplyRemoveEvent>*) override
		{
			auto* actor = a_event && a_event->target ? a_event->target->As<RE::Actor>() : nullptr;
			if (!actor) {
				return RE::BSEventNotifyControl::kContinue;
			}
			bool first = false;
			{
				std::scoped_lock lock(g_pendingLock);
				first = g_pending.empty();
				g_pending.insert(actor->GetFormID());
			}
			if (first) {
				SKSE::GetTaskInterface()->AddTask(ProcessPending);
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		// dying (dead = false): the form ends without the clip
		RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* a_event, RE::BSTEventSource<RE::TESDeathEvent>*) override
		{
			auto* actor = a_event && !a_event->dead && a_event->actorDying ? a_event->actorDying->As<RE::Actor>() : nullptr;
			if (actor) {
				const auto id = actor->GetFormID();
				SKSE::GetTaskInterface()->AddTask([id]() {
					if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id)) {
						EndMode(a, false, "dying");
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// ===== 1.3 saves =====

	// 1.3 equipped the costume (preventRemoval) and stored the worn armor in equippedoutfit. Take the costume off and out of the
	// inventory and, if it was worn, put the stored armor back on. A save made transformed keeps the form (same ability), now with
	// the drawn costume; its 1.3 size 1.1 is then the applied factor.
	void CleanUpLegacyCostume(RE::PlayerCharacter* a_player)
	{
		const auto inv = a_player->GetInventory([](RE::TESBoundObject& a_obj) { return &a_obj == g.legacyCostume; });
		if (inv.empty()) {
			return;
		}
		auto* actor = static_cast<RE::Actor*>(a_player);
		auto* equip = RE::ActorEquipManager::GetSingleton();
		bool  worn = false;
		for (const auto& [obj, data] : inv) {
			if (data.second && data.second->IsWorn()) {
				worn = true;
				equip->UnequipObject(actor, obj, nullptr, 1, nullptr, false, false, false);
			}
			CallMethod(actor, "ObjectReference", "RemoveItem", {}, static_cast<RE::TESForm*>(obj), 99, true,
				static_cast<RE::TESObjectREFR*>(nullptr));
		}
		std::uint32_t restored = 0;
		if (worn && g.legacyOutfit) {
			auto restore = [&](RE::TESForm* a_form) {
				auto* armor = a_form ? a_form->As<RE::TESObjectARMO>() : nullptr;
				if (armor && armor != g.legacyCostume && a_player->GetItemCount(armor) > 0) {
					equip->EquipObject(actor, armor, nullptr, 1, nullptr, false, false, false);
					++restored;
				}
			};
			for (auto* form : g.legacyOutfit->forms) {
				restore(form);
			}
			if (g.legacyOutfit->scriptAddedTempForms) {  // 1.3 used AddForm: these are the stored items
				for (const auto id : *g.legacyOutfit->scriptAddedTempForms) {
					restore(RE::TESForm::LookupByID(id));
				}
			}
		}
		const bool transformed = Transform::IsTransformed(actor);
		if (worn && transformed) {
			g_appliedScale[actor->GetFormID()] = 1.1f;  // 1.3's SetScale(1.1)
		} else if (worn) {
			a_player->SetScale(1.0f);
		}
		logger::info("transform: 1.3 costume removed ({} kind(s), worn {}), {} stored item(s) re-equipped, {}", inv.size(), worn, restored,
			transformed ? "still transformed (size 1.1 kept)" : "scale 1");
	}
}

namespace Transform
{
	bool OnDataLoaded()
	{
		bool ok = true;
		g.mode = Lookup<RE::EffectSetting>(0x838, kPlugin, ok);
		g.modeSpell = Lookup<RE::SpellItem>(0x886, kPlugin, ok);
		g.duration = Lookup<RE::TESGlobal>(0x814, kPlugin, ok);
		g.transformVFX = Lookup<RE::BGSReferenceEffect>(0x842, kPlugin, ok);
		g.vfx4 = Lookup<RE::SpellItem>(0x861, kPlugin, ok);
		g.vfxExp = Lookup<RE::SpellItem>(0x862, kPlugin, ok);
		g.flameOut = Lookup<RE::TESForm>(0x810, kPlugin, ok);
		g.outOfMana = Lookup<RE::TESForm>(0x837, kPlugin, ok);
		g.legacyCostume = Lookup<RE::TESBoundObject>(0xD63, kPlugin, ok);
		g.legacyOutfit = Lookup<RE::BGSListForm>(0x807, kPlugin, ok);
		bool optional = true;  // JCE is a master of the ESP, so normally present
		g.uiActi = Lookup<RE::TESForm>(0x8E9, kJCE, optional);
		g.uiNote = Lookup<RE::TESForm>(0x8EB, kJCE, optional);
		g.explosion = Lookup<RE::TESBoundObject>(0x890, kJCE, optional);
		if (!ok) {
			logger::error("transform: forms missing; the form is off");
			return false;
		}
		auto* events = RE::ScriptEventSourceHolder::GetSingleton();
		events->AddEventSink<RE::TESActiveEffectApplyRemoveEvent>(EventSink::GetSingleton());
		events->AddEventSink<RE::TESDeathEvent>(EventSink::GetSingleton());
		LookUpDante();
		g_ready = true;
		logger::info("transform: ready");
		return true;
	}

	void OnGameLoaded()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player) {
			return;
		}
		CleanUpLegacyCostume(player);
		// models of the first transform, loaded now (the load screen) instead of mid-fight: costume, the mode spell's arts, the blast
		Visual::PreloadCostume();
		if (g.modeSpell) {
			for (auto* effect : g.modeSpell->effects) {
				if (auto* art = effect && effect->baseEffect ? effect->baseEffect->data.hitEffectArt : nullptr) {
					Visual::Preload(art->GetModel(), "SDT art");
				}
			}
		}
		if (auto* blast = g.explosion ? g.explosion->As<RE::BGSExplosion>() : nullptr) {
			Visual::Preload(blast->GetModel(), "SDT blast");
		}
		// every loaded transformed actor gets its costume (the costume state isn't saved)
		g_playerTransformed = IsTransformed(player);
		Visual::SetCostume(player, g_playerTransformed);
		RE::ProcessLists::GetSingleton()->ForAllActors([](RE::Actor* a_actor) {
			if (a_actor && !a_actor->IsPlayerRef()) {
				Visual::SetCostume(a_actor, IsTransformed(a_actor));
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		logger::info("transform: game loaded, player {}", g_playerTransformed ? "transformed" : "not transformed");
	}

	bool IsTransformed(RE::Actor* a_actor) { return g_ready && Has(a_actor, g.mode); }

	void Blast(RE::Actor* a_actor)
	{
		if (!g_ready || !a_actor || !IsTransformed(a_actor)) {
			return;
		}
		PlayFlash(a_actor);
		PlaySound(g.uiActi, a_actor);
		if (g.explosion) {
			if (a_actor->IsPlayerRef()) {
				Doppel::HoldGhost(2000, "the player's SDT blast");  // the blast has no owner: it would hurt the doppel
			}
			a_actor->PlaceObjectAtMe(g.explosion, false);
		}
		logger::info("{} {:08X}: SDT blast", Name(a_actor), a_actor->GetFormID());
	}

	bool Activate(RE::Actor* a_actor, bool a_silent, bool a_blast, int a_scaleMs)
	{
		if (!g_ready || IsTransformed(a_actor)) {
			return true;
		}
		if (a_actor->IsPlayerRef()) {
			auto*       av = a_actor->AsActorValueOwner();
			const float cost = Cost::ModeCost();
			if (av->GetActorValue(RE::ActorValue::kMagicka) < cost) {
				PlaySound(g.uiNote, a_actor);
				Notify("Sin Devil Trigger: Not enough Magicka");
				logger::info("{}: transformation refused, {:.1f} magicka < cost {:.1f}", Name(a_actor),
					av->GetActorValue(RE::ActorValue::kMagicka), cost);
				return false;
			}
			av->DamageActorValue(RE::ActorValue::kMagicka, cost);
		}
		g_ending.erase(a_actor->GetFormID());
		EndDanteForm(a_actor);  // before Grow: his size goes first
		a_actor->AddSpell(g.modeSpell);
		Grow(a_actor, a_scaleMs >= 0 ? a_scaleMs : (a_silent ? 0 : kGrowMs));
		if (!a_silent && a_blast) {
			Blast(a_actor);
		}
		logger::info("{} {:08X}: transformed{} (size x{:.2f})", Name(a_actor), a_actor->GetFormID(), a_silent ? " silently" : "",
			g_appliedScale[a_actor->GetFormID()]);
		return true;
	}

	void Deactivate(RE::Actor* a_actor, bool a_silent, int a_scaleMs)
	{
		if (!g_ready) {
			return;
		}
		const bool was = IsTransformed(a_actor);
		if (!a_silent) {
			PlaySound(g.flameOut, a_actor);
			PlayFlash(a_actor);
		}
		a_actor->RemoveSpell(g.modeSpell);
		if (was) {
			Shrink(a_actor, a_scaleMs >= 0 ? a_scaleMs : (a_silent ? 0 : kShrinkMs));
		}
		if (!a_silent && MagickaFraction(a_actor) < 0.1f) {
			PlaySound(g.outOfMana, a_actor);
		}
		logger::info("{} {:08X}: untransformed{}{}", Name(a_actor), a_actor->GetFormID(), a_silent ? " silently" : "", was ? "" : " (was not transformed)");
	}

	// every frame per active script effect: the mode effect's duration (sdtmodeduration > 0)
	void OnEffectUpdate(RE::ActiveEffect* a_effect, float a_delta)
	{
		if (!g_ready || a_effect->GetBaseObject() != g.mode || a_delta <= 0.0f ||
			a_effect->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) {
			return;
		}
		const float duration = g.duration ? g.duration->value : 0.0f;
		auto*       actor = TargetActor(a_effect);
		if (duration <= 0.0f || !actor || actor->IsDead()) {
			return;
		}
		// the doppelganger (a copy of the player's base): its form is the kind of its summon or the player's (doppel.cpp)
		if (auto* player = RE::PlayerCharacter::GetSingleton(); !actor->IsPlayerRef() && player && actor->GetActorBase() == player->GetActorBase()) {
			return;
		}
		{
			std::scoped_lock lock(g_lock);
			auto&            s = g_modeState[a_effect];
			if (s.actor != actor->GetFormID() || s.uniqueID != a_effect->usUniqueID) {
				// the effect's own elapsed time is in the save: a loaded form keeps counting instead of starting over
				s = { actor->GetFormID(), a_effect->usUniqueID, (std::max)(a_effect->elapsedSeconds - a_delta, 0.0f) };
			}
			if (s.done) {
				return;
			}
			s.elapsed += a_delta;
			if (s.elapsed < duration) {
				return;
			}
			s.done = true;
		}
		const auto id = actor->GetFormID();
		SKSE::GetTaskInterface()->AddTask([id]() {
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id); a && !a->IsDead()) {
				EndMode(a, true, "duration over");
			}
		});
	}

	void OutOfMagicka(RE::FormID a_actor)
	{
		if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor); actor && !actor->IsDead()) {
			EndMode(actor, true, "out of magicka");  // no outofmanasfx here: Deactivate plays it (magicka < 10 %)
		}
	}

	void SetScale(float a_factor) { g_scale = std::clamp(a_factor, kScaleMin, kScaleMax); }

	void Reset()
	{
		g_appliedScale.clear();
		g_scaleBase.clear();
		g_ending.clear();
		g_playerTransformed = false;
		{
			std::scoped_lock lock(g_pendingLock);
			g_pending.clear();
		}
		std::scoped_lock lock(g_lock);
		g_modeState.clear();
	}
}
