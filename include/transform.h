#pragma once

// The Sin Devil Trigger form, built like Dante's Devil Trigger (its SDT form):
// - Stage on (transform clip, at its payload time; shout.cpp): activation cost (refused: sound + notification, the clip is cut), flash VFX,
//   JCE activation sound + explosion, mode ability vsdtmodeSP (buffs, perk vsdtPerkSDT, cost effect), size x sdtscale.
//   Stage off (untransform clip): flame-out sound, flash VFX, ability removed, size undone, out-of-magicka sound below 10 %.
//   The clips' Payload Interpreter lines keep the other visuals (yamato flames, sparks, camera shake).
// - Costume: every actor with a live mode effect (vsdtmodeMGEF 0x838) gets the costume drawn over its gear (visual.cpp); an effect sink
//   rescans an actor whenever an effect is applied to or removed from it. Movement speed changes apply only at the next carry weight
//   update (engine quirk), so carry weight is nudged when the player's mode starts or ends.
// - End: mode duration over (sdtmodeduration > 0) or out of magicka (cost.cpp) → flame VFX + stage off + the untransform clip (when shout
//   0x826 is equipped; else the VFX of that clip are cast directly). Dying: stage off without the clip.
// - Dante's Devil Trigger (OmecaOneDanteSDT.esp, optional): the forms exclude each other. This stage on removes Dante's DT / SDT
//   ability and undoes his SDT size (his INI sdtscale); a Dante form starting while this one is on ends this one (stage off, no clip).
// - 1.3 saves: the costume armor 1.3 equipped (0xD63, preventRemoval) is taken off and out of the inventory, the outfit 1.3 stored in
//   FormList equippedoutfit is put back on, scale 1.0.

namespace Transform
{
	inline constexpr float kScaleMin = 0.5f;
	inline constexpr float kScaleMax = 2.0f;

	// at data load: forms and event sinks; false when something is missing (transformations stay off)
	bool OnDataLoaded();

	// after a save load / new game: 1.3 cleanup, costume of every loaded transformed actor
	void OnGameLoaded();

	// main thread: the actor's mode effect is on
	bool IsTransformed(RE::Actor* a_actor);

	// main thread: stage on; false = refused (not enough magicka), the caller cuts the clip. a_silent (the devil clone): ability and
	// size only, no flash, sound or explosion. a_scaleMs: the grow's length (-1: the costume's fade-in, 0 when silent)
	bool Activate(RE::Actor* a_actor, bool a_silent = false, bool a_blast = true, int a_scaleMs = -1);
	// the outburst (flash, activation sound, JCE blast); Activate plays it unless a_blast is false (the transform clip times it)
	void Blast(RE::Actor* a_actor);

	// main thread: stage off. a_silent (the doppelganger following the player or its kind): ability and size only, no sound or flash.
	// a_scaleMs: the shrink's length (-1: the player's default, 0 when silent)
	void Deactivate(RE::Actor* a_actor, bool a_silent = false, int a_scaleMs = -1);

	// ScriptEffect::Update (any thread): mode duration (not for the doppelganger: its form follows doppel.cpp)
	void OnEffectUpdate(RE::ActiveEffect* a_effect, float a_delta);

	// main thread: the actor ran out of magicka while transformed
	void OutOfMagicka(RE::FormID a_actor);

	// size factor while transformed (INI sdtscale, menu), applied at the next transformation
	void SetScale(float a_factor);

	// before a save loads / new game
	void Reset();
}
