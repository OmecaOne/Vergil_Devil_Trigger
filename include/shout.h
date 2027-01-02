#pragma once

// The all-in-one shout (0x826): tap = summon (weapon sheathed: human, drawn: devil) / banish the doppelganger, hold = transform /
// untransform. The DLL reads the shout button itself (the engine never gets it), asks OAR for the clip with a request marker and
// sends the shout graph events; the OAR section's clip marker tells it when the clip plays. Port of Dante's Devil Trigger 2.0.1.
namespace Shout
{
	bool Install();       // plugin load: ShoutHandler::CanProcess + ScriptEffect Start/Finish/Update hooks
	bool OnDataLoaded();  // forms; false = forms missing, everything stays off
	void OnGameLoaded();  // after a load / new game: the player has the shout and its words
	void Reset();         // before a load / new game

	void SetHoldSeconds(float a_seconds);  // INI sdtholdtime / menu: a press held this long is a hold

	// main thread: the form ended by itself (duration, magicka): play the untransform clip as animation only, as a hold would.
	// false = not possible (shout not equipped, another clip playing)
	bool PlayUntransformClip();
	// main thread: an animation payload of the player ($SDTmodeON / $SDTmodeOFF, $SDTdoppel1ON / $SDTdoppel2ON / $SDTdoppelOFF). Outside our
	// own shout clips (a moveset's attack) it does what the shout would do; nothing if the state is already that one
	enum class Payload
	{
		kTransform,
		kUntransform,
		kSummon,
		kSummonDevil,
		kBanish
	};
	void MovesetPayload(Payload a_payload);
	// main thread: the doppelganger's own transform / untransform clip (OAR "Doppelganger - …": the clip without effects): request
	// marker on the clone, then shoutStart + the exhale; the marker is taken again when the clip is over
	void PlayOnClone(RE::Actor* a_clone, bool a_transform);
}
