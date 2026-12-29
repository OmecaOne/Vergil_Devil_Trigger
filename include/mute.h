#pragma once

// The doppelganger never speaks: no dialogue, no combat barks, no attack / hit / death grunts (all of those are dialogue lines).
// 1.3 gave it the silent voice type MaleUniqueDoppelganger (0x858) with SetVoiceType on its base, but that base is the player's own
// record (0x7): the player's voice changed too (Nexus bug #942203). A voice type lives on the base only, so the clone is muted per
// reference instead: every line built for a speaker that is a copy of the player (a dynamic reference of base 0x7 that isn't the
// player) gets its responses emptied (no voice file, no subtitle, no lip sync) in DialogueItem's constructor.
// It has no crosshair prompt either: TESNPC::GetActivateText (vfunc 0x4C) answers "nothing to show" for such a copy, so neither
// "Talk" nor a name appears when the player looks at it (1.3's clone showed none).

namespace Mute
{
	bool Install();  // at plugin load (one Detours prologue hook, one TESNPC vfunc)
}
