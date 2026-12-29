// Magicka cost: the drain while the cost effect is active, the activation cost (ModeCost) and the out-of-magicka end. Design: cost.h.
// Port of Dante's Devil Trigger cost.cpp (one mode, player cost only).

#include "cost.h"

#include "transform.h"

#include <mutex>
#include <unordered_map>

namespace
{
	// ===== Forms and settings (set at data load) =====

	std::atomic<RE::EffectSetting*> g_costEffect{ nullptr };  // vsdtcost3MGEF
	std::atomic<float>              g_rate{ 0.0f };
	std::atomic<float>              g_delay{ 3.0f };

	// ===== State =====

	// per cost effect instance
	struct DrainState
	{
		RE::FormID    actor = 0;
		std::uint16_t uniqueID = 0;
		float         elapsed = 0.0f;
		bool          outOfMagicka = false;
		bool          logged = false;
	};

	// effect updates may run on worker threads
	std::mutex                                        g_lock;
	std::unordered_map<RE::ActiveEffect*, DrainState> g_state;

	// main thread: log and end the actor's mode
	void SendOutOfMagicka(RE::FormID a_actor)
	{
		SKSE::GetTaskInterface()->AddTask([a_actor]() {
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actor);
			if (!actor) {
				return;
			}
			logger::info("{} {:08X}: out of magicka ({:.2f} left, cost {:.2f}/s)", actor->GetName(), a_actor,
				actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kMagicka), Cost::ModeCost());
			Transform::OutOfMagicka(a_actor);
		});
	}
}

namespace Cost
{
	void Configure(RE::EffectSetting* a_costEffect, const Settings& a_settings, bool a_log)
	{
		g_costEffect = a_costEffect;
		g_rate = a_settings.rate;
		g_delay = a_settings.delay;
		if (a_log) {
			logger::info("  cost: {}/s, drain after {} s", a_settings.rate, a_settings.delay);
		}
	}

	float ModeCost() { return g_rate.load(); }

	// every frame per active script effect: after the delay, pay this frame's share or end the mode
	void OnUpdate(RE::ActiveEffect* a_effect, float a_delta)
	{
		auto* base = a_effect->GetBaseObject();
		if (!base || base != g_costEffect.load() || a_delta <= 0.0f ||
			a_effect->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) {
			return;
		}
		auto* ref = a_effect->target ? a_effect->target->GetTargetStatsObject() : nullptr;
		auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
		if (!actor || actor->IsDead()) {
			return;
		}
		const float rate = ModeCost();
		auto*       av = actor->AsActorValueOwner();
		bool        send = false;
		{
			std::scoped_lock lock(g_lock);
			auto&            state = g_state[a_effect];
			if (state.actor != actor->GetFormID() || state.uniqueID != a_effect->usUniqueID) {
				// new effect (or a reused pointer); after a load the effect's saved elapsed time counts toward the delay
				state = { actor->GetFormID(), a_effect->usUniqueID };
				state.elapsed = (std::max)(a_effect->elapsedSeconds - a_delta, 0.0f);
			}
			if (state.outOfMagicka) {
				return;
			}
			state.elapsed += a_delta;
			if (state.elapsed < g_delay.load()) {
				return;
			}
			if (!state.logged) {
				state.logged = true;
				logger::info("{} {:08X}: drain starts, {:.2f} magicka/s", actor->GetName(), actor->GetFormID(), rate);
			}
			const float pay = rate * a_delta;
			if (av->GetActorValue(RE::ActorValue::kMagicka) >= pay) {
				av->DamageActorValue(RE::ActorValue::kMagicka, pay);
			} else {
				state.outOfMagicka = true;
				send = true;
			}
		}
		if (send) {
			SendOutOfMagicka(actor->GetFormID());
		}
	}

	void Forget(RE::FormID a_actor)
	{
		std::scoped_lock lock(g_lock);
		std::erase_if(g_state, [a_actor](const auto& a_entry) { return a_entry.second.actor == a_actor; });
	}

	void Reset()
	{
		std::scoped_lock lock(g_lock);
		g_state.clear();
	}
}
