#pragma once

// Attack mimic (DMC5 doppelganger): the doppelganger copies the player's moves; while the player does nothing it
// fights with its own combat AI.
// - Moves: every graph event the player's graph accepts whose name is a move (attack*, bash*, block*, dodge events of TK Dodge / DMCO,
//   MCO_* / BFCO* events) is sent to the clone after the mimic delay, in order (one queue, one worker thread, sent on the main thread).
//   Before an attack the clone turns to the player's TDM lock-on target, else its own combat target.
// - Its own AI: while the player made a move within the idle time, the clone's own move starts (the combat AI's attacks, blocks,
//   dodges) are refused in its NotifyAnimationGraph (doppel.cpp calls AllowCloneEvent); stops pass. After that it fights alone.
//   Held block: from the player's blockStart until the player stops blocking, the AI stays held whatever the idle time, the clone's
//   own blockStop is refused, and Tick sends blockStart again if the clone left its block.
// - Dodges are copied only while the recall key is held (the clone moves with the player); otherwise they neither reach the clone nor
//   hold its AI. With the ghost setting its own dodges are always refused. DMCO's one "Dodge" event takes its direction from graph variables (Dodge_Angle, Dodge_Direction, MCO_nextdodge); the
//   player's values and heading are copied onto the clone before the send.
// - Jumps: Jump*Start events are copied; when the clone's graph accepts one, its controller gets the jump (wantState kJumping +
//   the player's jumpHeight), so jump attacks (BFCO) find the clone in jump state.
// - Casts: not graph events. The player's left/right hand casters are polled every frame (main thread); a cast held (charging,
//   ready, concentration casting) starts ActionLeft/Right/DualAttack on the clone, letting go sends the matching Release (a
//   fire-and-forget release waits until the clone's own charge is ready). These are the engine's actions for player and NPCs, so the
//   clone casts through its own caster: MSCO (Magic Casting Behavior Overhaul) animates it wherever MSCO animates NPCs, vanilla
//   otherwise. Before a start the clone faces the target (as attacks) and its caster aims at it; out of combat Tick draws / sheathes
//   the clone with the player. The clone's own cast starts (MLh_/MRh_/DualMagic_Spell*Start, MSCO_start_*) are refused like its moves.
//   MSCO's lock variable of a refused MSCO start is reset (else MSCO.esp's idle condition refuses every later cast of that hand).
//   If the engine still refuses the action, the cast is copied by hand: the vanilla cast-start event for the spell's casting type and
//   delivery goes into the clone's graph (animation), the spell is cast from the clone's caster at the player's release
//   (fire-and-forget) or every 0.25 s while the player holds (concentration), and the release event ends the animation.
// - OAR picks: each clip the player's graph activates is recorded with OAR's pick. OAR applies its pick as one write,
//   animationBindingIndex = replacement index (replacements and variants are appended to the project's animation names), so the index
//   after OAR's Activate hook is the pick. When the clone activates the same original clip (same project) the recorded index is set
//   before OAR's hook runs; OAR keys its replacements by original index only, finds none and leaves the clip alone (no condition
//   evaluation, no variant roll, no interruptible / loop / echo swap). Deactivate writes the true original index back (generators are
//   reused). Only single-play clips (attacks, dodges; not idles or ready stances) and only replaced ones are forced.
// - Taunt cancel (player, no clone needed): a dodge or block start during any combat idle clip ends the clip and then plays; the graph
//   alone drops both until the clip is over.
// Hooks (kPostLoad, so they wrap OAR's): hkbClipGenerator vtable Activate 0x4 / Deactivate 0x7, PlayerCharacter vtable 3
// (IAnimationGraphManagerHolder) slot 1 NotifyAnimationGraph.
// Threads: clip hooks run on animation threads, graph events on any thread; the clone is a handle there, looked up on the main thread.

namespace Mimic
{
	void Install();                     // kPostLoad
	void SetClone(RE::Actor* a_clone);  // main thread: the clone (nullptr: none); a change drops the queues
	void SetReplay(bool a_on);          // [Doppelganger] sdtdoppelmimic; off: nothing is copied, the clone fights alone
	void SetTiming(float a_delay, float a_idle);  // seconds: copy delay; how long after the player's last move the clone's AI stays off
	void Reset();                       // before a load / new game
	// when moves are copied ([Doppelganger] sdtdoppelmimictrigger): always (recall key held = movement too), only while the recall key is
	// held (movement + moves), or always except while it is held (then the clone is on its own)
	enum class Trigger
	{
		kAlways = 0,
		kHoldToMimic = 1,
		kHoldToPause = 2
	};
	void    SetTrigger(int a_mode);
	Trigger GetTrigger();
	RE::NiPointer<RE::Actor> LockOnTarget();  // main thread: TDM's lock-on target (live), else none
	void SetSyncHeld(bool a_on);        // the recall key held (doppel.cpp SyncHold): the clone's own moves refused for as long as it is held
	void Tick();                        // main thread, doppel tick (250 ms): held block renewed; out of combat the clone draws / sheathes with the player

	// doppel.cpp, the clone's NotifyAnimationGraph (any thread): false = refuse this event of its own (the player is acting, or its own
	// dodge while it is a ghost)
	[[nodiscard]] bool AllowCloneEvent(RE::Actor* a_clone, const RE::BSFixedString& a_event, bool a_ghost);

	bool PerformAction(RE::Actor* a_actor, RE::DefaultObjectID a_action);  // main thread: TESActionData + PerformAction
}
