// The all-in-one shout: tap / hold input, request markers, shout graph events, clip markers. Design: shout.h.
// Port of Dante's Devil Trigger 2.0.1 (transform.cpp, sections "Tap / hold shout" to "Hooks").

#include "shout.h"

#include "cost.h"
#include "doppel.h"
#include "transform.h"
#include "util.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <set>

namespace
{
	using namespace Util;
	using Clock = std::chrono::steady_clock;

	// ===== Forms =====

	// the five transitions, in the order of the ESP markers and the OAR sections
	enum Clip : int
	{
		kTransform,
		kUntransform,
		kSummon,
		kSummonDevil,
		kBanish,
		kClipCount
	};
	constexpr const char* kClipName[kClipCount] = { "transform", "untransform", "summon", "summon devil", "banish" };
	// where the clip's old payload ran the 1.3 trigger spell (PI INI: $SDTmodeON at ![0.4]); summons show at their clip's sound cue;
	// banish: flames + dissolve as the hand starts back from the outstretched arm (0.455 s; doppel.cpp kClipFadeAfterMs 0)
	// transform: the cross-fade starts at 0.2 s (0.47 s long), the blast hits as the arms turn from in to out (0.667 s, kBlastMs)
	constexpr int kPayloadMs[kClipCount] = { 200, 0, 0, 0, 455 };
	constexpr int kBlastMs = 667;

	struct Forms
	{
		RE::TESShout*       shout = nullptr;         // vsdtshoutall 0x826
		RE::TESWordOfPower* words[3]{};              // vsdtword1..3
		RE::EffectSetting*  request[kClipCount]{};   // vsdtreq*MGEF: the clip the player's press asks for (OAR)
		RE::SpellItem*      requestSpell[kClipCount]{};
		RE::EffectSetting*  clip[kClipCount]{};      // vsdtclip*MGEF: cast / dispelled by the OAR section while its clip plays
		RE::BGSArtObject*   readyArt = nullptr;      // JCE JCEuiReady_arto 0x8F1 (via zjc_rect_uiReady_FX 0x8F2): the glowing ring at the chest
		RE::TESForm*        readySound = nullptr;    // JCE JCE_UIready 0x8EC (JCEuiReady.wav)
	} g;

	// ===== Ready ring =====
	// DMC5: a ring flashes around Vergil when the SDT gauge is full. Here the JCE cooldown-ready ring + sound play when a
	// held shout key is decided as a transform (not on taps: an art object can't be cut short reliably, `finished` didn't stop it).

	RE::BSSoundHandle g_readyHandle;

	void StartReady(RE::Actor* a_player, float a_seconds)
	{
		if (!g.readyArt || Transform::IsTransformed(a_player)) {
			return;
		}
		a_player->ApplyArtObject(g.readyArt, a_seconds);  // return value unusable on 1.7.104
		RE::BSISoundDescriptor* descriptor = nullptr;
		if (auto* sound = g.readySound ? g.readySound->As<RE::TESSound>() : nullptr) {
			descriptor = sound->descriptor;
		}
		if (auto* audio = RE::BSAudioManager::GetSingleton(); audio && descriptor) {
			if (g_readyHandle.IsValid()) {
				g_readyHandle.Stop();
			}
			audio->GetSoundHandle(g_readyHandle, descriptor);
			if (g_readyHandle.IsValid()) {
				g_readyHandle.SetPosition(a_player->GetPosition());
				if (auto* node = a_player->Get3D()) {
					g_readyHandle.SetObjectToFollow(node);
				}
				g_readyHandle.Play();
			}
		}
	}

	bool g_ready = false;  // all forms found; every hook does nothing until then

	bool ShoutEquipped(RE::Actor* a_actor) { return a_actor->GetActorRuntimeData().selectedPower == g.shout; }

	// ===== State =====
	// Transformed = the mode effect is on (transform.cpp). Summoned = the doppelganger's flag (doppel.cpp).

	std::string StateName()
	{
		const bool transformed = Transform::IsTransformed(RE::PlayerCharacter::GetSingleton());
		return std::string(transformed ? "transformed" : "base") + (Doppel::IsSummoned() ? ", summoned" : "");
	}

	// hold: untransform if transformed, else transform. Tap: the doppelganger's flag flips right here (Doppel::Toggle) and the clip
	// shows the new flag (banish / summon, weapon drawn: devil); -1 = refused (not enough magicka), no clip
	int TransitionFor(bool a_hold, bool a_weaponDrawn)
	{
		if (a_hold) {
			return Transform::IsTransformed(RE::PlayerCharacter::GetSingleton()) ? kUntransform : kTransform;
		}
		switch (Doppel::Toggle(a_weaponDrawn)) {
		case Doppel::Tap::kSummon:
			return kSummon;
		case Doppel::Tap::kSummonDevil:
			return kSummonDevil;
		case Doppel::Tap::kBanish:
			return kBanish;
		default:
			return -1;
		}
	}

	// a tap whose clip was dropped for a newer press: the world follows the flag anyway
	constexpr int kSyncFallbackMs = 1500;

	// the clip's stage; a refused transformation (magicka) cuts the clip
	void RunPayload(RE::Actor* a_actor, int a_clip)
	{
		switch (a_clip) {
		case kTransform:
		case kUntransform:
			if (Transform::IsTransformed(a_actor) == (a_clip == kTransform)) {
				logger::info("stage: already {}; nothing to do", a_clip == kTransform ? "transformed" : "untransformed");
				return;
			}
			if (a_clip == kUntransform) {
				Transform::Deactivate(a_actor);
			} else if (!Transform::Activate(a_actor, false, false)) {
				a_actor->NotifyAnimationGraph("shoutStop");
			} else {
				Later(kBlastMs - kPayloadMs[kTransform], []() { Transform::Blast(RE::PlayerCharacter::GetSingleton()); });
			}
			break;
		default:
			// the flag was set at the tap; the clip's moment only makes the world follow it (whatever the flag is by now)
			Doppel::Sync("clip", true);  // the clone shows at the clip's summon sound cue
			break;
		}
	}

	// ===== Tap / hold =====
	//
	// Every press of the shout key with shout 0x826 equipped is decided as a tap (released before kHoldSeconds) or a hold (threshold
	// reached); the transition comes from the state at that moment (TransitionFor). The DLL casts that clip's request marker, then
	// sends the exhale; OAR plays the section of that request. A press while a clip plays after its stage ran cuts the clip; a press
	// before its stage is ignored, and so is a tap while a summon without its clip hasn't shown the doppelganger yet.
	// Input: ShoutHandler::CanProcess hook (input thread); requests and clips: main thread.

	std::atomic<float> g_holdSeconds{ 0.4f };  // INI sdtholdtime (menu changes apply at once)

	std::atomic<bool>          g_keyDown{ false };
	std::atomic<std::uint32_t> g_press{ 0 };                // bumped on every press that isn't ignored
	std::atomic<std::uint32_t> g_pressFired{ UINT32_MAX };  // the press that already started a clip
	std::atomic<bool>          g_playerClip{ false };       // the player's clip plays (marker on)
	std::atomic<bool>          g_playerClipFired{ false };  // its stage has run
	std::atomic<bool>          g_deadPress{ false };        // pressed before the stage of a running clip: ignored
	bool                       g_marked = false;            // input thread: the current press is decided

	int           g_reqClip = -1;  // main thread: the clip the current press asks for, -1 none
	std::uint32_t g_reqPress = 0;
	Clock::time_point g_reqAt{};  // when that clip was asked for
	int           g_retries = 0;
	constexpr int kMaxRetries = 3;
	constexpr int kRetryMs = 120;
	constexpr int kExhaleMs = 30;  // shoutStart to exhale: in the same frame the graph refuses the exhale

	// No clip marker by then (30 ms + the retries of a refused exhale = 480 ms at most, plus some frames): the press's stage runs without the clip.
	// Happens when OAR is older than 3.1.0 (2.x has no functions, so no marker; 3.0.x misreads IsEquippedShout), another mod's shout clip
	// wins, or the graph refuses the exhale.
	constexpr int kClipWaitMs = 600;
	std::uint32_t g_fallbackPress = 0;  // main thread: the last press whose stage ran without its clip

	// The graph can accept the exhale and still not play our clip (seen with the first shout after the game's start). The marker normally
	// comes within ~20 ms: none by kNoClipRetryMs = the exhale is sent once more. While no marker has ever come, only for the first
	// press: the clip may well play there, just without a marker, and a resend would restart it every time.
	constexpr int kNoClipRetryMs = 200;
	bool          g_markerSeen = false;   // main thread: a clip marker came since the game started
	bool          g_blindRetry = false;  // main thread: resent once without ever having seen a marker
	constexpr auto kSummonPending = std::chrono::seconds(3);

	void SendExhale(std::uint32_t a_press);
	void RetryExhale(std::uint32_t a_press, const char* a_why);

	// exactly the current request marker on the player (none for -1)
	void ApplyRequest(RE::Actor* a_player)
	{
		for (auto* effect : g.request) {
			DispelAll(a_player, effect);
		}
		if (g_reqClip >= 0) {
			Cast(a_player, g.requestSpell[g_reqClip]);
		}
	}

	// main thread: kClipWaitMs after a decided press
	void ClipFallback(std::uint32_t a_press, int a_clip)
	{
		const auto fired = g_pressFired.load();
		auto*      player = RE::PlayerCharacter::GetSingleton();
		if (!player || player->IsDead() || (fired != UINT32_MAX && fired >= a_press)) {
			return;  // its clip started, or a newer press's clip did
		}
		g_fallbackPress = a_press;
		logger::warn("shout: no {} clip within {} ms: done without it (Open Animation Replacer older than 3.1.0, or another mod's shout animation?)",
			kClipName[a_clip], kClipWaitMs);
		if (a_clip == kTransform || a_clip == kUntransform) {
			RunPayload(player, a_clip);
		} else {
			Doppel::Sync("no clip");
		}
	}

	// main thread: a summon was asked for, its clip hasn't started and the doppelganger isn't visible yet: a tap then
	// is an impatient second try, not a banish
	bool SummonPending()
	{
		return (g_reqClip == kSummon || g_reqClip == kSummonDevil) && g_pressFired.load() != g_reqPress && Doppel::IsSummoned() &&
			!Doppel::IsShown() && Clock::now() - g_reqAt < kSummonPending;
	}

	// the press is decided: request marker, then (a frame later, so the marker is on) the exhale into the graph
	void DecidePress(std::uint32_t a_press, bool a_hold)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || a_press != g_press.load() || !ShoutEquipped(player)) {
			return;
		}
		if (!a_hold && SummonPending()) {
			logger::info("shout: tap ignored, the doppelganger is still on its way");
			if (g_fallbackPress == g_reqPress) {
				g_fallbackPress = a_press;
			}
			g_reqPress = a_press;  // the summon's clip may still start: it belongs to this press now
			return;
		}
		const bool drawn = player->AsActorState()->IsWeaponDrawn();  // ActorState is a non-first base: AsActorState(), not an upcast
		const int  clip = TransitionFor(a_hold, drawn);
		g_reqPress = a_press;
		g_retries = 0;
		if (clip < 0) {  // refused: no clip; leave the inhale
			g_reqClip = -1;
			ApplyRequest(player);
			const bool stop = player->NotifyAnimationGraph("shoutStop");
			logger::info("shout: tap refused ({}); shoutStop {}", StateName(), stop ? "accepted" : "refused");
			return;
		}
		g_reqClip = clip;
		g_reqAt = Clock::now();
		ApplyRequest(player);
		if (!a_hold && (clip == kSummon || clip == kSummonDevil || clip == kBanish)) {
			Doppel::TapSyncFx(kClipName[clip]);  // the sync sparks as soon as the tap is decided
		}
		if (a_hold && clip == kTransform) {
			StartReady(player, 1.2f);  // the ready ring at the hold's decision
		}
		// the shout state starts only now (not at the press: the vanilla inhale would play for the whole hold, then turn into our clip)
		const bool start = player->NotifyAnimationGraph("shoutStart");
		logger::info("shout: {} ({}, weapon {}) -> {} clip; shoutStart {}", a_hold ? "hold" : "tap", StateName(), drawn ? "drawn" : "sheathed",
			kClipName[g_reqClip], start ? "accepted" : "refused");
		Later(kExhaleMs, [a_press]() { SendExhale(a_press); });
		Later(kClipWaitMs, [a_press, clip]() { ClipFallback(a_press, clip); });
		if (!a_hold) {
			Later(kSyncFallbackMs, []() { Doppel::Sync("fallback after the tap"); });
		}
	}

	// main thread: the engine's own events for a released shout; refused = the graph still sits in an exhale: RetryExhale
	void SendExhale(std::uint32_t a_press)
	{
		auto* p = RE::PlayerCharacter::GetSingleton();
		if (!p || a_press != g_press.load() || g_reqPress != a_press || g_reqClip < 0) {
			return;
		}
		if (g_pressFired.load() == a_press) {
			return;  // the press's clip already started (a refused exhale can still end in the clip): a resend would cut it
		}
		const bool  start = p->NotifyAnimationGraph("shoutStart");
		const char* exhale = p->AsActorState()->IsWeaponDrawn() ? "CombatReady_BreathExhaleShort" : "MT_BreathExhaleShort";
		const bool  ok = p->NotifyAnimationGraph(exhale);
		const bool  asked = g.request[g_reqClip] && p->AsMagicTarget()->HasMagicEffect(g.request[g_reqClip]);  // OAR's condition
		logger::info("shout: shoutStart {}, {} {} (request marker {})", start ? "accepted" : "refused", exhale, ok ? "accepted" : "refused",
			asked ? "on" : "off");
		if (!ok) {
			RetryExhale(a_press, "exhale refused");
		} else if (g_retries == 0 && (g_markerSeen || !g_blindRetry)) {
			Later(kNoClipRetryMs, [a_press]() {
				if (g_retries == 0 && g_fallbackPress != a_press && g_pressFired.load() != a_press) {
					g_blindRetry = g_blindRetry || !g_markerSeen;
					RetryExhale(a_press, "exhale accepted, but no clip");
				}
			});
		}
	}

	// main thread: leave the shout state (shoutStop), enter it again (shoutStart), then the exhale, like a new press (sections have
	// replaceOnEcho)
	void RetryExhale(std::uint32_t a_press, const char* a_why)
	{
		auto* p = RE::PlayerCharacter::GetSingleton();
		if (!p || a_press != g_press.load() || g_pressFired.load() == a_press) {
			return;
		}
		if (++g_retries > kMaxRetries) {
			const bool left = p->NotifyAnimationGraph("shoutStop");  // not left standing in the inhale
			logger::warn("shout: {}; gave up after {} retries, shoutStop {}", a_why, kMaxRetries, left ? "accepted" : "refused");
			return;
		}
		const bool stop = p->NotifyAnimationGraph("shoutStop");
		logger::info("shout: {}; shoutStop {}, retry {} in {} ms", a_why, stop ? "accepted" : "refused", g_retries, kRetryMs);
		Later(kRetryMs, [a_press]() {
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || a_press != g_press.load() || g_reqPress != a_press || g_reqClip < 0 || g_pressFired.load() == a_press) {
				return;
			}
			player->NotifyAnimationGraph("shoutStart");
			Later(kExhaleMs, [a_press]() { SendExhale(a_press); });
		});
	}

	// main thread: a new press cuts a running clip; otherwise nothing plays until the press is decided (DecidePress sends shoutStart)
	void PressDown(std::uint32_t a_press, bool a_cut)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || a_press != g_press.load()) {
			return;
		}
		if (a_cut) {
			const bool ok = player->NotifyAnimationGraph("shoutStop");
			logger::info("shout: press during the clip after its stage: clip cut (shoutStop {})", ok ? "accepted" : "refused");
			return;
		}
		logger::info("shout: pressed ({}); no inhale until the press is decided", StateName());
	}

	// input thread, shout button with shout 0x826 equipped (the engine never sees these events)
	void OnShoutButton(RE::ButtonEvent* a_button)
	{
		const float held = a_button->HeldDuration();
		if (a_button->IsDown()) {
			g_keyDown = true;
			g_marked = false;
			if (g_playerClip && !g_playerClipFired) {
				g_deadPress = true;
				logger::info("shout: pressed during a clip before its stage; ignored");
				return;
			}
			g_deadPress = false;
			const auto press = ++g_press;
			const bool cut = g_playerClip.load();
			SKSE::GetTaskInterface()->AddTask([press, cut]() { PressDown(press, cut); });
			return;
		}
		if (g_deadPress) {
			if (a_button->IsUp()) {
				g_keyDown = false;
				g_deadPress = false;
				logger::info("shout: released after {:.2f} s (ignored press)", held);
			}
			return;
		}
		const auto press = g_press.load();
		if (a_button->IsHeld() && !g_marked && held >= g_holdSeconds.load()) {
			g_marked = true;
			logger::info("shout: held {:.2f} s", held);
			SKSE::GetTaskInterface()->AddTask([press]() { DecidePress(press, true); });
		} else if (a_button->IsUp()) {
			g_keyDown = false;
			logger::info("shout: released after {:.2f} s", held);
			if (!g_marked) {
				g_marked = true;
				SKSE::GetTaskInterface()->AddTask([press]() { DecidePress(press, false); });
			}
		}
	}

	// ===== Clips =====
	//
	// The OAR section casts its clip marker when the clip starts and dispels it when it ends. The stage runs at the clip time where
	// 1.3's payload was, or at once when the clip ends earlier (stagger, dodge), so an interrupted clip still does its job.

	struct ClipState
	{
		int           clip = -1;
		std::uint32_t token = 0;
		bool          fired = false;
		std::uint32_t press = 0;
	};
	ClipState     g_clip;       // main thread, the player's current clip
	std::uint32_t g_clipToken = 0;

	// human and devil summon share one OAR section (same clip; the voice line's SNDR condition picks by request marker), whose clip
	// marker is the human one: a summon clip counts as the devil one while the devil summon is asked for or playing
	int SameClip(int a_clip, int a_wanted)
	{
		return a_clip == kSummon && a_wanted == kSummonDevil ? kSummonDevil : a_clip;
	}

	void FireClip(std::uint32_t a_token, const char* a_when)
	{
		if (g_clip.clip < 0 || g_clip.token != a_token || g_clip.fired) {
			return;
		}
		g_clip.fired = true;
		g_playerClipFired = true;  // from now on a new press cuts the clip
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (g_clip.press != 0 && g_clip.press == g_fallbackPress) {
			logger::info("shout: {} clip came late; its stage already ran", kClipName[g_clip.clip]);
			return;
		}
		logger::info("shout: {} clip {}", kClipName[g_clip.clip], a_when);
		RunPayload(player, g_clip.clip);
	}

	// main thread: the player's clip marker came on (a_fromSave: restored by a save load)
	void ClipStarted(int a_clip, bool a_fromSave)
	{
		a_clip = SameClip(a_clip, a_fromSave ? kSummon : g_reqClip);
		if (!a_fromSave) {
			// only the clip the current press asked for counts (a cut clip that restarts or a section switch doesn't)
			if (a_clip != g_reqClip || g_reqPress != g_press.load()) {
				logger::info("shout: {} clip doesn't match the request ({}); ignored", kClipName[a_clip],
					g_reqClip >= 0 ? kClipName[g_reqClip] : "none");
				if (g_reqClip >= 0 && g_reqPress == g_press.load()) {
					RetryExhale(g_reqPress, "wrong clip");  // a wrong clip would hold the shout state for its whole length
				}
				return;
			}
			if (g_pressFired.load() == g_reqPress) {
				logger::info("shout: {} clip is a second shout of the same press; ignored", kClipName[a_clip]);
				return;
			}
			g_markerSeen = true;
			g_pressFired = g_reqPress;
		} else {
			logger::info("shout: {} clip marker came from the save; stage runs at the payload time", kClipName[a_clip]);
		}
		const auto token = ++g_clipToken;
		g_clip = { a_clip, token, false, a_fromSave ? 0 : g_reqPress };
		g_playerClipFired = false;
		g_playerClip = true;
		logger::info("shout: {} clip started", kClipName[a_clip]);
		if (!a_fromSave && (a_clip == kTransform || a_clip == kUntransform)) {
			Doppel::PlayerFormClip(a_clip == kTransform, kPayloadMs[a_clip]);
		}
		if (kPayloadMs[a_clip] <= 0) {
			FireClip(token, "at the payload time");
		} else {
			Later(kPayloadMs[a_clip], [token]() { FireClip(token, "at the payload time"); });
		}
	}

	// main thread: the clip marker went off (clip over or interrupted)
	void ClipEnded(int a_clip)
	{
		a_clip = SameClip(a_clip, g_clip.clip);
		if (g_clip.clip != a_clip) {
			return;
		}
		FireClip(g_clip.token, "ended early");
		logger::info("shout: {} clip ended", kClipName[a_clip]);
		const bool own = g_clip.press != 0 && g_clip.press == g_reqPress;  // a newer press's request (it cut this clip) stays
		g_clip = {};
		g_playerClip = false;
		g_playerClipFired = false;
		if (own) {
			g_reqClip = -1;
			ApplyRequest(RE::PlayerCharacter::GetSingleton());
		}
	}

	// ===== Moveset payloads =====
	//
	// Movesets made for 1.x (YongRiMing's Yamato) play copies of our clips as attacks, with the payloads that cast 1.3's trigger spells.
	// Our own shout clips carry the same payloads (for the visuals in the Payload Interpreter INI), so they don't count while one is
	// asked for or playing.
	constexpr int  kSummonCueMs = 990;   // the summon clip's sound cue; the movesets' copies don't have it
	constexpr int  kStreaksMs = 875;     // the summon clip's PIE.$SDTdoppelStreaks; not in the copies either
	constexpr auto kRequestWindow = std::chrono::seconds(3);

	bool OwnClip()
	{
		return g_playerClip.load() || (g_reqClip >= 0 && Clock::now() - g_reqAt < kRequestWindow);
	}

	// markers seen by Start (or, restored from a save, by their first Update)
	std::mutex                                            g_markerLock;
	std::set<std::pair<RE::ActiveEffect*, std::uint16_t>> g_markers;

	int ClipOf(RE::ActiveEffect* a_effect)
	{
		auto* base = a_effect->GetBaseObject();
		for (int i = 0; i < kClipCount; ++i) {
			if (base && base == g.clip[i]) {
				return i;
			}
		}
		return -1;
	}

	// any thread: the player's clip marker effect started / finished
	void ClipMarker(RE::ActiveEffect* a_effect, bool a_start)
	{
		const int clip = ClipOf(a_effect);
		auto*     actor = clip >= 0 ? TargetActor(a_effect) : nullptr;
		if (!actor || !actor->IsPlayerRef()) {
			return;
		}
		{
			std::scoped_lock lock(g_markerLock);
			if (a_start) {
				g_markers.insert({ a_effect, a_effect->usUniqueID });
			} else {
				g_markers.erase({ a_effect, a_effect->usUniqueID });
			}
		}
		SKSE::GetTaskInterface()->AddTask([clip, a_start]() { a_start ? ClipStarted(clip, false) : ClipEnded(clip); });
	}

	void ClipMarkerUpdate(RE::ActiveEffect* a_effect)
	{
		const int clip = ClipOf(a_effect);
		if (clip < 0 || a_effect->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) {
			return;
		}
		auto* actor = TargetActor(a_effect);
		if (!actor || !actor->IsPlayerRef()) {
			return;
		}
		{
			std::scoped_lock lock(g_markerLock);
			if (!g_markers.insert({ a_effect, a_effect->usUniqueID }).second) {
				return;
			}
		}
		SKSE::GetTaskInterface()->AddTask([clip]() { ClipStarted(clip, true); });
	}

	// ===== Hooks =====

	// ScriptEffect vtable: our marker effects are script archetype without a script, so these calls are their only "script"
	struct ScriptEffectStart
	{
		static void thunk(RE::ActiveEffect* a_this)
		{
			func(a_this);
			if (g_ready) {
				ClipMarker(a_this, true);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ScriptEffectFinish
	{
		static void thunk(RE::ActiveEffect* a_this)
		{
			if (g_ready) {
				ClipMarker(a_this, false);
			}
			func(a_this);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ScriptEffectUpdate
	{
		static void thunk(RE::ActiveEffect* a_this, float a_delta)
		{
			func(a_this, a_delta);
			Cost::OnUpdate(a_this, a_delta);
			Doppel::OnEffectUpdate(a_this, a_delta);
			Transform::OnEffectUpdate(a_this, a_delta);
			if (g_ready) {
				ClipMarkerUpdate(a_this);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// ShoutHandler::CanProcess (slot 1): the player's button events for shout 0x826 go to OnShoutButton only
	struct ShoutHandlerCanProcess
	{
		static bool thunk(RE::ShoutHandler* a_this, RE::InputEvent* a_event)
		{
			if (auto* button = a_event ? a_event->AsButtonEvent() : nullptr;
				g_ready && button && button->QUserEvent() == RE::UserEvents::GetSingleton()->shout) {
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (player && ShoutEquipped(player)) {
					OnShoutButton(button);
					return false;
				}
			}
			return func(a_this, a_event);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace Shout
{
	bool Install()
	{
		// ScriptEffect vtable: 0x14 = Start, 0x15 = Finish, 0x4 = Update (same slots on SE and AE; Dante's Devil Trigger)
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_ScriptEffect[0] };
		ScriptEffectStart::func = vtbl.write_vfunc(0x14, ScriptEffectStart::thunk);
		ScriptEffectFinish::func = vtbl.write_vfunc(0x15, ScriptEffectFinish::thunk);
		ScriptEffectUpdate::func = vtbl.write_vfunc(0x4, ScriptEffectUpdate::thunk);
		REL::Relocation<std::uintptr_t> shoutVtbl{ RE::VTABLE_ShoutHandler[0] };
		ShoutHandlerCanProcess::func = shoutVtbl.write_vfunc(0x1, ShoutHandlerCanProcess::thunk);
		logger::info("shout: hooked ScriptEffect::Start/Finish/Update and ShoutHandler::CanProcess");
		return true;
	}

	bool OnDataLoaded()
	{
		bool ok = true;
		g.shout = Lookup<RE::TESShout>(0x826, kPlugin, ok);
		for (int i = 0; i < 3; ++i) {
			g.words[i] = Lookup<RE::TESWordOfPower>(0x827 + i, kPlugin, ok);
		}
		for (int i = 0; i < kClipCount; ++i) {  // request MGEF 0xD64 + 2i / SPEL + 1, clip MGEF 0xD6E + 2i
			g.request[i] = Lookup<RE::EffectSetting>(0xD64 + 2 * i, kPlugin, ok);
			g.requestSpell[i] = Lookup<RE::SpellItem>(0xD65 + 2 * i, kPlugin, ok);
			g.clip[i] = Lookup<RE::EffectSetting>(0xD6E + 2 * i, kPlugin, ok);
		}
		bool readyOk = true;  // JCE is a master of the ESP
		if (auto* vfx = Lookup<RE::BGSReferenceEffect>(0x8F2, kJCE, readyOk)) {
			g.readyArt = vfx->data.artObject;
		}
		g.readySound = Lookup<RE::TESForm>(0x8EC, kJCE, readyOk);
		if (!ok) {
			logger::error("shout: forms missing; the shout is off");
			return false;
		}
		g_ready = true;
		logger::info("shout: ready (hold after {:.2f} s)", g_holdSeconds.load());
		return true;
	}

	// the player knows and has unlocked the three words (taught only once: TeachWord shows "word learned" each time) and has the shout
	void OnGameLoaded()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* vm = VM();
		if (!g_ready || !player || !vm) {
			return;
		}
		for (auto* word : g.words) {
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback(new BoolResult([word](bool a_unlocked) {
				if (a_unlocked) {
					return;
				}
				CallStatic("Game", "TeachWord", static_cast<RE::TESWordOfPower*>(word));
				CallStatic("Game", "UnlockWord", static_cast<RE::TESWordOfPower*>(word));
				logger::info("shout: word {:08X} taught and unlocked", word->GetFormID());
			}));
			vm->DispatchStaticCall("Game", "IsWordUnlocked", RE::MakeFunctionArguments(static_cast<RE::TESWordOfPower*>(word)), callback);
		}
		CallMethod(player, "Actor", "AddShout", {}, static_cast<RE::TESShout*>(g.shout));
		for (auto* effect : g.request) {  // a save made mid-press may hold one
			DispelAll(player, effect);
		}
		logger::info("shout: game loaded, state {}", StateName());
	}

	void SetHoldSeconds(float a_seconds)
	{
		const float seconds = std::clamp(a_seconds > 0.0f ? a_seconds : 0.4f, 0.05f, 1.5f);
		if (g_holdSeconds.exchange(seconds) != seconds && g_ready) {
			logger::info("shout: hold after {:.2f} s (setting changed)", seconds);
		}
	}

	bool PlayUntransformClip()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player || !ShoutEquipped(player) || g_playerClip.load()) {
			return false;
		}
		const auto press = ++g_press;  // as if the player had held the key: the untransform section plays (animation only)
		g_reqClip = kUntransform;
		g_reqAt = Clock::now();
		g_reqPress = press;
		g_retries = 0;
		ApplyRequest(player);
		logger::info("shout: untransform clip requested (the form ended)");
		Later(30, [press]() { SendExhale(press); });
		return true;
	}

	void MovesetPayload(Payload a_payload)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player || player->IsDead() || OwnClip()) {
			return;
		}
		const bool form = a_payload == Payload::kTransform || a_payload == Payload::kUntransform;
		const bool on = a_payload != Payload::kUntransform && a_payload != Payload::kBanish;
		if ((form ? Transform::IsTransformed(player) : Doppel::IsSummoned()) == on) {
			return;  // already there (every attack of a transform combo carries the payload)
		}
		int clip = on ? kTransform : kUntransform;
		if (!form) {
			switch (Doppel::Toggle(a_payload == Payload::kSummonDevil)) {
			case Doppel::Tap::kSummon:
				clip = kSummon;
				break;
			case Doppel::Tap::kSummonDevil:
				clip = kSummonDevil;
				break;
			case Doppel::Tap::kBanish:
				clip = kBanish;
				break;
			default:
				return;  // refused: Toggle told the player why
			}
			Doppel::TapSyncFx(kClipName[clip]);
		}
		logger::info("shout: {} by a moveset's payload ({})", kClipName[clip], StateName());
		if (form) {
			Doppel::PlayerFormClip(on, kPayloadMs[clip]);
		}
		Later(kPayloadMs[clip], [clip]() { RunPayload(RE::PlayerCharacter::GetSingleton(), clip); });
		if (!form && on) {
			Later(kStreaksMs, []() { Doppel::StreaksFromHand(); });
			Later(kSummonCueMs, []() { Doppel::SummonCue("moveset summon"); });
		}
	}

	void PlayOnClone(RE::Actor* a_clone, bool a_transform)
	{
		const int clip = a_transform ? kTransform : kUntransform;
		if (!g_ready || !a_clone || !g.requestSpell[clip]) {
			return;
		}
		for (auto* effect : g.request) {
			DispelAll(a_clone, effect);
		}
		Cast(a_clone, g.requestSpell[clip]);
		const auto handle = a_clone->GetHandle();
		Later(30, [handle, clip]() {  // a frame later, so the marker is on for OAR's condition
			auto c = handle.get();
			if (!c) {
				return;
			}
			const bool  start = c->NotifyAnimationGraph("shoutStart");
			const char* exhale = c->AsActorState()->IsWeaponDrawn() ? "CombatReady_BreathExhaleShort" : "MT_BreathExhaleShort";
			const bool  ok = c->NotifyAnimationGraph(exhale);
			logger::info("shout: clone {:08X} {} clip: shoutStart {}, {} {}", c->GetFormID(), kClipName[clip], start ? "accepted" : "refused",
				exhale, ok ? "accepted" : "refused");
		});
		Later(2500, [handle, clip]() {
			if (auto c = handle.get()) {
				DispelAll(c.get(), g.request[clip]);
			}
		});
	}

	void Reset()
	{
		DropLater();
		g_keyDown = false;
		g_pressFired = UINT32_MAX;
		g_playerClip = false;
		g_playerClipFired = false;
		g_deadPress = false;
		g_reqClip = -1;
		g_retries = 0;
		g_clip = {};
		std::scoped_lock lock(g_markerLock);
		g_markers.clear();
	}
}
