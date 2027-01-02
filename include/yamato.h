#pragma once

// Optional support for Chaos Yamato (ChaosYamato.esp, also in Vael's Yamato version) and its second model set in meshes\Chaos2, which
// "Devil Sword Vergil - A Replacer of Chaos Yamato" replaces. Without that plugin everything here stays off.
// - Scabbard (sdtyamatoscabbard): equipping the Yamato adds (if missing) and equips its scabbard, unequipping it takes the scabbard away.
//   Player only; the doppelganger copies the player's gear.
// - Devil sword (sdtyamatodevil): an actor that shows the Sin Devil Trigger costume shows the Chaos2 sword and scabbard. Only the models:
//   the equipped items stay (tempering, enchantments, keywords). Sword: the model handed to the engine's weapon part loader is swapped
//   (two call hooks, after Fitting Room's WeaponHooks.cpp, GPL-3). Scabbard: staged in the worn pass (visual.cpp).
// The two versions of ChaosYamato.esp use the same form IDs for opposite models, so sword and scabbard are paired by model folder.

namespace Yamato
{
	void Install();       // at plugin load: the weapon part hooks
	void OnDataLoaded();  // the swords and scabbards, the equip event
	void OnGameLoaded();  // the devil models loaded once (a missing one turns the devil look off)
	void Reset();         // before a save loads / new game

	void Configure(bool a_scabbard, bool a_devil);

	// any thread: the devil version of a worn Yamato scabbard; nullptr = not one, or the devil look is off
	[[nodiscard]] RE::TESObjectARMO* DevilScabbard(const RE::TESForm* a_worn);

	// main thread: the actor's costume came on or off: its Yamato is attached again with the model that fits
	void Refresh(RE::Actor* a_actor);

	// co-save record: the scabbard this plugin added to the player
	inline constexpr std::uint32_t kRecord = 'SCAB';
	void                           Save(SKSE::SerializationInterface* a_intfc);
	void                           Load(SKSE::SerializationInterface* a_intfc);
	void                           Revert();
}
