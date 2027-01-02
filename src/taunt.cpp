// The effects of the taunt and of the doppelganger's dance. Design notes: taunt.h.

#include "taunt.h"
#include "util.h"

#include <chrono>
#include <map>
#include <random>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;
	using Style = RE::TESCombatStyle;
	using Util::Later;

	constexpr float kRange = 2500.0f;
	constexpr int   kReactMs = 700;
	constexpr int   kStepMs = 250;
	constexpr auto  kDrawTime = std::chrono::seconds(6);
	constexpr auto  kRageTime = std::chrono::seconds(10);
	constexpr auto  kFearPause = std::chrono::seconds(60);
	constexpr auto  kDanceTime = std::chrono::seconds(40);  // longer than the dance: DanceEnded ends it
	constexpr float kWeakLevel = 0.6f;    // weak: at most this share of the player's level, or
	constexpr float kWeakFloor = 5.0f;    // at most this level
	constexpr float kFinished = 0.9f;     // share of the clip that counts as finished (the blend out cuts the last frames)

	// everything below: main thread
	Taunt::Settings   g_settings;
	RE::SpellItem*    g_fear = nullptr;
	Clock::time_point g_expect{};
	bool              g_active = false;  // our taunt clip plays, with enemies around
	int               g_run = 0;         // the current taunt: delayed steps of an older one do nothing
	int               g_danceRun = 0;    // the same for the dances
	bool              g_danceFight = false;  // the dance started with enemies around
	bool              g_loop = false;    // Step is queued

	struct Drawn
	{
		RE::ActorHandle   actor;
		RE::ActorHandle   target;  // the player, or the dancing doppelganger
		Clock::time_point until;
		Clock::time_point again;       // next StartCombat, while the target isn't among its combat targets
		int               turned = 0;  // times its target was set back
		bool              afraid = false;  // waits for the end of its fear
	};
	struct Raged
	{
		RE::ActorHandle   actor;
		Style*            original;
		Style*            angry;
		Clock::time_point until;
	};
	std::vector<Drawn>                         g_drawn;
	std::vector<Raged>                         g_raged;
	std::map<RE::FormID, Clock::time_point>    g_feared;  // last fear roll

	bool Roll(float a_percent)
	{
		static std::mt19937 engine{ std::random_device{}() };
		return std::uniform_real_distribution<float>(0.0f, 100.0f)(engine) < a_percent;
	}

	std::vector<RE::Actor*> Enemies(RE::PlayerCharacter* a_player)
	{
		std::vector<RE::Actor*> found;
		RE::ProcessLists::GetSingleton()->ForAllActors([&](RE::Actor* a_actor) {
			if (a_actor && !a_actor->IsPlayerRef() && !a_actor->IsDead() && a_actor->Is3DLoaded() && a_actor->IsInCombat() &&
				!a_actor->IsPlayerTeammate() && a_actor->GetActorRuntimeData().combatController &&
				a_actor->GetPosition().GetDistance(a_player->GetPosition()) <= kRange && a_actor->IsHostileToActor(a_player)) {
				found.push_back(a_actor);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		return found;
	}

	// ===== Enraged =====

	// one copy per combat style, kept for the session: a controller may still point at it
	Style* Angry(Style* a_style)
	{
		static std::map<Style*, Style*> copies;
		auto&                           copy = copies[a_style];
		if (!copy) {
			copy = static_cast<Style*>(::operator new(sizeof(Style)));
			std::memcpy(static_cast<void*>(copy), a_style, sizeof(Style));
			auto& general = copy->generalData;
			general.offensiveMult = std::max(1.0f, general.offensiveMult * 1.5f);
			general.groupOffensiveMult = std::max(1.0f, general.groupOffensiveMult * 1.5f);
			general.defensiveMult *= 0.2f;
			general.avoidThreatChance = 0.0f;
			copy->closeRangeData.circleMult = 0.0f;
			copy->closeRangeData.fallbackMult = 0.0f;
			copy->closeRangeData.stalkTimeMult = 0.0f;
		}
		return copy;
	}

	bool Enrage(RE::Actor* a_actor)
	{
		const auto until = Clock::now() + kRageTime;
		auto*      controller = a_actor->GetActorRuntimeData().combatController;
		for (auto& r : g_raged) {
			if (r.actor.get().get() == a_actor && controller->combatStyle == r.angry) {
				r.until = until;
				return true;
			}
		}
		auto* style = controller->combatStyle;
		if (!style) {
			return false;
		}
		auto* angry = Angry(style);
		controller->combatStyle = angry;
		g_raged.push_back({ a_actor->GetHandle(), style, angry, until });
		return true;
	}

	void CalmDown(const Raged& a_raged)
	{
		const auto actor = a_raged.actor.get();
		auto*      controller = actor ? actor->GetActorRuntimeData().combatController : nullptr;
		if (controller && controller->combatStyle == a_raged.angry) {  // else it left the fight, or something else set a style
			controller->combatStyle = a_raged.original;
		}
	}

	// ===== Drawn =====

	// its target = a_target, as the engine's own choice would write it. Not mid-swing: the hit would resolve against the old target
	bool Turn(RE::Actor* a_actor, RE::Actor* a_target)
	{
		auto& data = a_actor->GetActorRuntimeData();
		auto* controller = data.combatController;
		const auto target = a_target->GetHandle();
		if (!controller || data.currentCombatTarget == target || a_actor->IsAttacking() || !a_actor->IsCombatTarget(a_target)) {
			return false;
		}
		controller->previousTargetHandle = controller->targetHandle;
		controller->targetHandle = target;
		data.currentCombatTarget = target;
		return true;
	}

	// one pull: into combat with the target if it isn't yet (at most once a second), then its target
	void Pull(Drawn& a_drawn, RE::Actor* a_actor, RE::Actor* a_target)
	{
		if (const auto now = Clock::now(); now >= a_drawn.again && !a_actor->IsCombatTarget(a_target)) {
			a_drawn.again = now + std::chrono::seconds(1);
			Util::CallMethod(a_actor, "Actor", "StartCombat", {}, static_cast<RE::Actor*>(a_target));
		}
		a_drawn.turned += Turn(a_actor, a_target);
	}

	// ===== Fear =====

	bool CanFear(RE::Actor* a_actor, RE::PlayerCharacter* a_player)
	{
		const auto* base = a_actor->GetActorBase();
		if (!g_fear || !base || base->IsUnique() || a_actor->IsEssential() || a_actor->IsProtected() ||
			a_actor->GetLevel() > std::max(a_player->GetLevel() * kWeakLevel, kWeakFloor)) {
			return false;
		}
		for (const auto* keyword : { "ActorTypeUndead", "ActorTypeDaedra", "ActorTypeDwarven", "ActorTypeDragon" }) {
			if (a_actor->HasKeywordString(keyword)) {
				return false;
			}
		}
		const auto now = Clock::now();
		const auto it = g_feared.find(a_actor->GetFormID());
		return it == g_feared.end() || now - it->second > kFearPause;
	}

	void Frighten(RE::Actor* a_actor, RE::PlayerCharacter* a_player)
	{
		if (auto* caster = a_player->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
			// magnitude = the highest level it works on
			const float level = std::max(static_cast<float>(a_player->GetLevel()), kWeakFloor) + 1.0f;
			caster->CastSpellImmediate(g_fear, false, a_actor, 1.0f, false, level, a_player);
		}
	}

	bool IsAfraid(RE::Actor* a_actor)
	{
		const auto* effect = g_fear && !g_fear->effects.empty() ? g_fear->effects[0]->baseEffect : nullptr;
		return effect && a_actor->AsMagicTarget()->HasMagicEffect(const_cast<RE::EffectSetting*>(effect));
	}

	// ===== Running =====

	void Step()
	{
		g_loop = false;
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const auto now = Clock::now();
		std::erase_if(g_drawn, [&](Drawn& d) {
			const auto actor = d.actor.get();
			const auto target = d.target.get();
			if (!player || !actor || actor->IsDead() || !target || target->IsDead() || target->IsDisabled()) {
				return true;
			}
			if (d.afraid) {
				if (now < d.until && IsAfraid(actor.get())) {
					return false;
				}
				d.afraid = false;
				logger::info("taunt: {:08X} '{}' is over its fear: {}", actor->GetFormID(), actor->GetName(),
					actor->IsInCombat() ? "drawn to your doppelganger" : "out of the fight");
			}
			if (!actor->IsInCombat()) {
				return true;
			}
			if (now >= d.until) {
				if (d.turned > 1) {
					logger::info("taunt: {:08X} '{}' had turned away {} time(s) meanwhile", actor->GetFormID(), actor->GetName(), d.turned - 1);
				}
				return true;
			}
			Pull(d, actor.get(), target.get());
			return false;
		});
		std::erase_if(g_raged, [&](const Raged& r) {
			if (now < r.until) {
				return false;
			}
			CalmDown(r);
			return true;
		});
		if (!g_drawn.empty() || !g_raged.empty()) {
			g_loop = true;
			Later(kStepMs, Step);
		}
	}

	// the reward of a finished taunt, or of a dance that lasted as long as one
	void Refill(const char* a_what)
	{
		auto*       player = RE::PlayerCharacter::GetSingleton();
		auto*       values = player ? player->AsActorValueOwner() : nullptr;
		const float gain = values ? values->GetPermanentActorValue(RE::ActorValue::kMagicka) * g_settings.magicka / 100.0f : 0.0f;
		if (gain <= 0.0f) {
			return;
		}
		const float before = values->GetActorValue(RE::ActorValue::kMagicka);
		values->RestoreActorValue(RE::ActorValue::kMagicka, gain);
		logger::info("taunt: {}: up to {:.0f} magicka back ({:.0f} -> {:.0f})", a_what, gain, before, values->GetActorValue(RE::ActorValue::kMagicka));
	}

	// every enemy in range reacts; a_target: whom the drawn ones go for, a_time: how long
	void Provoke(RE::Actor* a_target, Clock::duration a_time)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !a_target) {
			return;
		}
		int feared = 0, drawn = 0, turned = 0, raged = 0;
		const auto enemies = Enemies(player);
		for (auto* enemy : enemies) {
			if (g_settings.fear > 0.0f && CanFear(enemy, player)) {
				g_feared[enemy->GetFormID()] = Clock::now();
				if (Roll(g_settings.fear)) {
					Frighten(enemy, player);
					++feared;
					if (g_settings.draw && !a_target->IsPlayerRef()) {  // a dance outlasts the fear: then it goes for the doppelganger
						Drawn d{ enemy->GetHandle(), a_target->GetHandle(), Clock::now() + a_time };
						d.afraid = true;
						std::erase_if(g_drawn, [&](const Drawn& a_old) { return a_old.actor == d.actor; });
						g_drawn.push_back(d);
					}
					continue;
				}
			}
			if (g_settings.draw) {
				Drawn d{ enemy->GetHandle(), a_target->GetHandle(), Clock::now() + a_time };
				Pull(d, enemy, a_target);
				turned += d.turned;
				++drawn;
				std::erase_if(g_drawn, [&](const Drawn& a_old) { return a_old.actor == d.actor; });
				g_drawn.push_back(d);
			}
			if (Roll(g_settings.enrage) && Enrage(enemy)) {
				++raged;
			}
		}
		logger::info("taunt: {} enem{} in range: {} drawn to {} ({} turned at once), {} enraged, {} frightened", enemies.size(), enemies.size() == 1 ? "y" : "ies",
			drawn, a_target->IsPlayerRef() ? "you" : "your doppelganger", turned, raged, feared);
		if (!g_loop && (!g_drawn.empty() || !g_raged.empty())) {
			g_loop = true;
			Later(kStepMs, Step);
		}
	}
}

namespace Taunt
{
	void Configure(const Settings& a_settings) { g_settings = a_settings; }

	void OnDataLoaded()
	{
		bool ok = true;
		g_fear = Util::Lookup<RE::SpellItem>(0xD92, Util::kPlugin, ok);  // vsdtTauntFearSP
	}

	void Reset()
	{
		// the enemies go with the old game; the style copies stay allocated
		g_drawn.clear();
		g_raged.clear();
		g_feared.clear();
		g_active = g_loop = false;
		g_expect = {};
		++g_run;
		++g_danceRun;
	}

	void OnSave()
	{
		for (const auto& r : g_raged) {
			CalmDown(r);
		}
		g_raged.clear();
	}

	void Expect() { g_expect = Clock::now(); }

	void ClipStarted()
	{
		const bool ours = Clock::now() - g_expect < std::chrono::seconds(1);
		g_expect = {};
		++g_run;
		auto* player = RE::PlayerCharacter::GetSingleton();
		g_active = ours && player && !Enemies(player).empty();
		if (!g_active) {
			return;
		}
		Later(kReactMs, [run = g_run]() {
			if (g_active && run == g_run) {
				Provoke(RE::PlayerCharacter::GetSingleton(), kDrawTime);
			}
		});
	}

	void ClipEnded(float a_share)
	{
		if (!std::exchange(g_active, false)) {
			return;
		}
		const bool finished = a_share >= kFinished;
		logger::info("taunt: clip ended after {:.0f} %{}", a_share * 100.0f, finished ? "" : ": cut short, no magicka");
		if (finished) {
			Refill("taunt finished");
		}
	}

	void DanceStarted(RE::Actor* a_clone)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		g_danceFight = player && !Enemies(player).empty();
		Later(kReactMs, [run = ++g_danceRun, clone = a_clone->GetHandle()]() {
			if (const auto target = clone.get(); target && run == g_danceRun) {
				Provoke(target.get(), kDanceTime);
			}
		});
	}

	void DanceMagicka()
	{
		if (std::exchange(g_danceFight, false)) {
			Refill("dance long enough");
		}
	}

	void DanceEnded()
	{
		++g_danceRun;
		const auto player = RE::PlayerCharacter::GetSingleton();
		std::erase_if(g_drawn, [&](const Drawn& d) { return !player || d.target != player->GetHandle(); });
	}
}
