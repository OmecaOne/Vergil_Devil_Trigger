#pragma once

// The doppelganger: a copy of the player (base NPC 0x7, so player-conditioned animation sets and the RaceMenu sculpt match it).
//
// One flag decides everything: summoned or not. A tap of the all-in-one shout flips it at once (Toggle): summoned → off; not
// summoned and magicka enough → on (the cost is paid right then); else refused. Clips, sounds and the clone itself follow the flag:
// - the tap's clip is the one of the new flag (summon / summon devil / banish), as animation and visuals only;
// - Sync makes the world match the flag (spawns or banishes the clone). It runs at the clip's payload time and, as a fallback, a moment
//   after the tap, so a clip that never plays (refused exhale, stagger) doesn't leave the flag and the world apart. Sync is idempotent.
// - ends that don't come from a tap (duration over, out of magicka, the clone died or was lost, a save loaded) clear the flag first,
//   then Sync banishes.
// Human or devil is chosen by the weapon state at the tap (sheathed: human, drawn: devil). The devil clone gets the Sin Devil Trigger
// form as 1.3 did (mode ability: buffs + costume; its cost effect skips the clone, which carries vsdtdoppelMGEF). With "mimic SDT"
// on, each transformation of the player is copied (with the clone's own clip); off, the clone keeps its kind.
// Base 0x7 is the player's own record: never written to (except its combat style and name, see doppel.cpp). Everything the clone
// gets is set on its reference.
// - Gear: the clone holds what the player holds (worn gear, hand weapons / spells, the shout); each equip change of the player is
//   mirrored. In combat the AI may only choose the player's items (a gate on its candidates' CheckShouldEquip). Its combat style
//   follows the player's hands (melee, magic, ranged, hybrid, unarmed). Stats and perks are copied. It never speaks (mute.h).
// - Behavior: never starts a fight by itself, never flees, attacks whoever is in combat with the player; copies the player's moves
//   (mimic.h); sneaks with the player.
// - Ghost (sdtdoppelghost): no damage, hits don't land (no impact, blood, stagger; arrows and spells pass through). Friendly hits
//   between the clone, the player and allies are dropped.
// - Keys (input.cpp): recall (tap: back beside the player; hold: sync, the clone moves with the player's input), shift (swap places;
//   right after a hit: body double, the clone explodes), taunt (the SSS taunt: the clone dances, the player's slash dismisses it).
// - Stand guard: while the player blocks, the shown clone stands in front and takes the hits (its lost health paid with magicka).

namespace Doppel
{
	struct Settings
	{
		float cost = 5.0f;        // [Doppelganger] sdtdoppelcost: paid at the summon; per second while out when duration is 0
		float duration = 0.0f;    // sdtdoppelduration: seconds; 0 = while the player can pay
		bool  ghost = false;      // sdtdoppelghost: takes no damage and ignores hits (no impact, blood, stagger; arrows and spells pass through)
		float distance = 100.0f;  // sdtdoppeldistance: spawn distance beside the player
		bool  mimicForm = true;   // sdtdoppelmimicsdt (menu): the clone transforms / untransforms with the player; off: it keeps its kind
		bool  sparePlayer = true;  // sdtdoppelspareplayer: the clone's melee hits pass through the player (no impact, blood, recoil)
		bool  spareAllies = true;  // sdtdoppelspareallies: ... and through followers and everyone not hostile to the player
		bool  stand = true;        // sdtdoppelstand (menu): the shown clone shields the blocking player (its lost health paid with magicka)
		float shiftCost = 10.0f;   // sdtdoppelshiftcost (menu): doppel shift's magicka cost, % of max magicka
		float shiftStamina = 10.0f;  // sdtdoppelshiftstamina (menu): doppel shift's stamina cost, % of max stamina
	};

	enum class Tap
	{
		kRefused,      // not summoned and not enough magicka: no clip
		kSummon,       // flag on, human
		kSummonDevil,  // flag on, devil
		kBanish        // flag off
	};

	void Install();                               // at plugin load (main thread): the combat AI hand gate, the melee hit hook (ghost shield), stagger + knockdown guard
	void OnPluginsLoaded();                       // kPostPostLoad / kDataLoaded: Precision's callbacks (ghost shield), once
	void Configure(const Settings& a_settings);  // at data load and on INI changes (main thread)
	bool OnDataLoaded();                          // forms; false = the doppelganger is off
	void OnGameLoaded();                          // after a load / new game: dismissed (flag off), leftover clones of the save removed
	void Reset();                                 // before a load / new game

	// main thread: the flag
	[[nodiscard]] bool IsSummoned();
	[[nodiscard]] bool IsShown();  // main thread: the clone is visible (a summon shows it at the clip's sound cue)
	void               OnSave();  // before the save is written: the player's name back on base 0x7 if a clone reset it
	void               OnEffectUpdate(RE::ActiveEffect* a_effect, float a_delta);  // any thread: vsdtdoppeloutMGEF on the player pays the cost / counts the duration (stops with the world)
	void               HoldGhost(int a_ms, const char* a_why);  // the shown clone ghosted for a moment, whatever the setting (the player's SDT blast)
	void               OnTauntCancelled();  // main thread: the player dodged / blocked out of the taunt: the dance stops at once
	bool               InDance();  // any thread: the dance runs (the enemies it draws must not make the clone fight)
	bool               DanceHeld();  // any thread: and its clip has started on the clone
	bool               Dancing();  // the taunt runs or the taunt key waits for it: the taunt handles the clone's weapon (mimic.cpp leaves it alone)
	void               OnPlayerSneak(bool a_sneaking);  // main thread: the player's graph sent SneakStart / SneakStop (mimic.cpp): the clone follows at once

	// main thread, keys (input.cpp)
	void RecallPressFx();         // the recall key went down: the player's sync sparks + sound at once (the recall waits for the release)
	void RecallByKey();           // the shown clone back beside the player, where a summon shows it
	void SyncHold(bool a_on);     // recall key held (on) / let go (off): the shown clone moves with the player's input
	void ShiftByKey();            // the player and the shown clone swap places (recall key held + shift key)
	void SyncKey(bool a_down);    // the recall key went down / up: while it is down a taunt mod's taunt becomes ours
	int  TauntModKey();           // any thread: the loaded taunt mod's hotkey (key code), <= 0 = none
	void TauntByMod(const char* a_how);  // a taunt mod's hotkey or power was used: our taunt if the recall key is down
	void PlainTaunt();            // taunt key without the recall key: the combat idle only (the moveset's taunt)
	void TauntByKey();            // taunt key with it: the SSS taunt, the doppelganger dances (summons first if needed)
	void TapSyncFx(const char* a_what);  // a shout press was decided as a summon / banish tap: the player's sync sparks + sound

	// main thread: a tap of the shout; flips the flag (pays the cost) and returns the clip to play
	Tap Toggle(bool a_weaponDrawn);

	// main thread: the world follows the flag (spawn / banish); does nothing when it already matches. a_cue: called from the summon
	// clip, so a new clone stays invisible until the clip's summon sound (annotation SoundPlay.doppelsummonsfx); else it shows at once
	void Sync(const char* a_when, bool a_cue = false);

	// main thread: a new clone that waits for the summon sound cue shows now (moveset summon clips have no cue)
	void SummonCue(const char* a_why);
	void StreaksFromHand();  // the summon clip's arrival streaks, from the player's hand

	// main thread: the player's transform / untransform clip started; the clone plays its own copy and changes its look at the
	// player's stage time (a_stageMs after now)
	void PlayerFormClip(bool a_transform, int a_stageMs);
	// main thread: the clone's form clip runs; a copied move cuts it (shoutStop first)
	bool CutFormClip(RE::Actor* a_clone);
}
