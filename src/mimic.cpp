// Attack mimic: the player's moves sent to the clone, the clone's own AI held back meanwhile, the player's OAR picks replayed. Design: mimic.h.

#include "mimic.h"
#include "doppel.h"
#include "taunt.h"
#include "util.h"

#include "TrueDirectionalMovementAPI.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <numbers>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>

#undef GetObject  // Windows' GetObjectW macro, not BGSDefaultObjectManager::GetObject

namespace
{
	using Clock = std::chrono::steady_clock;

	constexpr auto        kKeep = std::chrono::milliseconds(3000);  // a pick waits this long for the clone's clip
	constexpr std::size_t kMaxPicks = 64;

	struct Pick
	{
		Clock::time_point time;
		const char*       project;  // the graph's projectName (interned string): indices only match within one project
		std::uint16_t     original;
		std::uint16_t     replacement;
		std::string       clip;  // for the log
	};

	std::atomic<RE::Actor*> g_clone{ nullptr };
	std::atomic<bool>       g_replay{ false };
	std::atomic<int>        g_trigger{ 0 };         // Mimic::Trigger (sdtdoppelmimictrigger)
	std::atomic<bool>       g_syncHeld{ false };    // the recall key held (past the tap time)

	// whether the player's moves are copied now: the setting, and the trigger mode with the recall key's hold
	bool Copying()
	{
		if (!g_replay.load(std::memory_order_relaxed)) {
			return false;
		}
		const bool held = g_syncHeld.load(std::memory_order_relaxed);
		switch (g_trigger.load(std::memory_order_relaxed)) {
		case 1:
			return held;   // hold to mimic
		case 2:
			return !held;  // hold to pause
		default:
			return true;   // always
		}
	}

	std::mutex                                               g_lock;  // the two containers
	std::deque<Pick>                                         g_picks;
	std::unordered_map<RE::hkbClipGenerator*, std::uint16_t> g_forced;  // clone clips we forced -> their original index

	RE::BShkbAnimationGraph* GraphOf(const RE::hkbContext& a_context)
	{
		// hkbCharacter is the graph's member characterInstance (+0xC0), as OAR finds it
		return a_context.character ? SKSE::stl::adjust_pointer<RE::BShkbAnimationGraph>(a_context.character, -0xC0) : nullptr;
	}

	void Prune(Clock::time_point a_now)
	{
		while (!g_picks.empty() && a_now - g_picks.front().time > kKeep) {
			g_picks.pop_front();
		}
	}

	void Record(const RE::BShkbAnimationGraph* a_graph, const RE::hkbClipGenerator* a_clip, std::uint16_t a_original)
	{
		const auto replacement = a_clip->animationBindingIndex;
		if (replacement == a_original) {
			return;  // OAR didn't replace it: nothing to copy
		}
		const auto  now = Clock::now();
		const char* name = a_clip->animationName.c_str();
		{
			std::scoped_lock lock(g_lock);
			Prune(now);
			if (g_picks.size() >= kMaxPicks) {
				g_picks.pop_front();
			}
			g_picks.push_back({ now, a_graph->projectName.data(), a_original, replacement, name ? name : "" });
		}
		logger::debug("mimic: player {} {} -> {}", name ? name : "?", a_original, replacement);
	}

	void Replay(const RE::BShkbAnimationGraph* a_graph, RE::hkbClipGenerator* a_clip)
	{
		const auto  original = a_clip->animationBindingIndex;
		const char* project = a_graph->projectName.data();
		std::string clip;
		std::uint16_t replacement = 0;
		{
			std::scoped_lock lock(g_lock);
			Prune(Clock::now());
			const auto it = std::ranges::find_if(g_picks, [&](const Pick& p) { return p.original == original && p.project == project; });
			if (it == g_picks.end()) {
				return;
			}
			replacement = it->replacement;
			clip = std::move(it->clip);
			g_picks.erase(it);
			g_forced[a_clip] = original;
		}
		a_clip->animationBindingIndex = replacement;
		logger::info("mimic: clone {} {} -> {} (player's pick)", clip, original, replacement);
	}

	// Only the player's picks for one-shot clips are forced on the clone: attacks, power attacks, dodges play once; idles and ready
	// stances loop (forcing those would copy the player's idle pose all the time). Excluded as well:
	// - SCAR's *Dummy clips (single-play, but they carry the AI's attack data, not a motion);
	// - combat idles: in the SSS taunt the player plays EX Taunt and the clone its own dance from the same original clip;
	// - shout clips: the clone's transform / untransform clips carry no voice, sounds or payloads, the player's do.
	bool SinglePlay(const RE::hkbClipGenerator* a_clip)
	{
		if (a_clip->mode.get() != RE::hkbClipGenerator::PlaybackMode::kModeSinglePlay) {
			return false;
		}
		const char* name = a_clip->animationName.c_str();
		if (!name) {
			return true;
		}
		std::string lower = name;
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return !lower.contains("dummy") && !lower.contains("combatidle") && !lower.contains("shout_");
	}

	// ===== Taunt cancel: which of the player's clips play (see CutTaunt below) =====

	std::atomic<const RE::hkbClipGenerator*> g_tauntClip{ nullptr };  // the player's running combat idle (a taunt), only compared
	std::atomic<Clock::duration::rep>        g_dodgeClipAt{ 0 };      // the player's last dodge clip start

	void NotePlayerClip(const RE::hkbClipGenerator* a_clip, const RE::hkbContext& a_context)
	{
		const char* name = a_clip->animationName.c_str();
		const auto  graph = name ? GraphOf(a_context) : nullptr;
		if (!graph || !graph->holder || !graph->holder->IsPlayerRef()) {
			return;
		}
		std::string lower = name;
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (lower.contains("combatidle")) {
			std::string project = graph->projectName.c_str() ? graph->projectName.c_str() : "";
			std::ranges::transform(project, project.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (project.contains("firstperson")) {
				return;  // both graphs run: only the body's clip counts
			}
			g_tauntClip = a_clip;
			SKSE::GetTaskInterface()->AddTask(Taunt::ClipStarted);
		} else if (lower.contains("dodge")) {
			g_dodgeClipAt = Clock::now().time_since_epoch().count();
		}
	}

	// log: the clone's clips while it dances (what follows its dance clip ended it)
	std::atomic<const RE::hkbClipGenerator*> g_danceClip{ nullptr };  // only compared
	std::atomic<int>                         g_danceClips{ 0 };

	void NoteDanceClip(const RE::hkbClipGenerator* a_clip, const RE::hkbContext& a_context)
	{
		const auto graph = Doppel::InDance() ? GraphOf(a_context) : nullptr;
		if (!graph || !graph->holder || graph->holder != g_clone.load()) {
			return;
		}
		const char*      raw = a_clip->animationName.c_str();
		std::string_view name = raw ? raw : "?";
		std::string      lower{ name };
		std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (lower.contains("combatidle")) {
			g_danceClip = a_clip;
			g_danceClips = 0;
		} else if (!Doppel::DanceHeld() || ++g_danceClips > 12) {
			return;
		}
		logger::info("mimic: the clone's clip while it dances: {}", name);
	}

	struct Activate
	{
		static void thunk(RE::hkbClipGenerator* a_this, const RE::hkbContext& a_context)
		{
			NotePlayerClip(a_this, a_context);
			NoteDanceClip(a_this, a_context);
			if (!SinglePlay(a_this)) {
				func(a_this, a_context);
				return;
			}
			const auto graph = GraphOf(a_context);
			const auto holder = graph ? graph->holder : nullptr;
			if (holder && holder->IsPlayerRef() && g_clone.load()) {
				const auto original = a_this->animationBindingIndex;
				func(a_this, a_context);  // OAR picks here
				Record(graph, a_this, original);
				return;
			}
			// Dodges: DMCO plays one neutral clip (MCO_Dodge-N-1) and OAR picks the directional replacement from Dodge_Direction /
			// Dodge_Angle. The clone gets its own direction (ToCloneFrame), so the player's pick (the player's direction) is not forced
			// on it (the player's dodge animation while the clone moves its own way).
			const char* clipName = a_this->animationName.c_str();
			const bool  dodge = clipName && std::string_view(clipName).contains("Dodge");
			if (holder && holder == g_clone.load() && Copying() && !dodge) {
				Replay(graph, a_this);  // before OAR: a forced index has no replacements, so OAR leaves it
			}
			func(a_this, a_context);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Deactivate
	{
		static void thunk(RE::hkbClipGenerator* a_this, const RE::hkbContext& a_context)
		{
			const RE::hkbClipGenerator* taunt = a_this;
			if (g_tauntClip.compare_exchange_strong(taunt, nullptr)) {
				const auto* animation = a_this->binding ? a_this->binding->animation.get() : nullptr;
				const float share = animation && animation->duration > 0.0f ? a_this->localTime / animation->duration : 0.0f;
				SKSE::GetTaskInterface()->AddTask([share]() { Taunt::ClipEnded(share); });
			}
			if (const RE::hkbClipGenerator* dance = a_this; g_danceClip.compare_exchange_strong(dance, nullptr) && Doppel::InDance()) {
				logger::info("mimic: the clone's dance clip ended after {:.1f} s", a_this->localTime);
			}
			func(a_this, a_context);  // OAR drops its ActiveClip here (and may write back the index it saw at Activate)
			std::optional<std::uint16_t> original;
			{
				std::scoped_lock lock(g_lock);
				if (const auto it = g_forced.find(a_this); it != g_forced.end()) {
					original = it->second;
					g_forced.erase(it);
				}
			}
			if (original) {
				a_this->animationBindingIndex = *original;
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// ===== Moves: the player's graph events, sent to the clone =====

	using Ticks = Clock::duration::rep;

	std::atomic<std::uint32_t> g_cloneHandle{ 0 };  // the clone's ref handle (0: none), looked up on the main thread
	std::atomic<int>           g_delayMs{ 100 };
	std::atomic<int>           g_idleMs{ 1500 };
	std::atomic<Ticks>         g_activeUntil{ 0 };  // the clone's own move starts are refused until then
	std::atomic<bool>          g_blockHeld{ false };  // the player holds block (blockStart seen, still blocking): the clone keeps blocking
	thread_local bool          t_forwarding = false;  // our own send to the clone: never refused

	enum class Kind
	{
		kPlain,
		kAttack,  // turn to the target first
		kDodge,   // the player's dodge direction (graph variables + heading) first
		kJump,    // after the graph accepted it: the physical jump
		kCast     // not a graph event: an action (start / release of a cast, hand in Move::hand)
	};

	enum Hand : int
	{
		kLeft,
		kRight,
		kDual
	};

	struct Var
	{
		const char* name;
		bool        isFloat;
		float       f{ 0.0f };
		int         i{ 0 };
	};

	struct Move
	{
		Clock::time_point due;
		std::string       event;
		Kind              kind;
		std::vector<Var>  vars;          // the player's graph variables at the event, set on the clone before the send
		float             heading{ 0 };  // kDodge: the player's heading at the event (with the direction: the world direction)
		int               hand{ kRight };    // kCast
		bool              release{ false };  // kCast: release (else start)
		bool              waited{ false };   // kCast: a release already counted as held for the clone's charge
	};

	// DMCO (DodgeFramework, DMCO Plugin Fixes) send one "Dodge" event for every direction and pick the clip from these variables. The
	// clone's own values (never set: neutral) make every copied dodge a back dodge.
	constexpr Var kDodgeVars[] = { { "Dodge_Angle", true }, { "Dodge_Direction", false }, { "MCO_nextdodge", false } };

	// Dodge_Direction: 0 neutral, 1..8 = F, RF, R, RB, B, LB, L, LF (45° steps clockwise, relative to the actor's heading; Dodge_Angle in
	// radians, right positive). DMCO Plugin Fixes also sends "Dodge_<suffix>" before "Dodge".
	constexpr const char* kDirSuffix[9] = { "N", "F", "RF", "R", "RB", "B", "LB", "L", "LF" };
	constexpr float       kPi = std::numbers::pi_v<float>;

	float WrapPi(float a_angle) { return std::atan2(std::sin(a_angle), std::cos(a_angle)); }
	float RelOfDir(int a_dir) { return WrapPi(static_cast<float>(a_dir - 1) * kPi / 4.0f); }
	int   DirOfRel(float a_rel)
	{
		const int k = static_cast<int>(std::lround(WrapPi(a_rel) / (kPi / 4.0f)));
		return ((k % 8) + 8) % 8 + 1;
	}

	// the clone's running dodge (main thread): a chained dodge moves along the heading the running one started with (DMCO, found with
	// the player in DMCO Plugin Fixes), so its direction is taken relative to that heading, not the current one
	struct CloneDodge
	{
		bool              on{ false };
		Clock::time_point at{};
		float             frame{ 0.0f };
	};
	CloneDodge g_cloneDodge;
	int        g_dodgeLogs = 0;
	int        g_ownDodges = 0;  // g_logLock: the player's dodges not copied

	std::mutex                g_queueLock;
	std::condition_variable   g_queueCv;
	std::deque<Move>          g_queue;
	std::atomic<std::uint32_t> g_queueEpoch{ 0 };  // bumped by Clear: a send already handed to the main thread is dropped

	std::mutex                                g_logLock;
	std::set<std::string>                     g_seenPlayer;  // every event name of the player's, logged once (to tune the move list)
	std::set<std::pair<std::string, bool>>    g_seenSend;    // (event, accepted by the clone's graph), once per clone
	std::map<std::string, int>                g_refused;     // the clone's own move starts refused, by name
	int                                       g_reblocks = 0;  // blockStart sent again while the player held block
	int                                       g_idleBlocks = 0;  // player blocks seen only through IsBlocking (tick)
	int                                       g_forcedBlocks = 0;  // the clone's attack cut for the player's block

	TDM_API::IVTDM1* g_tdm = nullptr;

	// casts (state on the main thread unless atomic)
	struct HandWatch
	{
		bool                     holding{ false };  // the player's caster charges / is ready / holds a concentration spell
		bool                     dual{ false };     // started as a dual cast (one DualAttack for both hands)
		RE::MagicCaster::State   last{ RE::MagicCaster::State::kNone };
	};
	HandWatch                     g_watch[2];
	bool                          g_dualOn = false;         // a DualAttack went out, its DualRelease not yet
	bool                          g_startWaiting[3]{};      // a start waits for the clone's draw: that hand's release waits too
	std::atomic<bool>             g_pollPending{ false };   // a caster poll is queued on the main thread
	std::atomic<Ticks>            g_castPassUntil{ 0 };     // the clone's cast-start events pass until then (our own forwarded cast)
	std::set<std::tuple<int, int, int>> g_seenStates;       // (hand, from, to) of the player's casters, logged once per clone
	int                           g_castWaits = 0;          // releases held until the clone's charge was ready
	int                           g_draws = 0;              // out-of-combat draws / sheathes copied

	std::string Lower(std::string_view a_text)
	{
		std::string out(a_text);
		std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return out;
	}

	// every dodge event, its stops too
	bool IsDodge(const std::string& a_lower) { return a_lower.contains("dodge"); }

	// moves: attacks + power attacks (vanilla, MCO, BFCO), bashes, blocks, dodges (TK Dodge, DMCO and others with "dodge" in the name)
	bool IsMove(const std::string& a_lower)
	{
		constexpr std::string_view prefixes[] = { "attack", "bash", "block", "mco_", "bfco" };
		return std::ranges::any_of(prefixes, [&](std::string_view p) { return a_lower.starts_with(p); }) || IsDodge(a_lower);
	}

	bool IsStop(const std::string& a_lower) { return a_lower.contains("stop") || a_lower.ends_with("end"); }

	// what a hit or a death sends: passes even while the clone dances
	bool IsHitReaction(const std::string& a_lower)
	{
		constexpr std::string_view parts[] = { "stagger", "recoil", "ragdoll", "getup", "death", "bleedout", "knock", "killmove", "pa_" };
		return std::ranges::any_of(parts, [&](std::string_view p) { return a_lower.contains(p); });
	}

	// JumpStandingStart, JumpDirectionalStart: copied, but not part of IsMove (the clone's own JumpFall / JumpLand* must always pass)
	bool IsJumpStart(const std::string& a_lower) { return a_lower.starts_with("jump") && a_lower.ends_with("start"); }

	// a cast starting in the clone's graph: vanilla MLh_/MRh_/DualMagic_Spell…Start (sent by the caster's request), MSCO's
	// MSCO_start_left|right|dual|lr. Only refused (the clone's own AI casts while the player acts), never forwarded: casts go as actions.
	bool IsCastStart(const std::string& a_lower)
	{
		const bool vanilla = (a_lower.starts_with("mlh_spell") || a_lower.starts_with("mrh_spell") || a_lower.starts_with("dualmagic_spell")) &&
		                     a_lower.ends_with("start");
		return vanilla || a_lower.starts_with("msco_start_");
	}

	Kind KindOf(const std::string& a_lower)
	{
		if (IsJumpStart(a_lower)) {
			return Kind::kJump;
		}
		if (IsStop(a_lower)) {
			return Kind::kPlain;
		}
		if (IsDodge(a_lower)) {
			return Kind::kDodge;
		}
		const bool attack = a_lower.starts_with("attack") || a_lower.starts_with("bash") || a_lower.starts_with("mco_") ||
		                    a_lower.starts_with("bfco");
		return attack ? Kind::kAttack : Kind::kPlain;
	}

	RE::NiPointer<RE::Actor> TargetOf(RE::Actor* a_clone)
	{
		if (g_tdm && g_tdm->GetTargetLockState()) {
			if (auto target = g_tdm->GetCurrentTarget().get()) {
				return target;
			}
		}
		return a_clone->GetActorRuntimeData().currentCombatTarget.get();
	}

	void Face(RE::Actor* a_clone)
	{
		const auto target = TargetOf(a_clone);
		if (target && target.get() != a_clone && !target->IsDead()) {
			const auto d = target->GetPosition() - a_clone->GetPosition();
			a_clone->SetHeading(std::atan2(d.x, d.y));
		} else if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			a_clone->SetHeading(player->GetHeading(false));
		}
	}

	// the clone (main thread), if it can act: not at the hidden spot (AI off), not dead or being banished
	RE::NiPointer<RE::Actor> ActiveClone()
	{
		RE::NiPointer<RE::TESObjectREFR> ref;
		const auto                       handle = g_cloneHandle.load();
		if (!handle || !Copying() || !RE::TESObjectREFR::LookupByHandle(handle, ref) || !ref) {
			return {};
		}
		auto* clone = ref->As<RE::Actor>();
		if (!clone || clone->IsDead() || clone->IsDisabled() || !clone->Is3DLoaded() || !clone->IsAIEnabled()) {
			return {};
		}
		return RE::NiPointer<RE::Actor>(clone);
	}

	// The engine's jump (1.7.104: actor jump 37257 → 78262) only sets two controller fields: wantState = kJumping (+0x21C) and
	// jumpHeight (+0x23C, havok units); the character state machine does the rest. The graph event alone plays the clip without leaving
	// the ground. Height: the player's last jump (same units), else fJumpHeightMin.
	void StartJump(RE::Actor* a_clone)
	{
		auto* ctrl = a_clone->GetCharController();
		if (!ctrl) {
			return;
		}
		float height = 0.0f;
		if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->GetCharController()) {
			height = player->GetCharController()->jumpHeight;
		}
		if (height <= 0.0f) {
			const auto* gmst = RE::GameSettingCollection::GetSingleton()->GetSetting("fJumpHeightMin");
			height = (gmst ? gmst->GetFloat() : 76.0f) * RE::bhkWorld::GetWorldScale();
		}
		ctrl->jumpHeight = height;
		ctrl->wantState = RE::hkpCharacterStateType::kJumping;
	}

	// ===== Casts: the player's magic casters, replayed on the clone as actions =====
	// The engine's own way into a cast for player and NPCs alike: ActionLeft/Right/DualAttack starts it (caster request → graph), the
	// matching Release lets it go. MSCO hooks the caster request and the graph events, so the clone gets MSCO's animations wherever MSCO
	// gives them to NPCs (its own rule: combat only), vanilla ones otherwise or without MSCO. Out of combat the clone's caster never runs and
	// the engine refuses the action, so casts are copied by hand there (see "copy by hand").

	using State = RE::MagicCaster::State;

	bool Send(const Move& a_move);
	void HoldAI(Clock::time_point a_from);

	// main thread: try again next frame (a start waiting for the draw, a release waiting for the charge)
	void Later(Move a_move)
	{
		const auto epoch = g_queueEpoch.load();
		SKSE::GetTaskInterface()->AddTask([m = std::move(a_move), epoch]() {
			if (epoch == g_queueEpoch.load()) {
				Send(m);
			}
		});
	}

	bool Perform(RE::Actor* a_actor, RE::DefaultObjectID a_action)
	{
		const auto manager = RE::BGSDefaultObjectManager::GetSingleton();
		const auto action = manager ? manager->GetObject<RE::BGSAction>(a_action) : nullptr;
		auto*      data = action && *action ? RE::TESActionData::Create() : nullptr;
		if (!data) {
			return false;
		}
		data->source = RE::NiPointer<RE::TESObjectREFR>(a_actor);
		data->action = *action;
		using PerformAction_t = bool(RE::TESActionData*);
		static REL::Relocation<PerformAction_t> performAction{ RELOCATION_ID(40551, 41557) };
		const bool ok = performAction(data);
		data->~TESActionData();
		RE::free(data);
		return ok;
	}

	const char* ActionName(int a_hand, bool a_release)
	{
		constexpr const char* names[3][2] = { { "ActionLeftAttack", "ActionLeftRelease" }, { "ActionRightAttack", "ActionRightRelease" },
			{ "ActionDualAttack", "ActionDualRelease" } };
		return names[a_hand][a_release ? 1 : 0];
	}

	RE::DefaultObjectID ActionOf(int a_hand, bool a_release)
	{
		using ID = RE::DefaultObjectID;
		switch (a_hand) {
		case kLeft:
			return a_release ? ID::kActionLeftRelease : ID::kActionLeftAttack;
		case kRight:
			return a_release ? ID::kActionRightRelease : ID::kActionRightAttack;
		default:
			return a_release ? ID::kActionDualRelease : ID::kActionDualAttack;
		}
	}

	RE::ActorMagicCaster* CasterOf(RE::Actor* a_actor, int a_hand)
	{
		return a_actor->GetActorRuntimeData().magicCasters[a_hand == kLeft ? RE::Actor::SlotTypes::kLeftHand : RE::Actor::SlotTypes::kRightHand];
	}

	bool IsConcentration(const RE::MagicCaster* a_caster)
	{
		return a_caster && a_caster->currentSpell &&
		       a_caster->currentSpell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration;
	}

	// charging, ready, or (concentration) casting: the button is held
	bool Holding(State a_state, bool a_concentration)
	{
		// concentration runs 0 → 2 → 4 → 6 while the button is held: 4 there is not a release
		return a_state == State::kUnk01 || a_state == State::kUnk02 || a_state == State::kReady || a_state == State::kCharging ||
		       (a_concentration && (a_state == State::kUnk04 || a_state == State::kCasting));
	}

	bool Covers(int a_moveHand, int a_hand) { return a_moveHand == kDual || a_moveHand == a_hand; }

	RE::SpellItem* HandSpell(RE::Actor* a_actor, int a_hand)
	{
		auto* held = a_actor->GetEquippedObject(a_hand == kLeft);
		return held ? held->As<RE::SpellItem>() : nullptr;
	}

	// MSCO 2.1 (strings of MSCO.v2.1.dll, magicbehavior payloads): its graph event sink answers BeginCastLeft/Right with MSCO_start_*
	// and sets MSCO_<hand>_lock = 1; the MSCO clip puts it back to 0 (@SGVI payload). MSCO.esp adds GetGraphVariableInt
	// MSCO_<hand>_lock == 0 to AttackMagicLeftRoot (the idle every ActionLeftAttack with a spell goes through; right likewise). A start
	// that never played (refused here, cut by a hit or a sheathe) leaves the lock at 1, and every later cast action of that hand is
	// refused. Reset before our start while the clone's caster of that hand is idle, and when this mod refuses an MSCO start.
	constexpr const char* kLockVar[2] = { "MSCO_left_lock", "MSCO_right_lock" };
	std::atomic<int>      g_unlocks{ 0 };

	void Unlock(RE::Actor* a_clone, int a_moveHand, bool a_onlyIdle)
	{
		for (const int hand : { kLeft, kRight }) {
			if (!Covers(a_moveHand, hand)) {
				continue;
			}
			const auto* caster = CasterOf(a_clone, hand);
			if (a_onlyIdle && caster && caster->state.get() != State::kNone) {
				continue;
			}
			std::int32_t lock = 0;
			if (a_clone->GetGraphVariableInt(kLockVar[hand], lock) && lock != 0) {
				a_clone->SetGraphVariableInt(kLockVar[hand], 0);
				++g_unlocks;
			}
		}
	}

	// why the engine refused a cast action: what the idle conditions under ActionLeft/Right/DualAttack read (Skyrim.esm + MSCO.esp:
	// AttackMagicLeftRoot IsStaggered == 0, HasEquippedSpell, MSCO_left_lock == 0; CastLeftFireForget GetCurrentCastingType;
	// CastLeftFireForgetAimed GetCurrentDeliveryType; AttackLeftEquipRoot IsWeaponMagicOut == 0 comes first)
	std::string CastDiag(RE::Actor* a_clone, int a_moveHand)
	{
		std::string out;
		auto&       rt = a_clone->GetActorRuntimeData();
		for (const int hand : { kLeft, kRight }) {
			if (!Covers(a_moveHand, hand)) {
				continue;
			}
			const auto* held = a_clone->GetEquippedObject(hand == kLeft);
			const auto* selected = rt.selectedSpells[hand == kLeft ? RE::Actor::SlotTypes::kLeftHand : RE::Actor::SlotTypes::kRightHand];
			const auto* caster = CasterOf(a_clone, hand);
			std::int32_t lock = -1;
			a_clone->GetGraphVariableInt(kLockVar[hand], lock);
			out += std::format("{}: holds {}, selected {}, caster {} state {}, {} {}; ", hand == kLeft ? "left" : "right", held ? held->GetName() : "nothing",
				selected ? selected->GetName() : "none", caster && caster->currentSpell ? caster->currentSpell->GetName() : "no spell",
				caster ? std::to_underlying(caster->state.get()) : -1, kLockVar[hand], lock);
		}
		std::int32_t msco = -1;
		a_clone->GetGraphVariableInt("iMSCO_ON", msco);
		bool castingL = false;
		bool castingR = false;
		a_clone->GetGraphVariableBool("IsCastingLeft", castingL);
		a_clone->GetGraphVariableBool("IsCastingRight", castingR);
		out += std::format("staggered {}, weapon state {}, in combat {}, iMSCO_ON {}, IsCasting L/R {}/{}", a_clone->AsActorState()->IsStaggered(),
			std::to_underlying(a_clone->AsActorState()->GetWeaponState()), a_clone->IsInCombat(), msco, castingL, castingR);
		return out;
	}

	// ---- copy by hand: out of combat, or when the engine refuses the action ----
	// The animation: magicbehavior's MagicRootBehavior starts in MagicReadyState and only BeginCastLeft/Right takes it into CastingState,
	// where every cast start lives (vanilla M?h_/DualMagic_Spell…Start, MSCO's MSCO_start_*). BeginCast comes from the actor's caster; out of
	// combat the clone's caster never runs (state 0, RequestCast ignored), so its graph never gets there and every copied cast is refused.
	// Without a cast the graph drops back within ~0.1 s, so BeginCast and the start go in the same task. The vanilla
	// steps after it follow the caster too, so they are sent here: the pre-out (end of the intro clip) after kPreOutMs, SpellReady when the
	// player's own graph reports ready, SpellRelease at the player's release, CastStop if the clone still casts kStopCheckMs later.
	// The spell itself is cast from the clone's caster (CastSpellImmediate, as Papyrus Spell.Cast): fire-and-forget at the player's
	// release (only if the player's spell got ready: an early release fizzles), concentration every 0.25 s while the player holds.
	constexpr auto kPreOutMs = std::chrono::milliseconds(300);
	// Concentration branches (magicbehavior M?h_{Self|Aimed}ConcentrationBehavior): charge clip -> <hand>SpellRelease_Event -> pre clip ->
	// pre-out -> loop. Without the release the clone stays in the charge clip. The player's graph leaves its charge
	// 14-110 ms after the start and its pre clip runs ~470 ms (vanilla casting).
	constexpr auto kConReleaseMs = std::chrono::milliseconds(100);
	constexpr auto kConPreMs = std::chrono::milliseconds(470);
	constexpr auto kStopCheckMs = std::chrono::milliseconds(1500);

	struct ManualCast
	{
		bool              on{ false };
		bool              concentration{ false };
		bool              self{ false };
		bool              animated{ false };  // a start was accepted by the clone's graph
		int               stage{ 0 };         // animated: 1 started, 2 pre-out sent, 3 ready sent
		Clock::time_point next{};
		Clock::time_point releaseAt{};  // concentration: the charge's release event
		bool              released{ false };
		Clock::time_point preOutAt{};
		Clock::time_point until{};      // safety: never longer than this
		Clock::time_point stopCheck{};     // after the release: CastStop if the clone's graph still casts
		Clock::time_point notHeldSince{};  // concentration: the player stopped holding (zero: still holds)
		bool              stopPending{ false };
	};
	ManualCast        g_manual[3];
	std::atomic<bool> g_playerReady[3]{};  // the player's graph sent M?h_SpellReady_Event since that hand's start (any thread)
	// The player's last cast start per hand, from the player's graph (reset of g_playerReady happens there: the ready event can come in
	// the same frame as the start, before the caster poll sees the hold). g_playerMsco: that start was MSCO's (MSCO_start_*).
	std::atomic<long long> g_playerStartAt[3]{};
	std::atomic<bool>      g_playerMsco[3]{};
	std::atomic<long long> g_playerMscoAt[3]{};  // time of the player's last MSCO start per hand (MSCO's graph also sends the vanilla start)
	std::mutex             g_mscoLock;
	std::string            g_playerMscoEvent[3];  // the player's MSCO start event per hand (MSCO_start_right / _left / _dual / _lr)
	int               g_manualCasts = 0;   // spells cast by hand (count logged at clone change)
	int               g_graphSteps = 0;    // pre-out / ready / stop events sent by hand (count logged at clone change)
	int               g_diagLogs = 0;      // refusal diagnostics logged for this clone

	// the hand of a cast start event of the player's graph (lowercase name), -1 if it is none
	int PlayerStartHand(std::string_view a_lower)
	{
		if (a_lower.starts_with("msco_start_")) {
			const auto rest = a_lower.substr(11);
			return rest == "left" ? kLeft : rest == "right" ? kRight : (rest == "dual" || rest == "lr") ? kDual : -1;
		}
		if (!a_lower.ends_with("start") || a_lower.find("spell") == std::string_view::npos) {
			return -1;
		}
		return a_lower.starts_with("mlh_") ? kLeft : a_lower.starts_with("mrh_") ? kRight : a_lower.starts_with("dualmagic_") ? kDual : -1;
	}

	const char* Prefix(int a_moveHand) { return a_moveHand == kLeft ? "MLh_" : a_moveHand == kRight ? "MRh_" : "DualMagic_"; }

	bool Notify(RE::Actor* a_clone, const std::string& a_event)
	{
		t_forwarding = true;
		const bool ok = a_clone->NotifyAnimationGraph(RE::BSFixedString(a_event));
		t_forwarding = false;
		return ok;
	}

	void BeginCast(RE::Actor* a_clone, int a_moveHand)
	{
		if (Covers(a_moveHand, kLeft)) {
			Notify(a_clone, "BeginCastLeft");
		}
		if (Covers(a_moveHand, kRight)) {
			Notify(a_clone, "BeginCastRight");
		}
	}

	std::string StartEvent(int a_moveHand, const RE::SpellItem* a_spell)
	{
		const bool self = a_spell->GetDelivery() == RE::MagicSystem::Delivery::kSelf;
		const bool conc = a_spell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration;
		return std::format("{}Spell{}{}Start", Prefix(a_moveHand), self ? "Self" : "Aimed", conc ? "Concentration" : "");
	}

	// the event that ends the intro clip of a one-hand cast (vanilla magicbehavior); none known for dual casts
	std::string PreOutEvent(int a_moveHand, const ManualCast& a_m)
	{
		if (a_moveHand == kDual) {
			return {};
		}
		// left aimed concentration leaves its pre clip on MLh_PreChargeOut (graph), the right one on MRh_PreAimedConcentrationOut
		const char* what = !a_m.concentration ? "PreChargeOut" : a_m.self ? "PreSelfConOut" : a_moveHand == kLeft ? "PreChargeOut" : "PreAimedConcentrationOut";
		return std::string(Prefix(a_moveHand)) + what;
	}

	void CastNow(RE::Actor* a_clone, int a_moveHand)
	{
		const auto target = TargetOf(a_clone);
		for (const int hand : { kLeft, kRight }) {
			auto* spell = Covers(a_moveHand, hand) ? HandSpell(a_clone, hand) : nullptr;
			auto* caster = spell ? CasterOf(a_clone, hand) : nullptr;
			if (!caster) {
				continue;
			}
			RE::TESObjectREFR* at = nullptr;
			if (spell->GetDelivery() == RE::MagicSystem::Delivery::kSelf) {
				at = a_clone;
			} else if (target && target.get() != a_clone && !target->IsDead()) {
				at = target.get();
			}
			caster->CastSpellImmediate(spell, false, at, 1.0f, false, 0.0f, a_clone);
			++g_manualCasts;
		}
	}

	bool StartManual(RE::Actor* a_clone, const Move& a_move)
	{
		auto* spell = HandSpell(a_clone, a_move.hand == kLeft ? kLeft : kRight);
		if (!spell) {
			return false;
		}
		// the animation: BeginCast + a start in one go: MSCO's start first if the player's cast used it, then the vanilla start, the engine's action, MSCO's start
		// the player's cast played MSCO's clip (MSCO_start_*): that start first, so both play the same animation
		const auto  start = StartEvent(a_move.hand, spell);
		std::string msco = a_move.hand == kLeft ? "MSCO_start_left" : a_move.hand == kRight ? "MSCO_start_right" : "MSCO_start_dual";
		const bool  playerMsco = g_playerMsco[a_move.hand].load();
		if (playerMsco) {
			std::scoped_lock lock(g_mscoLock);
			if (!g_playerMscoEvent[a_move.hand].empty()) {
				msco = g_playerMscoEvent[a_move.hand];
			}
		}
		g_castPassUntil = (Clock::now() + std::chrono::milliseconds(500)).time_since_epoch().count();
		std::string how;
		bool        mscoPlayed = false;
		// each try: BeginCast + one start in the same frame (the graph leaves the casting state again within ~0.1 s)
		const auto tryEvent = [&](const std::string& a_event) {
			BeginCast(a_clone, a_move.hand);
			return Notify(a_clone, a_event);
		};
		const auto tryAction = [&]() {
			BeginCast(a_clone, a_move.hand);
			t_forwarding = true;
			const bool acted = Perform(a_clone, ActionOf(a_move.hand, false));
			t_forwarding = false;
			return acted;
		};
		if (playerMsco && tryEvent(msco)) {
			how = msco;
			mscoPlayed = true;
		} else if (tryEvent(start)) {
			how = start;
		} else if (tryAction()) {
			how = a_move.event;
		} else if (!playerMsco && tryEvent(msco)) {
			how = msco;
			mscoPlayed = true;
		}
		auto& m = g_manual[a_move.hand];
		m = {};
		m.on = true;
		m.concentration = spell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration;
		m.self = spell->GetDelivery() == RE::MagicSystem::Delivery::kSelf;
		m.animated = !how.empty();
		m.stage = !m.animated ? 0 : mscoPlayed ? 2 : 1;  // MSCO's clips end their intro themselves: no vanilla pre-out
		m.next = Clock::now();
		m.releaseAt = Clock::now() + kConReleaseMs;
		m.preOutAt = Clock::now() + (m.concentration && a_move.hand != kDual ? kConReleaseMs + kConPreMs : kPreOutMs);
		m.until = Clock::now() + std::chrono::seconds(30);
		std::scoped_lock lock(g_logLock);  // once per action + spell + start event + combat state: every new spell or cast type shows
		if (g_seenSend.size() < 128 && g_seenSend.emplace(std::format("{} (by hand) {:08X} {} {}", a_move.event, spell->GetFormID(), how, a_clone->IsInCombat()), m.animated).second) {
			logger::info("mimic: clone copies '{}' by hand: {}, spell {} ({}; in combat {})", a_move.event,
				m.animated ? std::format("BeginCast + '{}' accepted", how) : std::format("'{}', the action and '{}' refused by its graph (no animation)", start, msco),
				spell->GetName(), m.concentration ? "concentration, cast every 0.25 s while you hold" : "cast at your release if your spell got ready",
				a_clone->IsInCombat());
		}
		return true;
	}

	// A concentration spell cast with CastSpellImmediate leaves the clone's caster in kCasting (6) for good: the caster keeps
	// casting until it is interrupted. Ended here at the player's release.
	void StopConcentration(RE::Actor* a_clone, int a_moveHand)
	{
		for (const int hand : { kLeft, kRight }) {
			if (auto* caster = Covers(a_moveHand, hand) ? CasterOf(a_clone, hand) : nullptr; caster && caster->state.get() != State::kNone) {
				caster->InterruptCast(false);
			}
		}
	}

	// the graph steps a running caster would have sent (main thread, every caster poll): the intro's pre-out, then SpellReady once the
	// player's own graph got ready (fire-and-forget)
	void StepGraph(RE::Actor* a_clone, int a_moveHand, ManualCast& a_m, Clock::time_point a_now)
	{
		// The concentration loop is a blend on CastBlendDamped (magicbehavior M?h_AimedConBlend: -1/+1 = the one-hand clip with the arm out,
		// 0 = MLhMRh_AimedConcentrationLoop). The engine sets it from a running caster; the clone's caster doesn't run, so it stayed 0 and the
		// clone kept its arms in. Copied from the player while the cast is copied by hand.
		if (a_m.concentration) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				for (const char* name : { "CastBlend", "CastBlendDamped" }) {
					float value = 0.0f;
					if (player->GetGraphVariableFloat(name, value)) {
						a_clone->SetGraphVariableFloat(name, value);
					}
				}
			}
		}
		if (a_m.stage == 1 && a_m.concentration && a_moveHand != kDual && !a_m.released && a_now >= a_m.releaseAt) {
			Notify(a_clone, std::string(Prefix(a_moveHand)) + "SpellRelease_Event");  // charge clip -> pre clip
			++g_graphSteps;
			a_m.released = true;
		}
		if (a_m.stage == 1 && a_now >= a_m.preOutAt && (a_m.released || !a_m.concentration || a_moveHand == kDual)) {
			if (const auto event = PreOutEvent(a_moveHand, a_m); !event.empty()) {
				Notify(a_clone, event);
				++g_graphSteps;
			}
			a_m.stage = 2;
		}
		if (a_m.stage == 2 && !a_m.concentration && g_playerReady[a_moveHand].load()) {
			Notify(a_clone, std::string(Prefix(a_moveHand)) + "SpellReady_Event");
			++g_graphSteps;
			a_m.stage = 3;
		}
	}

	void ReleaseManual(RE::Actor* a_clone, const Move& a_move)
	{
		auto& m = g_manual[a_move.hand];
		m.on = false;
		Face(a_clone);
		if (m.concentration) {
			StopConcentration(a_clone, a_move.hand);
		} else if (g_playerReady[a_move.hand].load() || a_move.hand == kDual) {
			if (m.animated) {
				StepGraph(a_clone, a_move.hand, m, Clock::time_point::max());  // a quick cast: pre-out and ready before the release
			}
			CastNow(a_clone, a_move.hand);
		} else if (m.animated) {
			Notify(a_clone, "CastStop");  // released before it got ready: the player's spell fizzled, so does the clone's
			++g_graphSteps;
			m.animated = false;
		}
		if (Covers(a_move.hand, kLeft)) {
			Notify(a_clone, "MLh_SpellRelease_Event");
		}
		if (Covers(a_move.hand, kRight)) {
			Notify(a_clone, "MRh_SpellRelease_Event");
		}
		if (m.animated) {
			m.stopPending = true;
			m.stopCheck = Clock::now() + kStopCheckMs;
		}
	}

	// after a release: the clone's graph must have left the cast (the vanilla release clip ends it); else CastStop
	void CheckStopped(RE::Actor* a_clone, int a_moveHand, ManualCast& a_m, Clock::time_point a_now)
	{
		if (!a_m.stopPending || a_now < a_m.stopCheck) {
			return;
		}
		a_m.stopPending = false;
		bool castingL = false, castingR = false;
		a_clone->GetGraphVariableBool("IsCastingLeft", castingL);
		a_clone->GetGraphVariableBool("IsCastingRight", castingR);
		if ((Covers(a_moveHand, kLeft) && castingL) || (Covers(a_moveHand, kRight) && castingR)) {
			Notify(a_clone, "CastStop");
			++g_graphSteps;
		}
	}

	bool PlayerHolds(int a_moveHand) { return a_moveHand == kDual ? g_dualOn : g_watch[a_moveHand].holding; }

	// main thread, every caster poll: concentration copied by hand is cast once (the caster then keeps casting) and cast again only
	// if the clone's caster dropped it (a hit, a stagger); it ends at the release, or here once the player no longer holds the hand
	void TickManual()
	{
		const auto now = Clock::now();
		RE::NiPointer<RE::Actor> clone;
		for (int hand = 0; hand < 3; ++hand) {
			auto& m = g_manual[hand];
			if (!m.on && !m.stopPending) {
				continue;
			}
			if (!clone && !(clone = ActiveClone())) {
				return;
			}
			CheckStopped(clone.get(), hand, m, now);
			if (m.on && m.animated) {
				StepGraph(clone.get(), hand, m, now);
			}
			if (!m.on || !m.concentration || now < m.next) {
				continue;
			}
			// the player let go: the queued release (ReleaseManual, after the mimic delay) ends it with the release animation; this is
			// the safety if none comes within 1 s
			if (PlayerHolds(hand)) {
				m.notHeldSince = {};
			} else if (m.notHeldSince == Clock::time_point{}) {
				m.notHeldSince = now;
			}
			if (now > m.until || (m.notHeldSince != Clock::time_point{} && now - m.notHeldSince > std::chrono::seconds(1))) {
				m.on = false;
				StopConcentration(clone.get(), hand);
				if (m.animated) {
					Notify(clone.get(), "CastStop");
					++g_graphSteps;
				}
				continue;
			}
			const auto* caster = CasterOf(clone.get(), hand == kLeft ? kLeft : kRight);
			if (!caster || caster->state.get() != State::kCasting) {
				CastNow(clone.get(), hand);
			}
			m.next = now + std::chrono::milliseconds(250);
		}
	}

	// main thread
	bool SendCast(const Move& a_move)
	{
		const auto clone = ActiveClone();
		auto&      waiting = g_startWaiting[a_move.hand];
		if (!clone) {
			waiting = false;
			return false;
		}
		if (a_move.release && g_manual[a_move.hand].on) {
			ReleaseManual(clone.get(), a_move);
			return true;
		}
		const bool late = Clock::now() > a_move.due + std::chrono::milliseconds(1500);  // give up waiting
		if (!a_move.release) {
			const auto weapon = clone->AsActorState()->GetWeaponState();
			if (weapon != RE::WEAPON_STATE::kDrawn) {
				if (late) {
					waiting = false;
					logger::info("mimic: clone can't copy '{}' (hands not drawn after 1.5 s)", a_move.event);
					return false;
				}
				if (weapon == RE::WEAPON_STATE::kSheathed) {
					Perform(clone.get(), RE::DefaultObjectID::kActionDraw);
				}
				waiting = true;
				Later(a_move);
				return false;
			}
			waiting = false;
			// The magic idles under ActionLeft/Right/DualAttack check the caster's current spell (casting type / delivery). The player's
			// attack handler and the NPC combat AI set it before the action; the clone's caster has none, so the copied cast is refused.
			for (const int hand : { kLeft, kRight }) {
				if (a_move.hand != kDual && a_move.hand != hand) {
					continue;
				}
				auto*       caster = CasterOf(clone.get(), hand);
				auto*       held = clone->GetEquippedObject(hand == kLeft);
				auto* const spell = held ? held->As<RE::SpellItem>() : nullptr;
				if (!caster || !spell) {
					std::scoped_lock lock(g_logLock);
					if (g_seenSend.size() < 128 && g_seenSend.emplace(a_move.event + " (no spell)", false).second) {
						logger::info("mimic: clone can't copy '{}' (no spell in its {} hand: {})", a_move.event, hand == kLeft ? "left" : "right",
							held ? held->GetName() : "nothing");
					}
					return false;
				}
				if (caster->currentSpell != spell) {
					caster->SetCurrentSpell(spell);
				}
				auto& selected = clone->GetActorRuntimeData().selectedSpells[hand == kLeft ? RE::Actor::SlotTypes::kLeftHand : RE::Actor::SlotTypes::kRightHand];
				if (selected != spell) {
					selected = spell;
				}
			}
			Unlock(clone.get(), a_move.hand, true);
			Face(clone.get());
			if (const auto target = TargetOf(clone.get()); target && target.get() != clone.get()) {
				for (const int hand : { kLeft, kRight }) {
					if ((a_move.hand == kDual || a_move.hand == hand) && CasterOf(clone.get(), hand)) {
						CasterOf(clone.get(), hand)->desiredTarget = target->GetHandle();
					}
				}
			}
		} else if (!late) {
			if (waiting) {
				Later(a_move);  // its start is still waiting for the draw
				return false;
			}
			// fire-and-forget: a release while the clone still charges would fizzle; hold it until the charge is ready
			const auto* caster = CasterOf(clone.get(), a_move.hand == kLeft ? kLeft : kRight);
			const auto  state = caster ? caster->state.get() : State::kNone;
			if (!IsConcentration(caster) && (state == State::kUnk01 || state == State::kUnk02 || state == State::kCharging)) {
				Move again = a_move;
				if (!again.waited) {
					again.waited = true;
					++g_castWaits;
				}
				Later(std::move(again));
				return false;
			}
		}
		// out of combat the engine refuses every cast action (the clone's caster never runs, its graph never gets BeginCast): by hand
		if (!a_move.release && !clone->IsInCombat()) {
			return StartManual(clone.get(), a_move);
		}
		t_forwarding = true;
		g_castPassUntil = (Clock::now() + std::chrono::milliseconds(500)).time_since_epoch().count();
		const bool ok = Perform(clone.get(), ActionOf(a_move.hand, a_move.release));
		t_forwarding = false;
		if (!ok && !a_move.release) {
			{
				std::scoped_lock lock(g_logLock);
				if (g_diagLogs < 12) {
					++g_diagLogs;
					logger::info("mimic: '{}' refused by the engine ({})", a_move.event, CastDiag(clone.get(), a_move.hand));
				}
			}
			return StartManual(clone.get(), a_move);
		}
		std::scoped_lock lock(g_logLock);
		if (g_seenSend.size() < 128 && g_seenSend.emplace(a_move.event, ok).second) {
			const auto* caster = CasterOf(clone.get(), a_move.hand == kLeft ? kLeft : kRight);
			const auto* spell = caster ? caster->currentSpell : nullptr;
			logger::info("mimic: clone {} '{}' ({}; its caster state {})", ok ? "copies" : "can't copy (action refused)", a_move.event,
				spell ? spell->GetName() : "no spell", caster ? std::to_underlying(caster->state.get()) : -1);
		}
		return ok;
	}

	void QueueCast(int a_hand, bool a_release)
	{
		Move m{ Clock::now() + std::chrono::milliseconds(g_delayMs.load()), ActionName(a_hand, a_release), Kind::kCast };
		m.hand = a_hand;
		m.release = a_release;
		HoldAI(m.due);
		{
			std::scoped_lock lock(g_queueLock);
			if (g_queue.size() < 64) {
				g_queue.push_back(std::move(m));
			}
		}
		g_queueCv.notify_one();
	}

	// main thread, every frame while a clone is out: the player's two hand casters. MSCO drives the same casters (its own input and
	// animations, the engine's states), so this sees vanilla and MSCO casts alike.
	void PollCasters()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !Copying() || !g_cloneHandle.load()) {
			return;
		}
		bool held = false;
		for (const int hand : { kLeft, kRight }) {
			auto*      caster = CasterOf(player, hand);
			const auto state = caster ? caster->state.get() : State::kNone;
			const bool holding = Holding(state, IsConcentration(caster));
			auto&      w = g_watch[hand];
			if (state != w.last) {
				std::scoped_lock lock(g_logLock);
				if (g_seenStates.size() < 64 && g_seenStates.emplace(hand, std::to_underlying(w.last), std::to_underlying(state)).second) {
					logger::info("mimic: your {} caster {} -> {} ({}{}{})", hand == kLeft ? "left" : "right", std::to_underlying(w.last),
						std::to_underlying(state), caster && caster->currentSpell ? caster->currentSpell->GetName() : "no spell",
						IsConcentration(caster) ? ", concentration" : "", caster && caster->GetIsDualCasting() ? ", dual" : "");
				}
				w.last = state;
			}
			if (holding && !w.holding) {
				// no start event from the player's graph lately: reset here (else OnPlayerEvent already did, and a same-frame ready stays)
				const auto recent = (Clock::now() - std::chrono::milliseconds(400)).time_since_epoch().count();
				if (g_playerStartAt[hand].load() < recent && g_playerStartAt[kDual].load() < recent) {
					g_playerReady[hand] = false;
					g_playerReady[kDual] = false;
					g_playerMsco[hand] = false;
				}
				w.dual = caster->GetIsDualCasting();
				if (!w.dual) {
					QueueCast(hand, false);
				} else if (!g_dualOn) {
					g_dualOn = true;
					QueueCast(kDual, false);
				}
			} else if (!holding && w.holding) {
				if (!w.dual) {
					QueueCast(hand, true);
				} else if (g_dualOn) {
					g_dualOn = false;
					QueueCast(kDual, true);
				}
				w.dual = false;
			}
			w.holding = holding;
			held |= holding;
		}
		if (held) {
			HoldAI(Clock::now() + std::chrono::milliseconds(g_delayMs.load()));  // charging / concentrating: the clone's AI stays off
		}
	}

	// ~60 Hz: one caster poll queued on the main thread at a time
	void CastWatcher()
	{
		for (;;) {
			std::this_thread::sleep_for(std::chrono::milliseconds(16));
			if (!Copying() || !g_cloneHandle.load() || g_pollPending.exchange(true)) {
				continue;
			}
			SKSE::GetTaskInterface()->AddTask([] {
				PollCasters();
				TickManual();
				g_pollPending = false;
			});
		}
	}

	// The player's dodge as a world direction, turned into the clone's frame: its heading now, or inside its running dodge the heading
	// that one started with. Setting the clone's heading to the player's loses against its combat AI, which turns it back to its target
	// before the clip starts.
	void ToCloneFrame(RE::Actor* a_clone, Move& a_move)
	{
		Var* dir = nullptr;
		Var* angle = nullptr;
		for (auto& v : a_move.vars) {
			if (std::string_view(v.name) == "Dodge_Direction") {
				dir = &v;
			} else if (std::string_view(v.name) == "Dodge_Angle") {
				angle = &v;
			}
		}
		if (!dir || dir->i < 1 || dir->i > 8) {
			return;  // neutral (a hop back in place) or no DMCO variables: nothing to turn
		}
		const float rel = angle ? angle->f : RelOfDir(dir->i);
		const float world = a_move.heading + rel;
		const bool  chained = g_cloneDodge.on && Clock::now() - g_cloneDodge.at < std::chrono::milliseconds(1500);
		const float frame = chained ? g_cloneDodge.frame : a_clone->GetAngleZ();
		const float cloneRel = WrapPi(world - frame);
		const int   cloneDir = DirOfRel(cloneRel);
		if (std::string_view(a_move.event).starts_with("Dodge_")) {
			a_move.event = std::string("Dodge_") + kDirSuffix[cloneDir];
		}
		if (++g_dodgeLogs <= 24) {
			logger::info("mimic: {} your dir {} (heading {:.0f}, world {:.0f}) -> clone dir {} ({:.0f} off its {} heading {:.0f})", a_move.event,
				dir->i, a_move.heading * 57.2958f, WrapPi(world) * 57.2958f, cloneDir, cloneRel * 57.2958f, chained ? "running dodge's" : "current",
				frame * 57.2958f);
		}
		dir->i = cloneDir;
		if (angle) {
			angle->f = cloneRel;
		}
	}

	// BFCO's player-only transitions: 1hm_behavior's BFCO_PowerAttackComb (attackPowerStartForward during an attack) has the condition
	// IsNPC == 0, so the clone's graph took its plain power attack instead. Power attacks and bashes go to the clone with IsNPC false for
	// the send (the transition is chosen inside it), then back; refused that way, the NPC path is tried.
	// IsNPC goes back to true only once the clone's graph has handled the event. NotifyAnimationGraph only queues it (its "accepted"
	// doesn't evaluate transition conditions); the graph reads IsNPC == 0 when it processes the queue in its next update. Putting it
	// back right after the send makes that update take the NPC path anyway (a plain power attack, never BFCO_PowerAttackComb).
	std::atomic<std::uint32_t> g_npcGen{ 0 };

	void RestoreIsNPCLater(RE::ActorHandle a_clone)
	{
		const auto gen = ++g_npcGen;
		std::thread([a_clone, gen] {
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			SKSE::GetTaskInterface()->AddTask([a_clone, gen] {
				if (gen != g_npcGen.load()) {
					return;  // a later send restores it
				}
				if (const auto clone = a_clone.get()) {
					clone->SetGraphVariableBool("IsNPC", true);
				}
			});
		}).detach();
	}

	bool NotifyAsPlayer(RE::Actor* a_clone, const RE::BSFixedString& a_event, bool& a_asPlayer)
	{
		a_asPlayer = false;
		bool npc = false;
		if (a_clone->GetGraphVariableBool("IsNPC", npc) && npc) {
			a_clone->SetGraphVariableBool("IsNPC", false);
			if (a_clone->NotifyAnimationGraph(a_event)) {
				a_asPlayer = true;
				RestoreIsNPCLater(a_clone->GetHandle());
				return true;
			}
			a_clone->SetGraphVariableBool("IsNPC", true);
		} else if (a_clone->GetGraphVariableBool("IsNPC", npc) && !npc) {
			// still false from the last send (its timer pending): the player path again, the timer starts over
			const bool ok = a_clone->NotifyAnimationGraph(a_event);
			a_asPlayer = ok;
			RestoreIsNPCLater(a_clone->GetHandle());
			return ok;
		}
		return a_clone->NotifyAnimationGraph(a_event);
	}

	// Instant block. Block mods on the player (Block Commitment Overhaul, Cancel Attack, …) cut an attack with a raw blockStart or the
	// BlockingStart idle; the clone's graph refuses a plain blockStart while it attacks, so it blocked only once its attack (and the
	// recovery) ran out. Cut it the same way: BlockingStart idle 0x13217 through AIProcess::SetupSpecialIdle (stop the current idle first,
	// as BCO does on the player), then, a few frames later if it still doesn't block, attackStop + blockStart.
	bool BlockIdle(RE::Actor* a_clone)
	{
		static auto* idle = RE::TESForm::LookupByID<RE::TESIdleForm>(0x13217);  // Skyrim.esm BlockingStart
		auto*        process = a_clone->GetActorRuntimeData().currentProcess;
		if (!idle || !process) {
			return false;
		}
		if (auto* st = a_clone->AsActorState(); st && st->actorState2.wantBlocking && !a_clone->IsBlocking()) {
			st->actorState2.wantBlocking = 0;  // the idle's only condition is GetWantBlocking == 0
		}
		using func_t = bool (*)(RE::AIProcess*, RE::Actor*, RE::DEFAULT_OBJECT, RE::TESIdleForm*, bool, bool, RE::Actor*);
		static REL::Relocation<func_t> setup{ RELOCATION_ID(38290, 39256) };
		return setup(process, a_clone, RE::DEFAULT_OBJECT::kActionIdle, idle, true, false, nullptr);
	}

	void ForceBlock(RE::Actor* a_clone)
	{
		// frame 0 the idle; then blockStart on the player path once per frame (~16 ms) for up to 24 frames
		const bool idle = BlockIdle(a_clone);
		const auto handle = a_clone->GetHandle();
		const auto start = Clock::now();
		auto done = std::make_shared<std::atomic<bool>>(false);
		std::thread([handle, idle, start, done]() {
			for (int k = 1; k <= 24 && !done->load(); ++k) {
				std::this_thread::sleep_for(std::chrono::milliseconds(16));
				SKSE::GetTaskInterface()->AddTask([handle, idle, start, done, k]() {
					auto clone = handle.get();
					if (done->load() || !clone || !g_blockHeld.load()) {
						done->store(true);
						return;
					}
					const bool blocking = clone->IsBlocking();
					if (!blocking && k < 24) {
						// the attack -> block cancel in the behavior graph is player-only (IsNPC == 0): as the player the attacking
						// clone blocks after ~125 ms, as an NPC not within 0.5 s
						t_forwarding = true;
						bool asPlayer = false;
						NotifyAsPlayer(clone.get(), "blockStart", asPlayer);
						t_forwarding = false;
						return;
					}
					done->store(true);
					const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
					std::scoped_lock lock(g_logLock);
					if (++g_forcedBlocks <= 8) {
						logger::info("mimic: forced block (BlockingStart idle {}): {} after {} ms ({} tries)", idle ? "queued" : "refused",
							blocking ? "blocking" : "still not blocking", ms, k);
					}
				});
			}
		}).detach();
	}

	// main thread
	bool Send(const Move& a_in)
	{
		if (a_in.kind == Kind::kCast) {
			return SendCast(a_in);
		}
		const auto clone = ActiveClone();
		if (!clone) {
			return false;
		}
		Move       a_move = a_in;
		const auto lower = Lower(a_move.event);
		if (a_move.kind == Kind::kAttack) {
			Face(clone.get());
		} else if (a_move.kind == Kind::kDodge) {
			ToCloneFrame(clone.get(), a_move);
		}
		for (const auto& v : a_move.vars) {
			v.isFloat ? clone->SetGraphVariableFloat(v.name, v.f) : clone->SetGraphVariableInt(v.name, v.i);
		}
		const bool asPlayerPath = lower.starts_with("attackpower") || lower.starts_with("bash");
		bool       blockedFirst = false;
		bool       asPlayer = false;
		t_forwarding = true;
		// a bash starts from the block state: the clone's block may have ended (its AI, a hit) while the player's still holds
		if ((lower == "bashstart" || lower == "bashpowerstart") && !clone->IsBlocking()) {
			blockedFirst = clone->NotifyAnimationGraph("blockStart");
		}
		if ((a_move.kind == Kind::kAttack || a_move.kind == Kind::kDodge || a_move.kind == Kind::kJump || lower == "blockstart" ||
				lower.starts_with("bash")) && Doppel::CutFormClip(clone.get())) {
			logger::info("mimic: '{}' cuts the clone's form clip", a_move.event);
		}
		const RE::BSFixedString event(a_move.event);
		const bool              ok = asPlayerPath ? NotifyAsPlayer(clone.get(), event, asPlayer) : clone->NotifyAnimationGraph(event);
		t_forwarding = false;
		if (ok && a_move.kind == Kind::kJump) {
			StartJump(clone.get());
		}
		if (!ok && lower == "blockstart" && g_blockHeld.load()) {
			ForceBlock(clone.get());
		}
		if (a_move.kind == Kind::kDodge && lower == "dodge" && ok) {
			const bool chained = g_cloneDodge.on && Clock::now() - g_cloneDodge.at < std::chrono::milliseconds(1500);
			g_cloneDodge = { true, Clock::now(), chained ? g_cloneDodge.frame : clone->GetAngleZ() };
		} else if (lower == "mco_animstop" || lower == "mco_endanimation") {
			g_cloneDodge.on = false;
		}
		std::scoped_lock lock(g_logLock);
		if (g_seenSend.size() < 128 && g_seenSend.emplace(a_move.event + (asPlayer ? " (player path)" : ""), ok).second) {
			std::string vars;
			for (const auto& v : a_move.vars) {
				vars += v.isFloat ? std::format(" {}={:.2f}", v.name, v.f) : std::format(" {}={}", v.name, v.i);
			}
			logger::info("mimic: clone {} '{}'{}{}{}", ok ? "copies" : "can't copy (its graph refused)", a_move.event, vars,
				asPlayer ? " (player path, IsNPC false)" : "", blockedFirst ? " (blockStart sent first)" : "");
		}
		return ok;
	}

	// one worker: the queue in order, each move handed to the main thread when it is due
	void Worker()
	{
		std::unique_lock lock(g_queueLock);
		for (;;) {
			g_queueCv.wait(lock, [] { return !g_queue.empty(); });
			const auto due = g_queue.front().due;
			if (Clock::now() < due) {
				g_queueCv.wait_until(lock, due);
				continue;
			}
			Move move = std::move(g_queue.front());
			g_queue.pop_front();
			const auto epoch = g_queueEpoch.load();
			SKSE::GetTaskInterface()->AddTask([move = std::move(move), epoch]() {
				if (epoch == g_queueEpoch.load()) {
					Send(move);
				}
			});
		}
	}

	void HoldAI(Clock::time_point a_from)
	{
		const auto until = (a_from + std::chrono::milliseconds(g_idleMs.load())).time_since_epoch().count();
		if (g_activeUntil.load() < until) {
			g_activeUntil = until;
		}
	}

	// the player's graph event (any thread), after the graph accepted it
	void OnPlayerEvent(RE::IAnimationGraphManagerHolder* a_player, std::string_view a_event)
	{
		const auto lower = Lower(a_event);
		const bool move = IsMove(lower) || IsJumpStart(lower);
		if (lower == "sneakstart" || lower == "sneakstop") {  // the clone sneaks / stands up in the same frame (doppel.cpp KeepSneak)
			const bool on = lower == "sneakstart";
			SKSE::GetTaskInterface()->AddTask([on]() { Doppel::OnPlayerSneak(on); });
		}
		if (lower == "mrh_spellready_event") {  // a cast copied by hand follows the player's charge (StepGraph)
			g_playerReady[kRight] = true;
		} else if (lower == "mlh_spellready_event") {
			g_playerReady[kLeft] = true;
		} else if (const int startHand = PlayerStartHand(lower); startHand >= 0) {
			const bool msco = lower.starts_with("msco_start_");
			const auto now = Clock::now().time_since_epoch().count();
			for (const int hand : { kLeft, kRight, kDual }) {
				if (hand == startHand || startHand == kDual) {
					// a vanilla start right after (or before) an MSCO start of the same cast keeps the MSCO mark; vanilla casting has none
					const bool sameCast = now - g_playerStartAt[hand].load() < Clock::duration(std::chrono::milliseconds(300)).count();
					if (!sameCast) {
						g_playerReady[hand] = false;
					}
					g_playerStartAt[hand] = now;
					if (msco) {
						g_playerMsco[hand] = true;
						g_playerMscoAt[hand] = now;
					} else if (now - g_playerMscoAt[hand].load() >= Clock::duration(std::chrono::milliseconds(300)).count()) {
						g_playerMsco[hand] = false;
					}
				}
			}
			if (msco) {
				std::scoped_lock lock(g_mscoLock);
				g_playerMscoEvent[startHand] = std::string(a_event);
			}
		}
		{
			std::scoped_lock lock(g_logLock);
			if (g_seenPlayer.size() < 300 && g_seenPlayer.emplace(a_event).second) {
				logger::info("mimic: player event '{}'{}", a_event, move ? " (move)" : "");
			}
		}
		if (!move || !Copying() || !g_cloneHandle.load()) {
			return;
		}
		// a dodge is copied only while the clone moves with the player (recall key held): otherwise it stands elsewhere, and your dodge
		// would end its combo. It doesn't hold the clone's AI either.
		if (IsDodge(lower) && !g_syncHeld.load()) {
			std::scoped_lock lock(g_logLock);
			if (++g_ownDodges == 1) {
				logger::info("mimic: your '{}' not copied (recall key not held)", a_event);
			}
			return;
		}
		if (lower == "blockstart") {
			g_blockHeld = true;
		} else if (lower == "blockstop") {
			g_blockHeld = false;
		}
		Move m{ Clock::now() + std::chrono::milliseconds(g_delayMs.load()), std::string(a_event), KindOf(lower) };
		if (m.kind == Kind::kDodge) {
			for (auto v : kDodgeVars) {
				if (v.isFloat ? a_player->GetGraphVariableFloat(v.name, v.f) : a_player->GetGraphVariableInt(v.name, v.i)) {
					m.vars.push_back(v);
				}
			}
			m.heading = RE::PlayerCharacter::GetSingleton()->GetAngleZ();
		}
		HoldAI(m.due);
		{
			std::scoped_lock lock(g_queueLock);
			if (g_queue.size() < 64) {
				g_queue.push_back(std::move(m));
			}
		}
		g_queueCv.notify_one();
	}

	// ===== Taunt cancel =====
	// The graph's combat idle state (every taunt clip, from any mod) has no transition for a dodge or a block, only for IdleStop: both were
	// dropped until the clip ended, and no annotation can change that. So a dodge / block start during a taunt sends IdleStop in its place
	// and then the event itself, until it took (the graph takes one transition per update, so never both in one frame).

	std::atomic<bool> g_cutting{ false };
	std::atomic<bool> g_cutBlockEnded{ false };  // blockStop seen meanwhile: the block is not started any more
	constexpr int     kCutStepMs = 30;
	constexpr int     kCutTries = 15;

	bool IsCutEvent(std::string_view a_lower)
	{
		return a_lower == "dodge" || a_lower == "blockstart" || a_lower == "tkdodgeforward" || a_lower == "tkdodgeback" ||
		       a_lower == "tkdodgeleft" || a_lower == "tkdodgeright";
	}

	// third person only: in first person the combat idle ignores IdleStop. bAnimationDriven: on for as long as the state is active
	bool InTaunt(RE::PlayerCharacter* a_player)
	{
		bool driven = false;
		const auto* camera = RE::PlayerCamera::GetSingleton();
		return g_tauntClip.load() && camera && !camera->IsInFirstPerson() && a_player->GetGraphVariableBool("bAnimationDriven", driven) && driven;
	}

	void CutStep(std::string a_event, int a_try, Clock::time_point a_start);

	// the player's graph event (any thread); true: taken over, it reaches the graph a moment later
	bool CutTaunt(RE::IAnimationGraphManagerHolder* a_holder, const RE::BSFixedString& a_event);

	struct PlayerNotify
	{
		static bool thunk(RE::IAnimationGraphManagerHolder* a_this, const RE::BSFixedString& a_event)
		{
			const bool ok = (a_event.c_str() && CutTaunt(a_this, a_event)) || func(a_this, a_event);
			if (ok && a_event.c_str() && g_cloneHandle.load(std::memory_order_relaxed)) {
				OnPlayerEvent(a_this, a_event.c_str());
			}
			return ok;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	bool CutTaunt(RE::IAnimationGraphManagerHolder* a_holder, const RE::BSFixedString& a_event)
	{
		if (g_cutting.load()) {
			if (_stricmp(a_event.c_str(), "blockStop") == 0) {
				g_cutBlockEnded = true;
			}
			return false;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_tauntClip.load() || !player || !IsCutEvent(Lower(a_event.c_str())) || !InTaunt(player) || g_cutting.exchange(true)) {
			return false;
		}
		g_cutBlockEnded = false;
		const auto now = Clock::now();
		const bool stopped = PlayerNotify::func(a_holder, RE::BSFixedString("IdleStop"));
		logger::info("taunt cancel: your '{}' ends the taunt (IdleStop {})", a_event.c_str(), stopped ? "accepted" : "refused");
		Util::Later(kCutStepMs, [event = std::string(a_event.c_str()), now]() { CutStep(event, 0, now); });
		return true;
	}

	// main thread: the event once more unless it already took (an IdleStop with block held goes straight into the block)
	void CutStep(std::string a_event, int a_try, Clock::time_point a_start)
	{
		auto*      player = RE::PlayerCharacter::GetSingleton();
		const bool block = Lower(a_event) == "blockstart";
		const bool done = player && (block ? player->IsBlocking() : g_dodgeClipAt.load() >= a_start.time_since_epoch().count());
		const bool dropped = block && g_cutBlockEnded.load();
		if (a_try == 0) {
			Doppel::OnTauntCancelled();
		}
		if (!player || done || dropped || a_try >= kCutTries) {
			g_cutting = false;
			logger::info("taunt cancel: '{}' {} after {} ms ({} tries)", a_event, done ? "started" : dropped ? "let go" : "never started",
				std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - a_start).count(), a_try);
			return;
		}
		PlayerNotify::func(player, RE::BSFixedString(a_event));
		Util::Later(kCutStepMs, [a_event, a_try, a_start]() { CutStep(a_event, a_try + 1, a_start); });
	}

	void Clear()
	{
		{
			std::scoped_lock lock(g_lock);
			g_picks.clear();
			g_forced.clear();  // a gone clone's graph never deactivates; its pointers may be reused
		}
		{
			std::scoped_lock lock(g_queueLock);
			g_queue.clear();
			++g_queueEpoch;
		}
		g_activeUntil = 0;
		g_blockHeld = false;
		g_castPassUntil = 0;
		for (auto& w : g_watch) {
			w.holding = w.dual = false;  // a cast held across the change: its release is not sent to the new clone
		}
		g_dualOn = false;
		std::ranges::fill(g_startWaiting, false);
		for (auto& m : g_manual) {
			m = {};
		}
		g_cloneDodge = {};
		g_dodgeLogs = 0;
		std::scoped_lock lock(g_logLock);
		g_ownDodges = 0;
		for (const auto& [name, count] : g_refused) {
			logger::info("mimic: the clone's own '{}' refused {}x", name, count);
		}
		if (g_forcedBlocks) {
			logger::info("mimic: the clone's attack cut {}x for your block", g_forcedBlocks);
		}
		if (g_reblocks) {
			logger::info("mimic: the clone's block renewed {}x while you held block", g_reblocks);
		}
		if (g_castWaits) {
			logger::info("mimic: {} cast release(s) held until the clone's charge was ready", g_castWaits);
		}
		if (g_draws) {
			logger::info("mimic: the clone drew / sheathed {}x with you out of combat", g_draws);
		}
		if (g_manualCasts) {
			logger::info("mimic: {} spell(s) cast by hand (out of combat, or the engine refused the cast action)", g_manualCasts);
		}
		if (g_graphSteps) {
			logger::info("mimic: {} cast animation step(s) sent by hand (pre-out / ready / stop)", g_graphSteps);
		}
		if (const auto n = g_unlocks.exchange(0)) {
			logger::info("mimic: MSCO hand lock reset {}x on the clone", n);
		}
		g_reblocks = 0;
		g_idleBlocks = 0;
		g_forcedBlocks = 0;
		g_castWaits = 0;
		g_draws = 0;
		g_manualCasts = 0;
		g_graphSteps = 0;
		g_diagLogs = 0;
		g_refused.clear();
		g_seenSend.clear();
		g_seenStates.clear();
	}
}

namespace Mimic
{
	void Install()
	{
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_hkbClipGenerator[0] };
		Activate::func = vtbl.write_vfunc(0x4, Activate::thunk);
		Deactivate::func = vtbl.write_vfunc(0x7, Deactivate::thunk);
		REL::Relocation<std::uintptr_t> player{ RE::VTABLE_PlayerCharacter[3] };
		PlayerNotify::func = player.write_vfunc(0x1, PlayerNotify::thunk);
		std::thread(Worker).detach();
		std::thread(CastWatcher).detach();
		g_tdm = static_cast<TDM_API::IVTDM1*>(TDM_API::RequestPluginAPI(TDM_API::InterfaceVersion::V1));
		logger::info("mimic: clip hooks installed ({}), player graph events hooked, TDM lock-on {}",
			REX::W32::GetModuleHandleW(L"OpenAnimationReplacer") ? "wrapping OAR's" : "OAR not loaded: no picks to copy",
			g_tdm ? "used" : "not available (the clone faces its own combat target)");
	}

	void SetClone(RE::Actor* a_clone)
	{
		if (g_clone.exchange(a_clone) != a_clone) {
			Clear();
			g_cloneHandle = a_clone ? a_clone->GetHandle().native_handle() : 0;
			logger::info("mimic: clone {:08X}", a_clone ? a_clone->GetFormID() : 0);
		}
	}

	void SetReplay(bool a_on)
	{
		if (g_replay.exchange(a_on) != a_on) {
			logger::info("mimic: {}", a_on ? "on (the clone copies your moves)" : "off (the clone fights alone)");
		}
	}

	void SetSyncHeld(bool a_on) { g_syncHeld = a_on; }

	void SetTrigger(int a_mode)
	{
		a_mode = std::clamp(a_mode, 0, 2);
		if (g_trigger.exchange(a_mode) != a_mode) {
			constexpr const char* kNames[] = { "always", "hold the recall key to mimic", "hold the recall key to pause" };
			logger::info("mimic: trigger {}", kNames[a_mode]);
		}
	}

	Trigger GetTrigger() { return static_cast<Trigger>(g_trigger.load()); }

	RE::NiPointer<RE::Actor> LockOnTarget()
	{
		if (g_tdm && g_tdm->GetTargetLockState()) {
			if (auto target = g_tdm->GetCurrentTarget().get(); target && !target->IsDead()) {
				return target;
			}
		}
		return {};
	}

	void SetTiming(float a_delay, float a_idle)
	{
		g_delayMs = static_cast<int>(std::clamp(a_delay, 0.0f, 2.0f) * 1000.0f);
		g_idleMs = static_cast<int>(std::clamp(a_idle, 0.0f, 10.0f) * 1000.0f);
		logger::info("mimic: delay {} ms, own AI back {} ms after your last move", g_delayMs.load(), g_idleMs.load());
	}

	void Reset()
	{
		g_clone = nullptr;
		g_cloneHandle = 0;
		g_tauntClip = nullptr;
		g_cutting = false;  // its next step was dropped with the old game
		Clear();
	}

	void Tick()
	{
		if (!Copying()) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		// out of combat the clone draws and sheathes with the player (its combat AI decides in combat): copied casts need drawn hands
		if (const auto clone = ActiveClone(); clone && player && !clone->IsInCombat() && !Doppel::Dancing()) {  // the taunt handles its draw
			const bool want = player->AsActorState()->IsWeaponDrawn();
			const auto have = clone->AsActorState()->GetWeaponState();
			if ((want && have == RE::WEAPON_STATE::kSheathed) || (!want && have == RE::WEAPON_STATE::kDrawn)) {
				const bool ok = Perform(clone.get(), want ? RE::DefaultObjectID::kActionDraw : RE::DefaultObjectID::kActionSheath);
				std::scoped_lock lock(g_logLock);
				if (++g_draws == 1) {
					logger::info("mimic: clone {} with you (out of combat; action {})", want ? "draws" : "sheathes", ok ? "ok" : "refused");
				}
			}
		}
		if (!g_blockHeld.load() && player && player->IsBlocking() && Copying() && g_cloneHandle.load()) {
			g_blockHeld = true;  // a block started by an idle (block mods) may not pass the player's graph event hook
			std::scoped_lock lock(g_logLock);
			if (++g_idleBlocks == 1) {
				logger::info("mimic: you block without a blockStart event seen: the clone follows");
			}
		}
		if (!g_blockHeld.load()) {
			return;
		}
		if (!player || !player->IsBlocking()) {
			g_blockHeld = false;  // block ended without a blockStop through the graph (attack, stagger, menu)
			return;
		}
		HoldAI(Clock::now());
		if (const auto clone = ActiveClone(); clone && !clone->IsBlocking() && Send({ Clock::now(), "blockStart", Kind::kPlain })) {
			std::scoped_lock lock(g_logLock);
			if (++g_reblocks == 1) {
				logger::info("mimic: the clone had left its block while you still block: blockStart sent again");
			}
		}
	}

	bool PerformAction(RE::Actor* a_actor, RE::DefaultObjectID a_action) { return Perform(a_actor, a_action); }

	bool AllowCloneEvent(RE::Actor* a_clone, const RE::BSFixedString& a_event, bool a_ghost)
	{
		// a ghost has nothing to dodge: its own dodges (NPC dodge mods) would only end its attacks, whether it copies you or not
		if (a_ghost && !t_forwarding && a_event.c_str()) {
			if (const auto lower = Lower(a_event.c_str()); IsDodge(lower) && !IsStop(lower)) {
				std::scoped_lock lock(g_logLock);
				if (++g_refused[a_event.c_str()] == 1) {
					logger::info("mimic: the clone's own '{}' refused (ghost)", a_event.c_str());
				}
				return false;
			}
		}
		// the dance draws the enemies to the clone: its combat AI must not break off the dance to fight back
		if (Doppel::InDance() && !t_forwarding && a_event.c_str()) {
			const auto lower = Lower(a_event.c_str());
			if (IsCastStart(lower) || (!IsStop(lower) && (IsMove(lower) || (Doppel::DanceHeld() && !IsHitReaction(lower))))) {
				std::scoped_lock lock(g_logLock);
				if (++g_refused[a_event.c_str()] == 1) {
					logger::info("mimic: the clone's own '{}' refused (it dances)", a_event.c_str());
				}
				return false;
			}
		}
		const bool held = g_blockHeld.load(std::memory_order_relaxed) || g_syncHeld.load(std::memory_order_relaxed);
		if (t_forwarding || !Copying() || !a_event.c_str() ||
			(!held && Clock::now().time_since_epoch().count() > g_activeUntil.load(std::memory_order_relaxed))) {
			return true;
		}
		const auto lower = Lower(a_event.c_str());
		// casts: the clone's own AI casts are refused; ours pass (forwarded action, and for a moment after it: MSCO answers the
		// caster's request with its own start event from the graph event sink, outside our send)
		if (IsCastStart(lower)) {
			if (Clock::now().time_since_epoch().count() <= g_castPassUntil.load(std::memory_order_relaxed)) {
				return true;
			}
			if (lower.starts_with("msco_start_") && a_clone) {  // MSCO set the hand's lock before this event: undo it (see Unlock)
				const int hand = lower == "msco_start_left" ? kLeft : lower == "msco_start_right" ? kRight : kDual;
				Unlock(a_clone, hand, false);
			}
		} else if (!IsMove(lower) || (IsStop(lower) && !(held && lower == "blockstop"))) {
			// stops pass (the clone never gets stuck in a move), except its own blockStop while the player still holds block
			return true;
		} else if (g_blockHeld.load(std::memory_order_relaxed) && lower.starts_with("block") && !IsStop(lower)) {
			return true;  // its own block start while the player blocks: what we want anyway, and the soonest it can come
		}
		std::scoped_lock lock(g_logLock);
		if (++g_refused[a_event.c_str()] == 1) {
			logger::info("mimic: the clone's own '{}' refused (you are acting)", a_event.c_str());
		}
		return false;
	}
}
