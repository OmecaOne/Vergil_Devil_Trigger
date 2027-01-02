#pragma once

// Visual-only transformation, built after Fitting Room's worn-pass design (maartenharms/fitting-room, GPL-3) as in Dante's Devil Trigger:
// the costume (Vergilsindeviltrigger1 0xD63) is drawn over whatever the actor wears instead of being equipped. Nothing is equipped,
// unequipped or stored. Works for any actor (player and, later, the doppelganger).
// The costume's model is the whole demon (head, hair, arms, claws, tail) on one body armature, so it covers every slot of its armor
// record (head, hair, body, hands, forearms, feet, calves, ...), as 1.3 did by equipping it: those slots are hidden, skin included.

namespace Visual
{
	// at plugin load: hooks the worn pass (ID 24725+0x1EF) and the worn-mask call (ID 24724+0x80); false when the sites don't match
	bool Install();

	// at data load: resolves the costume armor
	void OnDataLoaded();
	// main thread, at game load: loads a model (+ its textures) once and keeps it, so its first use in play doesn't hitch. Path as in
	// the record (relative to meshes\). Returns false if it didn't load.
	bool Preload(const char* a_model, const char* a_what);
	// the costume's models (else the fade layer's first ApplyArmorAddon loads them from disk: a hitch at the first transform)
	void PreloadCostume();

	// main thread: the actor's mode changed (or may have); rebuilds its equipment 3D when the costume changes
	// a_fade (player, a live transform or untransform): the costume forms / dissolves Psijic-style as an extra layer over the actor's own
	// look first (fade shaders 0xD7F / 0xD80), then the swap; without it (loads, the doppelganger) the swap is instant
	void SetCostume(RE::Actor* a_actor, bool a_on, bool a_fade = false);

	// any thread: the actor shows the costume (not while it still forms or dissolves as a layer)
	[[nodiscard]] bool IsDressed(RE::FormID a_actor);

	// before a save loads / new game: forget every actor's state
	void Reset();

	// culls every biped part, the face and the weapon / sheath attach nodes (end of a dissolve: weapons and shadows outlived the holes)
	int HideBody(RE::Actor* a_actor);
	// main thread: the same over the whole actor with the fade-in shader 0xD7F (forms out of holes); the doppelganger's show
	float Materialize(RE::Actor* a_actor);
	// ends every fade-in / fade-out shader still on the actor (after its holes: it held the parts while fading out, so a membrane given
	// then missed them). Returns the count.
	int FinishFades(RE::Actor* a_actor);
}
