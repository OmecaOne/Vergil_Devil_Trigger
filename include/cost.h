#pragma once

// Magicka cost of the transformation (as Dante's Devil Trigger, its SDT form):
// - Drain: while an actor's cost effect (vsdtcost3MGEF in the mode ability; script archetype, no script) is active, its magicka drains
//   continuously at the cost per second, after a short delay (the activation cost is paid at the start). The effect's own conditions
//   decide whether the mode drains at all (mode duration 0, not the doppelganger). Driven by the ScriptEffect::Update hook (shout.cpp),
//   which the engine calls every frame for every active script effect.
// - Out of magicka: when the actor can't pay the next frame's share, Transform::OutOfMagicka ends its mode.
// - Activation cost: Transform::Activate (ModeCost).

namespace Cost
{
	struct Settings
	{
		float rate = 0.0f;   // magicka per second (and on activation)
		float delay = 3.0f;  // seconds after the transformation before the drain begins
	};

	// at data load and on menu changes (main thread)
	void Configure(RE::EffectSetting* a_costEffect, const Settings& a_settings, bool a_log = true);

	// magicka per second, also the activation cost
	float ModeCost();

	// ScriptEffect::Update (any thread): drains magicka when the effect is the cost effect
	void OnUpdate(RE::ActiveEffect* a_effect, float a_delta);

	// main thread: the actor has no mode any more (drop its drain state)
	void Forget(RE::FormID a_actor);

	// before a save loads / new game
	void Reset();
}
