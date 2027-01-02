#pragma once

// The plain taunt's effects (taunt key without the recall key), as in DMC: it draws the enemies, enrages some, and refills the Devil
// Trigger gauge (magicka), which leaves you open meanwhile.
// - Only for our own taunt key (other taunt mods bring their own effects) and only with enemies around that fight you or your allies.
// - 0.7 s into the clip every enemy in range reacts, once per taunt:
//   much weaker than you (60 % of your level, or up to level 5): a chance to lose its nerve (fear, 10 s). One roll per enemy and minute.
//   else: it targets you for 6 s (held against its own target choice), with a chance to be enraged for 10 s.
// - With the recall key your doppelganger dances and is the taunt's target: the same reactions, but the enemies go for it until the dance
//   ends, the frightened ones as soon as their fear is over.
// - Magicka comes at the clip's end, so only for a taunt that wasn't cut (moved, hit, dodged, blocked). The dance gives it 8 s in, about
//   the length of a taunt; your health comes with the slash that dispels the doppelganger.
// - Enraged = the enemy's combat controller uses an aggressive copy of its own combat style: more attacks, hardly any blocking, circling or
//   falling back. The copy is plain memory with the original's form ID, never a registered form, so nothing of it can end up in a save.

namespace Taunt
{
	struct Settings
	{
		float magicka = 20.0f;  // [Doppelganger] sdttauntmagicka: % of max magicka for a finished taunt, 0 = off
		bool  draw = true;      // sdttauntdraw
		float enrage = 40.0f;   // sdttauntenrage: chance per enemy, %
		float fear = 25.0f;     // sdttauntfear: chance per weak enemy, %
	};

	void Configure(const Settings& a_settings);  // main thread
	void OnDataLoaded();
	void Reset();   // before a load / new game
	void OnSave();  // before the save is written: enraged enemies back to their own style

	// main thread
	void Expect();                     // our key sent the combat idle: the next combat idle clip is ours
	void ClipStarted();                // a combat idle clip of the player started (mimic.cpp)
	void ClipEnded(float a_share);     // it ended after this share of its length
	void DanceStarted(RE::Actor* a_clone);
	void DanceMagicka();               // it lasted long enough for the magicka
	void DanceEnded();                 // over, cut short or the doppelganger is gone
}
