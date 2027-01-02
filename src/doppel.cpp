// The doppelganger: the summoned flag, spawn and banish, equipment sync and combat style, stats copy, cost and duration, follow. Design: doppel.h.
// Spawn / equipment copy after Shadow Clone Jutsu 2.0.1 (clones.cpp, appearance.cpp); steps and timings after 1.3 (vsdtsummon, vsdtdoppel).

#include "doppel.h"
#include "mimic.h"
#include "shout.h"
#include "taunt.h"
#include "transform.h"
#include "util.h"
#include "visual.h"
#include "yamato.h"

#include "PrecisionAPI.h"
#include <CLibUtilsQTR/Hooks.hpp>

#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <thread>
#include <tuple>

namespace
{
	using namespace Util;
	using AV = RE::ActorValue;
	using Clock = std::chrono::steady_clock;

	// ===== Forms =====

	struct Forms
	{
		RE::SpellItem*          coldBolt = nullptr;        // body double: Flames of Coldharbour 0x814 cold fire bolt
		RE::SpellItem*          coldCombustion = nullptr;  // 0x825 cold combustion
		RE::SpellItem*          selfDestruct = nullptr;    // vsdtdoppelselfdestructSP 0x88A (chain lightning)
		RE::TESBoundObject*     coldBlast = nullptr;       // Flames of Coldharbour 0x87F cold fire explosion (placed at the decoy: visible blast)
		RE::SpellItem*          timeSlow = nullptr;        // vsdtimeslowSP 0x813 (on the player)
		RE::TESGlobal*          danceGate = nullptr;       // sdtdancegate 0x800: 1 = a combat idle may become the EX Taunt clip, 2 = the dance runs (OAR conditions)
		RE::TESGlobal*          cooldown = nullptr;        // sdtcooldown 0x87B (1.3; the summon sound's condition)
		RE::SpellItem*          doppelSpell = nullptr;  // vsdtdoppelSP 0x819 on the clone from its setup: OAR "Doppelganger Exclusive Animations"
		RE::EffectSetting*      doppelEffect = nullptr; // vsdtdoppelMGEF 0x81A (the mode's cost effect and its shader skip an actor with it)
		RE::SpellItem*          auraSpell = nullptr;    // vsdtdoppelfxSP 0xD7D, given when the clone shows: the clone's visuals
		RE::EffectSetting*      auraEffect = nullptr;   // vsdtdoppelfxMGEF 0xD7C: hit shader vsdtdoppelshader + hit art (blue flames)
		RE::SpellItem*          outSpell = nullptr;     // vsdtdoppeloutSP 0x83B on the player while summoned (marker 0x83A: OAR)
		RE::EffectSetting*      outEffect = nullptr;    // vsdtdoppeloutMGEF 0x83A
		RE::TESPackage*         package = nullptr;      // doppel_simple 0x820: follow the player (Follow template)
		RE::TESForm*            outOfMana = nullptr;    // outofmanasfx 0x837
		RE::TESForm*            banishSound = nullptr;  // JCE_spark 0x86C (1.3's BanishDoppel: JCE_spark.Play(doppelganger))
		RE::TESEffectShader*    aura = nullptr;         // vsdtdoppelshader 0x82E, the hit shader of vsdtdoppelfxMGEF: the blue membrane
		RE::BGSArtObject*       flamesArt = nullptr;    // hit art of vsdtvfx4MGEF 0x85B = JCEYamato_01FX_arto: the untransform's yamato flames (banish)
		RE::BGSArtObject*       arrivalArt = nullptr;   // vsdtDoppelArrivalARTO 0xD81 (copy of Wizarding Traversal's flash apparition, Kittytail): summon
		RE::BGSArtObject*       shardsArt = nullptr;    // vsdtDoppelShardsARTO 0xD82: ice shards rising and blowing away (summon)
		RE::TESEffectShader*    banishShader = nullptr; // vsdtDoppelBanishFXS 0xD8E: the banish dissolve (blue membrane + holes)
		RE::BGSHazard*          banishHazard = nullptr; // vsdtDoppelBanishHAZD 0xD90: Coldharbour's large cold fire on the ground, no damage
		RE::BGSArtObject*       handFlameArt = nullptr; // Flames of Coldharbour FLA_ColdFireball01HandEffects 0x83D: the summon's flames (x10, twice)
		RE::SpellItem*          sparksSpell = nullptr;  // vsdtDoppelSparksSP 0xD87: the SDT spark aura (particles only), devil form
		RE::EffectSetting*      sparksEffect = nullptr; // vsdtDoppelSparksMGEF 0xD86
		RE::TESForm*            uiNote = nullptr;       // JCE_UInote (refused)
		RE::TESForm*            syncSound = nullptr;    // JCE_endspark 0x812 (1.3: the low spark sound with the sync VFX)
		RE::BGSReferenceEffect* syncVFX = nullptr;      // vsdtsyncVFX 0x884: art vsdtsync_arto + shader JCE040EndSpark_SFXSH (1.3 recall)
		RE::TESIdleForm*        combatIdle = nullptr;   // CombatIdleABC 0B8C73 (Skyrim.esm): what taunt mods play; OAR picks the taunt clips
		RE::BGSEquipSlot*       leftSlot = nullptr;
		RE::BGSEquipSlot*       rightSlot = nullptr;
		RE::TESShout*           shout = nullptr;        // this mod's all-in-one shout 0x826: never the clone's
		RE::TESCombatStyle*     styles[5]{};            // csDoppelMelee 0x81E, csDoppelMagic 0x81F, csDoppelRange 0x81D, csDoppelHybrid 0x882,
		                                                // csDoppelUnarmed 0xD7E
	} g;

	std::atomic<bool> g_ready{ false };

	// ===== State =====

	std::atomic<float> g_cost{ 5.0f };

	std::atomic<float> g_shiftCost{ 0.1f };  // doppel shift: fraction of max magicka (menu, %)
	std::atomic<float> g_shiftStamina{ 0.1f };  // doppel shift: fraction of max stamina (menu, %)
	std::atomic<float> g_duration{ 0.0f };
	std::atomic<bool>  g_ghost{ false };
	std::atomic<float> g_distance{ 100.0f };
	std::atomic<bool>  g_mimic{ true };

	std::atomic<bool> g_summoned{ false };  // THE flag (written on the main thread; read by the marker effect update too)
	bool g_devil = false;     // the kind chosen at the summon tap
	bool g_cloneForm = false;   // the form the clone should have (the kind, or the player's after a change with mimic on)
	bool g_playerForm = false;  // the player's form at the last tick (changes are what the clone mimics)

	RE::FormID        g_clone = 0;       // the clone that matches the flag (0 none)
	bool              g_spawnForTaunt = false;  // the next show is the taunt key's summon: shown at the dance spot, not beside the player
	std::uint32_t     g_streaksRun = 0;       // the run whose arrival streaks already left the player's hand (the reveal then skips them)
	constexpr float   kTauntX = -42.738f;  // 1.3's DoppelRecall(-42.738, 132.94): left / forward of the player (SSS taunt)
	constexpr float   kTauntY = 132.94f;

	RE::NiPoint3 TauntSpot(RE::Actor* a_player)
	{
		const float z = a_player->GetAngleZ();
		auto        pos = a_player->GetPosition();
		pos.x += std::sin(z) * kTauntY + std::cos(z) * kTauntX;
		pos.y += std::cos(z) * kTauntY - std::sin(z) * kTauntX;
		return pos;
	}
	// cost and duration run on the player's marker effect vsdtdoppeloutMGEF (OnEffectUpdate): its updates stop whenever the world does
	std::mutex        g_drainLock;       // effect updates may run on worker threads
	float             g_outSeconds = 0;  // seconds out while the world ran (duration)
	std::atomic<bool> g_endSent{ false };  // an end (duration / magicka) is queued to the main thread
	std::uint32_t     g_run = 0;         // ticks of an older clone stop
	bool              g_packageLogged = false;
	bool              g_revealed = false;  // the clone is visible (alpha 0.5), after the clip's sound cue or at once
	std::atomic<bool> g_taunt{ false };    // the dance runs (set by SetTaunt)
	std::atomic<bool> g_dancing{ false };  // and the clone's dance clip has started: nothing but a hit may end it (HoldDance)
	bool              g_waitCue = false;   // the clone waits for the summon clip's sound cue
	bool              g_auraLost = false;  // logged once: the aura's shader is gone from the shown clone
	bool              g_setUp = false;        // set up with its 3D at the hidden spot: may be shown
	const char*       g_pendingShow = nullptr;  // a show request that came before g_setUp (its reason)
	float             g_alpha = 0.0f;         // the shown clone's alpha (fades in to kAlpha)
	RE::NiPoint3      g_hideSpot{};           // where the clone waits until it shows

	float       Value(RE::Actor* a_actor, AV a_av) { return a_actor->AsActorValueOwner()->GetActorValue(a_av); }
	const char* Kind() { return g_devil ? "devil" : "human"; }

	// the clone: a dynamic reference of the player's base that isn't the player (after a load 0xFF IDs are reused: check the base)
	RE::Actor* CloneRef(RE::FormID a_id)
	{
		auto* a = a_id ? RE::TESForm::LookupByID<RE::Actor>(a_id) : nullptr;
		auto* player = RE::PlayerCharacter::GetSingleton();
		return a && player && !a->IsPlayerRef() && a->GetActorBase() == player->GetActorBase() && a->IsDynamicForm() ? a : nullptr;
	}

	// 1.3's sync look (vsdtsyncVFX: art vsdtsync_arto + shader JCE040EndSpark_SFXSH), optionally with JCE's low end-spark sound.
	// a_shader false on the clone while it forms or dissolves: only one membrane shows per part, and the spark shader would take the
	// parts from the fade-in / dissolve shader (and the aura after it)
	void SyncFx(RE::Actor* a_actor, bool a_sound, bool a_shader = true)
	{
		if (!a_actor) {
			return;
		}
		if (a_sound) {
			PlaySound(g.syncSound, a_actor);
		}
		if (auto* art = g.syncVFX->data.artObject) {
			a_actor->ApplyArtObject(art, -1.0f);
		}
		if (auto* shader = g.syncVFX->data.effectShader; shader && a_shader) {
			a_actor->ApplyEffectShader(shader, 1.5f);  // a bounded time: -1 can keep a looping shader on for good
		}
	}

	// the player's sync sparks played at a recall key press or a summon / banish tap decision: the later summon / banish skips its own
	Clock::time_point g_playerSyncAt{};
	bool PlayerSyncedLately() { return Clock::now() - g_playerSyncAt < std::chrono::milliseconds(2500); }

	// an ability is added, any other spell cast on the actor
	void Give(RE::Actor* a_actor, RE::SpellItem* a_spell)
	{
		if (!a_spell) {
			return;
		}
		if (a_spell->GetSpellType() == RE::MagicSystem::SpellType::kAbility) {
			a_actor->AddSpell(a_spell);
		} else {
			Cast(a_actor, a_spell);
		}
	}

	void Take(RE::Actor* a_actor, RE::SpellItem* a_spell, RE::EffectSetting* a_effect)
	{
		if (a_spell && a_spell->GetSpellType() == RE::MagicSystem::SpellType::kAbility) {
			a_actor->RemoveSpell(a_spell);
		}
		DispelAll(a_actor, a_effect);
	}

	// Disable() frees the ref's 3D, but the crosshair pick keeps a raw pointer to its rigid body until the next pick (Shadow Clone Jutsu)
	void SafeDisable(RE::TESObjectREFR* a_ref)
	{
		if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
			const auto handle = a_ref->GetHandle();
			if (pick->target == handle || pick->targetActor == handle || pick->grabPickRef == handle) {
				pick->target.reset();
				pick->targetActor.reset();
				if (pick->grabPickRef == handle) {
					pick->grabPickRef.reset();
				}
				pick->targetCollider = nullptr;
			}
		}
		a_ref->Disable();
	}

	// teammate flag + the player's teammate count, as Papyrus SetPlayerTeammate (Shadow Clone Jutsu)
	void SetTeammate(RE::Actor* a_actor, bool a_on)
	{
		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto&      bits = a_actor->GetActorRuntimeData().boolBits;
		const bool is = bits.all(RE::Actor::BOOL_BITS::kPlayerTeammate);
		if (!player || is == a_on) {
			return;
		}
		auto& count = player->GetInfoRuntimeData().teammateCount;
		if (a_on) {
			bits.set(RE::Actor::BOOL_BITS::kPlayerTeammate);
			++count;
		} else {
			bits.reset(RE::Actor::BOOL_BITS::kPlayerTeammate);
			if (count > 0) {
				--count;
			}
		}
	}

	// the engine's setter (Papyrus Actor.SetGhost): ExtraGhost + the AI process flag (middle-high +0x2C bit 20) that Actor::IsGhost
	// reads while the actor has a process; ExtraGhost alone leaves IsGhost false
	void SetGhost(RE::Actor* a_actor, bool a_on)
	{
		using func_t = void(RE::Actor*, bool);
		static REL::Relocation<func_t> func{ RELOCATION_ID(36287, 37276) };
		func(a_actor, a_on);
	}

	// ===== Ghost shield =====
	// The ghost flag only stops damage: the hit itself still lands (impact, blood, hit sounds, stagger). While the clone is ghosted
	// (sdtdoppelghost) hits are dropped before they land: melee through Precision's pre-hit callback, or the vanilla melee hit call
	// without Precision; arrows and spells pass through it (Precision's collision filter: projectile layers vs the clone's
	// collision group), as the intangible ghosts of Variadic Collision Dynamics. Read on havok / job threads: atomics only.

	std::atomic<RE::FormID>    g_guardId{ 0 };      // the clone, ghosted or not (0: none): friendly hits, mimic gate
	std::atomic<RE::FormID>    g_banishingId{ 0 };  // the clone burning away: its sheathe (StopCombat) is dropped, it goes with the blade out
	std::atomic<RE::FormID>    g_shieldId{ 0 };     // the ghosted clone (0: none)
	std::atomic<std::uint32_t> g_shieldGroup{ 0 };  // its collision system group (0: unknown, no 3D)

	bool Shielded(const RE::TESObjectREFR* a_target)
	{
		const auto id = g_shieldId.load(std::memory_order_relaxed);
		return id && a_target && a_target->GetFormID() == id;
	}

	bool Guarded(const RE::TESObjectREFR* a_target)
	{
		const auto id = g_guardId.load(std::memory_order_relaxed);
		return id && a_target && a_target->GetFormID() == id;
	}

	// stand guard (below): the clone shields the blocking player; read on havok / job threads
	std::atomic<bool>          g_stand{ false };
	std::atomic<std::uint32_t> g_standCloneGroup{ 0 };
	std::atomic<std::uint32_t> g_standPlayerGroup{ 0 };

	// no stagger / knockdown / paralysis: while ghosted, and while it guards (a block recoil would break the guard)
	bool Steady(const RE::TESObjectREFR* a_target) { return Shielded(a_target) || (g_stand.load(std::memory_order_relaxed) && Guarded(a_target)); }

	// ===== Friendly hits =====
	// The clone is a teammate, so its hits on the player and allies do no damage, but they still land (impact, blood, hit reaction).
	// Those hits are dropped like the shielded ones: the player always (sdtdoppelspareplayer), followers and everyone not hostile to
	// the player (sdtdoppelspareallies). The ally list is rebuilt on the main thread with the shield (tick); the hit hooks only read it.
	// Both ways: the player's melee hits on the clone are dropped too, ghost or not (DMC5: Vergil can't hit his doppelganger), and so
	// are the allies' (sdtdoppelspareallies).

	std::atomic<bool>        g_sparePlayer{ true };
	std::atomic<bool>        g_spareAllies{ true };
	std::atomic<bool>        g_standOn{ true };  // sdtdoppelstand
	std::atomic<std::int64_t> g_lastHitMs{ 0 };  // the player's last hit (TESHitEvent), ms since the clock's epoch: body double window
	Clock::time_point         g_cooldownEnd{};   // main thread: body double cooldown, no summon until then
	std::atomic<RE::FormID>   g_decoyId{ 0 };    // the exploded clone while its spells fly: none of their effects land on friends
	std::atomic<std::int64_t> g_decoyUntilMs{ 0 };

	std::int64_t NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

	// ===== Decoy friendly fire =====
	// MagicTarget::AddTarget (slot 1, not overridden by Actor) on Character and PlayerCharacter: an effect of the exploded clone's spells
	// (bolt, combustion, chain lightning; projectiles and explosions alike) is refused on the player, teammates and anyone not hostile to
	// the player, and on the clone itself.
	bool FriendOfPlayer(RE::TESObjectREFR* a_target)
	{
		auto* actor = a_target ? a_target->As<RE::Actor>() : nullptr;
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!actor || !player) {
			return false;
		}
		return actor == player || actor->GetFormID() == g_decoyId.load() || actor->IsPlayerTeammate() || !actor->IsHostileToActor(player);
	}

	template <int Kind>
	struct DecoyAddTarget
	{
		static bool thunk(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData& a_data)
		{
			const auto decoy = g_decoyId.load(std::memory_order_relaxed);
			if (decoy && a_data.caster && a_data.caster->GetFormID() == decoy && NowMs() < g_decoyUntilMs.load() &&
				FriendOfPlayer(a_this->GetTargetStatsObject())) {
				static std::atomic<int> logged{ 0 };
				if (logged++ < 10) {
					auto* t = a_this->GetTargetStatsObject();
					logger::info("doppel: body double: '{}' kept off {:08X}", a_data.magicItem ? a_data.magicItem->GetName() : "?",
						t ? t->GetFormID() : 0);
				}
				return false;
			}
			return func(a_this, a_data);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void InstallDecoyFilter()
	{
		REL::Relocation<std::uintptr_t> npc{ RE::VTABLE_Character[4] };  // [4] = the MagicTarget base (after REFR's 4)
		DecoyAddTarget<0>::func = npc.write_vfunc(0x1, DecoyAddTarget<0>::thunk);
		REL::Relocation<std::uintptr_t> pc{ RE::VTABLE_PlayerCharacter[4] };
		DecoyAddTarget<1>::func = pc.write_vfunc(0x1, DecoyAddTarget<1>::thunk);
		logger::info("doppel: body double friendly-fire filter installed");
	}
	std::shared_mutex        g_alliesLock;
	std::vector<RE::FormID>  g_allies;  // sorted
	std::atomic<std::size_t> g_alliesCount{ 0 };

	bool IsAlly(const RE::TESObjectREFR* a_ref)
	{
		if (!g_spareAllies.load(std::memory_order_relaxed) || !g_alliesCount.load(std::memory_order_relaxed)) {
			return false;
		}
		std::shared_lock lock{ g_alliesLock };
		return std::binary_search(g_allies.begin(), g_allies.end(), a_ref->GetFormID());
	}

	std::atomic<std::uint32_t> g_sparedHits{ 0 };  // player / ally hits on the clone dropped (count logged at the banish)

	bool Spared(const RE::Actor* a_attacker, const RE::TESObjectREFR* a_target)
	{
		if (!a_attacker || !a_target || a_target == a_attacker) {
			return false;
		}
		if (Guarded(a_target)) {  // a hit on the clone: from the player always, from allies with spareallies
			const bool spared = a_attacker->IsPlayerRef() || IsAlly(a_attacker);
			if (spared && g_sparedHits.fetch_add(1, std::memory_order_relaxed) == 0) {
				logger::info("doppel: {} hit on the clone dropped (first of this clone)", a_attacker->IsPlayerRef() ? "your" : "an ally's");
			}
			return spared;
		}
		if (!Guarded(a_attacker)) {
			return false;
		}
		if (a_target->IsPlayerRef()) {
			return g_sparePlayer.load(std::memory_order_relaxed);
		}
		return IsAlly(a_target);
	}

	// main thread: loaded actors that are followers, or not hostile to the player and not fighting the player or the clone
	void UpdateAllies(RE::Actor* a_clone)
	{
		std::vector<RE::FormID> allies;
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* lists = RE::ProcessLists::GetSingleton();
		if (a_clone && player && lists && g_spareAllies.load()) {
			const auto cloneTarget = a_clone->GetActorRuntimeData().currentCombatTarget.get();
			for (const auto& handle : lists->highActorHandles) {
				const auto ptr = handle.get();
				auto* actor = ptr.get();
				if (!actor || actor == a_clone || actor->IsDead() || actor == cloneTarget.get()) {
					continue;
				}
				const auto target = actor->GetActorRuntimeData().currentCombatTarget.get();
				if (target.get() == player || target.get() == a_clone) {
					continue;
				}
				if (actor->IsPlayerTeammate() || !actor->IsHostileToActor(player)) {
					allies.push_back(actor->GetFormID());
				}
			}
			std::ranges::sort(allies);
		}
		std::unique_lock lock{ g_alliesLock };
		g_allies.swap(allies);
		g_alliesCount = g_allies.size();
	}

	// main thread: follows the clone and its ghost flag (tick, menu change, banish)
	void UpdateShield(RE::Actor* a_clone)
	{
		Mimic::SetClone(a_clone);
		UpdateAllies(a_clone);
		if (const auto guard = a_clone ? a_clone->GetFormID() : 0; g_guardId.exchange(guard) != guard) {
			if (const auto n = g_sparedHits.exchange(0)) {
				logger::info("doppel: {} hit(s) of you / allies on the last clone dropped", n);
			}
			logger::info("doppel: clone guard {} ({:08X})", guard ? "on" : "off", guard);
		}
		RE::FormID    id = 0;
		std::uint32_t group = 0;
		if (a_clone && a_clone->IsGhost()) {
			id = a_clone->GetFormID();
			RE::CFilter filter{};
			a_clone->GetCollisionFilterInfo(filter);
			group = filter.GetSystemGroup();
		}
		const auto oldId = g_shieldId.exchange(id);
		const auto oldGroup = g_shieldGroup.exchange(group);
		if (oldId != id || oldGroup != group) {
			logger::info("doppel: ghost shield {} (clone {:08X}, collision group {:X})", id ? "on" : "off", id ? id : oldId, group);
		}
	}

	// the shown clone's ghost flag = the setting, or on while a hold lasts (1 s after the show; the player's SDT blast). Tick, menu, hold.
	Clock::time_point g_ghostHold{};
	Clock::time_point g_auraAfter{};  // the aura's membrane waits for the fade-in shader (only one membrane shows: it hid the fade-in)
	void TakeAura(RE::Actor* a_clone);
	void FillAuraLater(RE::FormID a_id, std::initializer_list<int> a_ms);

	void KeepGhost(RE::Actor* a_clone)
	{
		const bool want = (g_ghost.load() || Clock::now() < g_ghostHold) && !g_stand.load();  // the guard needs it hittable
		if (a_clone->IsGhost() != want) {
			SetGhost(a_clone, want);
			logger::info("doppel {:08X}: ghost {} ({})", a_clone->GetFormID(), a_clone->IsGhost() ? "on" : "off",
				g_ghost.load() ? "setting" : want ? "hold" : "setting; hold over");
		}
	}

	bool IsMissileLayer(std::uint32_t a_filterInfo)
	{
		using L = RE::COL_LAYER;
		switch (static_cast<L>(a_filterInfo & 0x7F)) {
		case L::kProjectile:
		case L::kSpell:
		case L::kConeProjectile:
		case L::kSpellExplosion:
			return true;
		default:
			return false;
		}
	}

	PRECISION_API::CollisionFilterComparisonResult ShieldFilter(RE::bhkCollisionFilter*, std::uint32_t a_infoA, std::uint32_t a_infoB)
	{
		const auto group = g_shieldGroup.load(std::memory_order_relaxed);
		bool       ignore = group && (((a_infoA >> 16) == group && IsMissileLayer(a_infoB)) || ((a_infoB >> 16) == group && IsMissileLayer(a_infoA)));
		if (!ignore && g_stand.load(std::memory_order_relaxed)) {  // guarding: the clone stands inside the player's space, no bump
			const auto clone = g_standCloneGroup.load(std::memory_order_relaxed);
			const auto player = g_standPlayerGroup.load(std::memory_order_relaxed);
			const auto a = a_infoA >> 16;
			const auto b = a_infoB >> 16;
			ignore = clone && player && ((a == clone && b == player) || (a == player && b == clone));
		}
		return ignore ? PRECISION_API::CollisionFilterComparisonResult::Ignore : PRECISION_API::CollisionFilterComparisonResult::Continue;
	}

	// vanilla melee hit (attacker, target, ...): the call in ID 37650/38603 that Simple Weapon Swing Parry and others also hook
	using MeleeHit_t = void (*)(RE::Actor*, RE::Actor*, std::int64_t, bool, void*);
	MeleeHit_t g_origMeleeHit = nullptr;

	void MeleeHit(RE::Actor* a_attacker, RE::Actor* a_target, std::int64_t a_unk1, bool a_unk2, void* a_unk3)
	{
		if (!Shielded(a_target) && !Spared(a_attacker, a_target)) {
			g_origMeleeHit(a_attacker, a_target, a_unk1, a_unk2, a_unk3);
		}
	}

	// Stagger and knockdown (only while ghosted, as the shield). Stagger: every source (hits, Precision, magic, shouts, other mods) ends
	// in the event staggerStart sent into the graph; it is dropped for the clone (IAnimationGraphManagerHolder::NotifyAnimationGraph,
	// Character vtable 3 slot 1, as OAR and others). Knockdown / ragdoll: AIProcess::KnockExplosion (force explosions, Unrelenting Force,
	// PushActorAway) is skipped for the clone, and so is the paralysis effect (Start ragdolls, Update keeps it, Finish gets up: all three
	// skipped, so the effect runs out doing nothing). With ghost off the clone is staggered and knocked down normally.
	struct NotifyGraph
	{
		static bool thunk(RE::IAnimationGraphManagerHolder* a_this, const RE::BSFixedString& a_event)
		{
			static const RE::BSFixedString stagger{ "staggerStart" };
			static const RE::BSFixedString unequip{ "Unequip" };
			if (const auto burning = g_banishingId.load(std::memory_order_relaxed); burning && a_event == unequip &&
				static_cast<RE::Character*>(a_this)->GetFormID() == burning) {
				return true;  // the banished clone keeps its weapon out (taunt end)
			}
			if (g_guardId.load(std::memory_order_relaxed) && Guarded(static_cast<RE::Character*>(a_this))) {
				if (a_event == stagger && Steady(static_cast<RE::Character*>(a_this))) {
					return true;  // "handled": the sender sees no failure
				}
				if (!Mimic::AllowCloneEvent(static_cast<RE::Character*>(a_this), a_event, g_ghost.load(std::memory_order_relaxed))) {
					return false;  // its own attack / block / dodge while the player acts, or a ghost's dodge: the AI sees a failed start
				}
			}
			return func(a_this, a_event);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	using KnockExplosion_t = void (*)(RE::AIProcess*, RE::Actor*, const RE::NiPoint3&, float);
	KnockExplosion_t g_origKnock = nullptr;

	void KnockExplosion(RE::AIProcess* a_process, RE::Actor* a_actor, const RE::NiPoint3& a_location, float a_magnitude)
	{
		if (Steady(a_actor)) {
			return;
		}
		if (g_decoyId.load() && NowMs() < g_decoyUntilMs.load() && FriendOfPlayer(a_actor)) {
			return;  // the decoy's cold blasts knock down by force: not the player or friends
		}
		g_origKnock(a_process, a_actor, a_location, a_magnitude);
	}

	// ParalysisEffect vfuncs: 0x04 Update, 0x14 Start, 0x15 Finish
	template <std::size_t Slot, class... Args>
	struct Paralysis
	{
		static void thunk(RE::ActiveEffect* a_this, Args... a_args)
		{
			if (!Steady(a_this->GetTargetActor())) {
				func(a_this, a_args...);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
		static void Install(REL::Relocation<std::uintptr_t>& a_vtbl) { func = a_vtbl.write_vfunc(Slot, thunk); }
	};

	void InstallGuard()
	{
		REL::Relocation<std::uintptr_t> paralysis{ RE::VTABLE_ParalysisEffect[0] };
		Paralysis<0x04, float>::Install(paralysis);
		Paralysis<0x14>::Install(paralysis);
		Paralysis<0x15>::Install(paralysis);
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_Character[3] };
		NotifyGraph::func = vtbl.write_vfunc(0x1, NotifyGraph::thunk);
		const REL::Relocation<std::uintptr_t> knock{ RELOCATION_ID(38858, 39895) };
		g_origKnock = reinterpret_cast<KnockExplosion_t>(clib_utilsQTR::write_prologue_hook(knock.address(), KnockExplosion));
		logger::info("doppel: stagger + paralysis guard installed, knockdown guard {}", g_origKnock ? "installed" : "FAILED");
	}

	void InstallShield()
	{
		const REL::Relocation<std::uintptr_t> site{ RELOCATION_ID(37650, 38603), REL::Relocate(0x38B, 0x45A) };
		if (*reinterpret_cast<const std::uint8_t*>(site.address()) != 0xE8) {
			logger::error("doppel: melee hit site holds no call; the ghost shield covers Precision hits only");
			return;
		}
		g_origMeleeHit = reinterpret_cast<MeleeHit_t>(SKSE::GetTrampoline().write_call<5>(site.address(), MeleeHit));
		logger::info("doppel: melee hit hook installed (ghost shield)");
	}

	void RegisterPrecision()
	{
		static bool done = false;
		if (done) {
			return;
		}
		auto* api = static_cast<PRECISION_API::IVPrecision1*>(PRECISION_API::RequestPluginAPI(PRECISION_API::InterfaceVersion::V1));
		if (!api) {
			return;
		}
		done = true;
		const auto handle = SKSE::GetPluginHandle();
		const auto hit = api->AddPreHitCallback(handle, [](const PRECISION_API::PrecisionHitData& a_hit) {
			PRECISION_API::PreHitCallbackReturn ret;
			ret.bIgnoreHit = Shielded(a_hit.target) || Spared(a_hit.attacker, a_hit.target);
			return ret;
		});
		const auto filter = api->AddCollisionFilterComparisonCallback(handle, ShieldFilter);
		logger::info("doppel: Precision ghost shield: pre-hit {}, collision filter {}", hit == PRECISION_API::APIResult::OK ? "ok" : "failed",
			filter == PRECISION_API::APIResult::OK ? "ok" : "failed");
	}

	// ===== Face tint =====
	// The player's face tint (skin tone, warpaint, dirt) lives on the PlayerCharacter, not on base 0x7: the clone's face renders
	// without it (pink). Copied onto the clone's face material after every head (re)build (Shadow Clone Jutsu, appearance.cpp).

	RE::BSLightingShaderMaterialFacegen* FaceMaterial(RE::BSGeometry* a_geometry)
	{
		auto* property = a_geometry ? a_geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
		auto* lighting = property ? netimmerse_cast<RE::BSLightingShaderProperty*>(property) : nullptr;
		auto* material = lighting ? lighting->material : nullptr;
		if (!material || material->GetFeature() != RE::BSShaderMaterial::Feature::kFaceGen) {
			return nullptr;
		}
		return static_cast<RE::BSLightingShaderMaterialFacegen*>(material);
	}

	bool CopyFaceTint(RE::Actor* a_clone)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* face = a_clone->GetFaceNodeSkinned();
		auto* own = player ? player->GetFaceNodeSkinned() : nullptr;
		if (!face || !own) {
			return false;
		}
		RE::NiPointer<RE::NiSourceTexture> tint;
		RE::BSVisit::TraverseScenegraphGeometries(own, [&](RE::BSGeometry* a_geo) {
			if (auto* m = FaceMaterial(a_geo); m && m->tintTexture) {
				tint = m->tintTexture;
				return RE::BSVisit::BSVisitControl::kStop;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		if (!tint) {
			return false;
		}
		int set = 0;
		RE::BSVisit::TraverseScenegraphGeometries(face, [&](RE::BSGeometry* a_geo) {
			if (auto* m = FaceMaterial(a_geo); m && m->tintTexture != tint) {
				m->tintTexture = tint;
				++set;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		return set > 0;
	}

	// ===== Loadout =====
	// The clone always holds what the player holds: worn armor, weapons, ammo, torch (with their extra data: enchantment, temper,
	// poison), both hand spells and the shout (never this mod's own). Copied at the summon; each equip change of the player is
	// mirrored (SyncGear, 150 ms after the last change), and the tick puts the player's hands and shout back whenever the clone's AI
	// switched to something else (it knows base 0x7's spells and every shout the player knows).

	struct Item
	{
		RE::TESBoundObject*  object = nullptr;
		std::int32_t         count = 1;
		bool                 left = false;
		RE::EnchantmentItem* enchantment = nullptr;
		std::uint16_t        charge = 0;
		bool                 removeOnUnequip = false;
		float                health = 1.0f;
		RE::AlchemyItem*     poison = nullptr;
		std::uint32_t        poisonCount = 0;
	};

	struct Loadout
	{
		std::vector<Item> items;
		RE::SpellItem*    spells[2]{};       // right, left
		RE::TESShout*     shout = nullptr;   // the player's equipped shout, unless it's this mod's
	};

	const char* NameOf(const RE::TESForm* a_form) { return a_form ? a_form->GetName() : "nothing"; }
	RE::FormID  IdOf(const RE::TESForm* a_form) { return a_form ? a_form->GetFormID() : 0; }

	bool IsGear(const RE::TESBoundObject* a_object)
	{
		return a_object->IsArmor() || a_object->IsWeapon() || a_object->IsAmmo() || a_object->Is(RE::FormType::Light);
	}

	// the hand slot for a one-handed weapon; two-handers, bows, shields and torches equip by their own slot
	const RE::BGSEquipSlot* HandSlot(const RE::TESBoundObject* a_object, bool a_left)
	{
		const auto* weap = a_object->As<RE::TESObjectWEAP>();
		if (!weap || weap->IsTwoHandedSword() || weap->IsTwoHandedAxe() || weap->IsBow() || weap->IsCrossbow()) {
			return nullptr;
		}
		return a_left ? g.leftSlot : g.rightSlot;
	}

	Item ItemOf(RE::TESBoundObject* a_object, RE::ExtraDataList* a_xList, std::int32_t a_count)
	{
		Item it{ .object = a_object, .count = a_count };
		it.left = a_xList->HasType<RE::ExtraWornLeft>();
		if (const auto* e = a_xList->GetByType<RE::ExtraEnchantment>()) {
			it.enchantment = e->enchantment;
			it.charge = e->charge;
			it.removeOnUnequip = e->removeOnUnequip;
		}
		if (const auto* h = a_xList->GetByType<RE::ExtraHealth>()) {
			it.health = h->health;
		}
		if (const auto* p = a_xList->GetByType<RE::ExtraPoison>()) {
			it.poison = p->poison;
			it.poisonCount = p->count;
		}
		return it;
	}

	// The game's ExtraDataList is 0x18 bytes on SE and 0x20 on AE 1.6.629+, but an SE+AE CommonLib build declares it smaller:
	// allocate the runtime's size
	RE::ExtraDataList* ExtraOf(const Item& a_item)
	{
		if (!a_item.enchantment && a_item.health == 1.0f && !a_item.poison) {
			return nullptr;
		}
		const bool wide = REL::Module::IsAE() && REL::Module::get().version().compare(SKSE::RUNTIME_SSE_1_6_629) != std::strong_ordering::less;
		const std::size_t size = std::max<std::size_t>(wide ? 0x20 : 0x18, sizeof(RE::ExtraDataList));
		void*             mem = RE::malloc(size);
		if (!mem) {
			return nullptr;
		}
		std::memset(mem, 0, size);
#pragma warning(suppress: 4291)  // placement new: the constructor doesn't throw
		auto* xList = new (mem) RE::ExtraDataList();
		if (a_item.enchantment) {
			xList->Add(new RE::ExtraEnchantment(a_item.enchantment, a_item.charge, a_item.removeOnUnequip));
		}
		if (a_item.health != 1.0f) {
			xList->Add(new RE::ExtraHealth(a_item.health));
		}
		if (a_item.poison) {
			xList->Add(new RE::ExtraPoison(a_item.poison, static_cast<std::int32_t>(a_item.poisonCount)));
		}
		return xList;
	}

	RE::TESShout* PlayerShout(RE::PlayerCharacter* a_player)
	{
		auto* power = a_player->GetActorRuntimeData().selectedPower;
		auto* shout = power ? power->As<RE::TESShout>() : nullptr;
		return shout != g.shout ? shout : nullptr;
	}

	Loadout ReadLoadout(RE::PlayerCharacter* a_player)
	{
		Loadout out;
		for (auto& [object, data] : a_player->GetInventory()) {
			auto& [count, entry] = data;
			if (!object || !entry || !entry->extraLists || !IsGear(object)) {
				continue;
			}
			for (auto* xList : *entry->extraLists) {
				if (xList && (xList->HasType<RE::ExtraWorn>() || xList->HasType<RE::ExtraWornLeft>())) {
					out.items.push_back(ItemOf(object, xList, object->IsAmmo() ? std::max(1, count) : 1));
				}
			}
		}
		for (int hand = 0; hand < 2; ++hand) {
			auto* magic = a_player->GetEquippedObject(hand == 1);
			out.spells[hand] = magic ? magic->As<RE::SpellItem>() : nullptr;
		}
		out.shout = PlayerShout(a_player);
		return out;
	}

	std::int32_t CountOf(RE::Actor* a_actor, const RE::TESBoundObject* a_object)
	{
		const auto inv = a_actor->GetInventory([a_object](RE::TESBoundObject& a_obj) { return &a_obj == a_object; });
		return inv.empty() ? 0 : inv.begin()->second.first;
	}

	// (object, left hand) of every worn instance
	std::vector<std::pair<RE::TESBoundObject*, bool>> Worn(RE::Actor* a_actor)
	{
		std::vector<std::pair<RE::TESBoundObject*, bool>> out;
		for (auto& [object, data] : a_actor->GetInventory()) {
			auto& [count, entry] = data;
			if (!object || count <= 0 || !entry || !entry->extraLists) {
				continue;
			}
			for (auto* xList : *entry->extraLists) {
				if (xList && xList->HasType<RE::ExtraWorn>()) {
					out.emplace_back(object, false);
				} else if (xList && xList->HasType<RE::ExtraWornLeft>()) {
					out.emplace_back(object, true);
				}
			}
		}
		return out;
	}

	// spells this mod gave the clone (AddSpell), taken again when the player no longer holds them; spells of base 0x7 can't be
	// given or taken per reference (AddSpell returns false for them), so they're never in here
	std::vector<RE::SpellItem*> g_handSpells;

	void GiveHandSpell(RE::Actor* a_clone, RE::SpellItem* a_spell)
	{
		if (std::ranges::find(g_handSpells, a_spell) == g_handSpells.end() && a_clone->AddSpell(a_spell)) {
			g_handSpells.push_back(a_spell);
		}
	}

	void DropOldHandSpells(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		std::erase_if(g_handSpells, [&](RE::SpellItem* a_spell) {
			if (a_player->GetEquippedObject(false) == a_spell || a_player->GetEquippedObject(true) == a_spell) {
				return false;
			}
			a_clone->RemoveSpell(a_spell);
			logger::info("doppel {:08X}: hand spell {:08X} \"{}\" taken (the player dropped it)", a_clone->GetFormID(), a_spell->GetFormID(),
				a_spell->GetName());
			return true;
		});
	}

	// at the summon: everything at once
	void Equip(RE::Actor* a_clone, const Loadout& a_loadout)
	{
		auto* equip = RE::ActorEquipManager::GetSingleton();
		for (const auto& it : a_loadout.items) {
			auto* xList = ExtraOf(it);
			a_clone->AddObjectToContainer(it.object, xList, it.count, nullptr);
			equip->EquipObject(a_clone, it.object, xList, it.object->IsAmmo() ? it.count : 1, HandSlot(it.object, it.left), false, true, false, false);
		}
		for (int hand = 0; hand < 2; ++hand) {
			if (auto* spell = a_loadout.spells[hand]) {
				GiveHandSpell(a_clone, spell);
				equip->EquipSpell(a_clone, spell, hand == 1 ? g.leftSlot : g.rightSlot);
			}
		}
		if (a_loadout.shout) {
			equip->EquipShout(a_clone, a_loadout.shout);
		}
	}

	// A hand of the clone that doesn't hold what the player's holds: equipped again. The equip lands a few frames later, so the same
	// mismatch isn't acted on again for a second; one that keeps coming back (something else empties the hand) only every 5 s.
	struct HandState
	{
		RE::TESForm*      want = nullptr;
		RE::TESForm*      have = nullptr;
		Clock::time_point retryAt{};
		int               repeats = 0;
	};
	HandState g_handState[3];  // right, left, voice

	bool Settled(int a_slot, RE::TESForm* a_want, RE::TESForm* a_have)
	{
		auto&      st = g_handState[a_slot];
		const auto now = Clock::now();
		const bool same = st.want == a_want && st.have == a_have;
		if (same && now < st.retryAt) {
			return true;
		}
		const int repeats = same && now - st.retryAt < std::chrono::seconds(3) ? st.repeats + 1 : 0;
		st = { a_want, a_have, now + std::chrono::seconds(repeats < 3 ? 1 : 5), repeats };
		return false;
	}

	// a_loose (the tick while the clone fights): the combat AI picks what goes in each hand (a spell into the sword hand to cast it,
	// the same spell in both hands, the sword back for melee) and an equip cancels a cast or swing in progress. Forcing the player's
	// exact hands every second stopped every cast and attack, so in combat any of the player's two hand items in
	// either hand is fine; only something the player doesn't hold (another spell of base 0x7) is put back.

	void SyncHand(RE::Actor* a_clone, RE::PlayerCharacter* a_player, bool a_left, const char* a_why, bool a_loose = false)
	{
		auto* want = a_player->GetEquippedObject(a_left);
		auto* have = a_clone->GetEquippedObject(a_left);
		// shields are armor: SyncGear puts them on
		if (want == have || (want && want->IsArmor()) || (have && have->IsArmor())) {
			return;
		}
		if (a_loose && have && (have == a_player->GetEquippedObject(false) || have == a_player->GetEquippedObject(true))) {
			return;
		}
		if (Settled(a_left ? 1 : 0, want, have)) {
			return;
		}
		auto* equip = RE::ActorEquipManager::GetSingleton();
		if (auto* spell = want ? want->As<RE::SpellItem>() : nullptr) {
			GiveHandSpell(a_clone, spell);
			equip->EquipSpell(a_clone, spell, a_left ? g.leftSlot : g.rightSlot);
		} else if (want && (want->IsWeapon() || want->Is(RE::FormType::Light))) {
			auto* object = static_cast<RE::TESBoundObject*>(want);
			if (CountOf(a_clone, object) <= 0) {
				return;  // not copied yet: SyncGear's turn
			}
			equip->EquipObject(a_clone, object, nullptr, 1, HandSlot(object, a_left), false, true, false, false);
		} else if (auto* held = have ? have->As<RE::SpellItem>() : nullptr) {
			CallMethod(a_clone, "Actor", "UnequipSpell", {}, static_cast<RE::SpellItem*>(held), static_cast<std::int32_t>(a_left ? 0 : 1));
		} else if (have && (have->IsWeapon() || have->Is(RE::FormType::Light))) {
			auto* object = static_cast<RE::TESBoundObject*>(have);
			equip->UnequipObject(a_clone, object, nullptr, 1, HandSlot(object, a_left), false, true, false, false);
		} else {
			return;
		}
		logger::info("doppel {:08X}: {} hand {:08X} \"{}\" -> {:08X} \"{}\" ({})", a_clone->GetFormID(), a_left ? "left" : "right", IdOf(have),
			NameOf(have), IdOf(want), NameOf(want), a_why);
	}

	void SyncShout(RE::Actor* a_clone, RE::PlayerCharacter* a_player, const char* a_why)
	{
		RE::TESForm* want = PlayerShout(a_player);
		auto*        have = a_clone->GetActorRuntimeData().selectedPower;
		if (want == have || Settled(2, want, have)) {
			return;
		}
		if (want) {
			RE::ActorEquipManager::GetSingleton()->EquipShout(a_clone, static_cast<RE::TESShout*>(want));
		} else if (auto* shout = have ? have->As<RE::TESShout>() : nullptr) {
			CallMethod(a_clone, "Actor", "UnequipShout", {}, static_cast<RE::TESShout*>(shout));
		} else {
			return;  // a power the AI picked: no shout for it anyway (shout score 0)
		}
		logger::info("doppel {:08X}: shout {:08X} \"{}\" -> {:08X} \"{}\" ({})", a_clone->GetFormID(), IdOf(have), NameOf(have), IdOf(want),
			NameOf(want), a_why);
	}

	// ===== Combat style =====
	// One style per loadout (the 1.3 styles csDoppel*, values of Shadow Clone Jutsu 2.0): bow or crossbow ->
	// ranged; a spell or staff and a melee weapon -> hybrid; spells / staffs only -> magic; both hands empty (fists) -> unarmed; else
	// (weapons, shield, torch) melee. Unarmed = melee with less blocking, no circling or strafing, more power attacks (the AI barely
	// attacked with fists); fist damage stays the player's.
	// Melee and ranged score magic 0, so the clone never casts with a sword in hand. Base 0x7 is the player's record: the style goes
	// on the clone's combat controller (whenever it enters combat and every tick). The shout score of all styles is 0 while the player
	// has no shout equipped (the clone knows every shout the player knows). The styles are this mod's own forms, used by the clone only.

	enum Style : int { kMelee, kMagic, kRanged, kHybrid, kUnarmed, kStyles };
	constexpr const char* kStyleName[] = { "melee", "magic", "ranged", "hybrid", "unarmed" };
	int                   g_style = -1;           // last logged
	float                 g_shoutMult[kStyles]{};  // the records' shout scores

	Style PickStyle(RE::PlayerCharacter* a_player)
	{
		bool melee = false, magic = false, ranged = false, empty = true;
		for (const bool left : { false, true }) {
			auto* form = a_player->GetEquippedObject(left);
			empty = empty && !form;
			if (form && form->Is(RE::FormType::Spell)) {
				magic = true;
			} else if (auto* weap = form ? form->As<RE::TESObjectWEAP>() : nullptr) {
				if (weap->IsBow() || weap->IsCrossbow()) {
					ranged = true;
				} else if (weap->IsStaff()) {
					magic = true;
				} else {
					melee = true;
				}
			}
		}
		return ranged ? kRanged : (magic && melee) ? kHybrid : magic ? kMagic : empty ? kUnarmed : kMelee;
	}

	void ApplyStyle(RE::Actor* a_clone, RE::PlayerCharacter* a_player, const char* a_why)
	{
		const auto style = PickStyle(a_player);
		const bool shout = PlayerShout(a_player) != nullptr;
		for (int i = 0; i < kStyles; ++i) {
			g.styles[i]->generalData.shoutScoreMult = shout ? g_shoutMult[i] : 0.0f;
		}
		// The combat inventory (the AI's weapon / spell candidates) is built at combat start, before the controller below gets our style.
		// With base 0x7's own style (none in Skyrim.esm -> DefaultCombatstyle 0x3D, no AllowDualWielding) a one-handed weapon gets a
		// right-hand candidate only (the dual-wield path 44889 needs race kCanDualWield + style kAllowDualWielding), and later rebuilds
		// never redo a known item (44879), so two of the same sword never fight. So base 0x7 carries the clone's style too: the controller
		// starts with it. The player has no combat controller; the field isn't saved (no change flag), so it is set again each session.
		if (auto* base = a_clone->GetActorBase(); base && base->combatStyle != g.styles[style]) {
			logger::info("doppel: base {:08X} combat style {:08X} -> {:08X} ({})", base->GetFormID(), base->combatStyle ? base->combatStyle->GetFormID() : 0,
				g.styles[style]->GetFormID(), a_why);
			base->combatStyle = g.styles[style];
		}
		auto*      controller = a_clone->GetActorRuntimeData().combatController;
		const bool set = controller && controller->combatStyle != g.styles[style];
		if (controller && std::string_view(a_why) == "combat start") {
			const auto* had = controller->combatStyle;
			logger::info("doppel {:08X}: combat start, controller style {:08X}{}", a_clone->GetFormID(), had ? had->GetFormID() : 0,
				had == g.styles[style] ? " (ours)" : had && had->flags.any(RE::TESCombatStyle::FLAG::kAllowDualWielding) ? " (dual)" : " (no dual)");
		}
		if (set) {
			controller->combatStyle = g.styles[style];
		}
		if (set || style != g_style) {
			g_style = style;
			logger::info("doppel {:08X}: combat style {} ({:08X}; shouts {}; {}; {})", a_clone->GetFormID(), kStyleName[style],
				g.styles[style]->GetFormID(), shout ? "on" : "off", controller ? "in combat, controller set" : "not in combat", a_why);
		}
	}

	// ===== Combat AI hand gate =====
	// The combat AI scores every weapon and spell it could hold, one candidate per item and hand (CombatInventoryItem: item +0x10,
	// equip slot +0x20, slot mask +0x28), and asks each candidate CheckShouldEquip (vfunc 0x0F, called from the inventory's equipment
	// update) before it can be chosen. For the clone only, a weapon or spell candidate passes only when it is the player's item in that
	// same hand, so the AI fights with exactly the player's hands (sword right, Flames left: swings right, casts left) and never swaps.
	// A spell without a use in this fight (a ward when no enemy casts) never becomes a candidate, and a hand without a candidate is emptied:
	// SyncHand filled it again, over and over. EmptySlot below refuses that; the AI counts the hand as done either way and fights on.
	// Runs on the AI threads: the player's hands and the clone's handle are published from the main thread (PublishHands).

	std::atomic<std::uint32_t> g_aiClone{ 0 };  // native handle of the clone while it's out (0 none)
	std::atomic<RE::TESForm*>  g_aiHand[2]{};   // the player's right, left hand
	bool                       g_aiGate = false;

	using ShouldEquip_t = bool (*)(RE::CombatInventoryItem*, RE::CombatController*);
	struct GateEntry
	{
		std::uintptr_t vtbl = 0;
		ShouldEquip_t  func = nullptr;
	};
	std::array<GateEntry, 40> g_gate{};  // filled once at Install
	std::size_t               g_gateCount = 0;

	std::mutex                                                 g_gateLogLock;
	std::set<std::tuple<RE::FormID, std::uint32_t, bool>>      g_gateLogged;  // (item, slot mask, allowed): logged once per summon

	void PublishHands(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		g_aiHand[0] = a_player->GetEquippedObject(false);
		g_aiHand[1] = a_player->GetEquippedObject(true);
		g_aiClone = a_clone ? a_clone->GetHandle().native_handle() : 0;
	}

	bool AllowedForClone(const RE::CombatInventoryItem* a_item)
	{
		auto* form = a_item->item;
		if (!form || !(form->Is(RE::FormType::Spell) || form->Is(RE::FormType::Weapon))) {
			return true;  // shields, torches, potions, scrolls, shouts: not hand choices of the player's loadout (gear sync / style)
		}
		auto*       right = g_aiHand[0].load();
		auto*       left = g_aiHand[1].load();
		const auto* slot = a_item->itemSlot.equipSlot;
		if (form->GetFormID() == 0x1F4) {
			// the engine's unarmed weapon (fists, both-hands slot): the player's empty hands read as nothing, so it was refused and the
			// clone had no weapon at all with empty hands
			if (slot == g.rightSlot) {
				return !right;
			}
			if (slot == g.leftSlot) {
				return !left;
			}
			return !right && !left;
		}
		if (slot == g.rightSlot) {
			return form == right;
		}
		if (slot == g.leftSlot) {
			return form == left;
		}
		return form == right || form == left;  // both hands (two-handers, bows) or either hand
	}

	const GateEntry* GateOf(const RE::CombatInventoryItem* a_item)
	{
		const auto vtbl = *reinterpret_cast<const std::uintptr_t*>(a_item);
		for (std::size_t i = 0; i < g_gateCount; ++i) {
			if (g_gate[i].vtbl == vtbl) {
				return &g_gate[i];
			}
		}
		return nullptr;  // unreachable: only patched vtables call the function below
	}

	bool IsCloneController(const RE::CombatController* a_controller)
	{
		const auto clone = g_aiClone.load();
		return clone && a_controller && a_controller->attackerHandle.native_handle() == clone;
	}

	bool ShouldEquip(RE::CombatInventoryItem* a_this, RE::CombatController* a_controller)
	{
		const auto* gate = GateOf(a_this);
		if (!gate) {
			return false;
		}
		if (!IsCloneController(a_controller)) {
			return gate->func(a_this, a_controller);
		}
		const bool allowed = AllowedForClone(a_this);
		if (auto* form = a_this->item) {
			std::scoped_lock lock(g_gateLogLock);
			if (g_gateLogged.size() < 64 && g_gateLogged.emplace(form->GetFormID(), a_this->itemSlot.slot, allowed).second) {
				const auto* slot = a_this->itemSlot.equipSlot;
				logger::info("doppel AI: candidate {:08X} \"{}\" slot {} (mask {:X}) {}", form->GetFormID(), form->GetName(),
					slot == g.rightSlot ? "right" : slot == g.leftSlot ? "left" : slot ? fmt::format("{:08X}", slot->GetFormID()) : "none",
					a_this->itemSlot.slot, allowed ? "allowed" : "refused");
			}
		}
		return allowed && gate->func(a_this, a_controller);
	}

	// Emptying a hand: ActorEquipManager's "unequip whatever is in this slot" (37949, 38905), which the combat AI's equip step calls for a
	// hand it has no candidate for. Refused for the clone while that hand holds what the player holds there.
	using EmptySlot_t = void (*)(RE::ActorEquipManager*, RE::Actor*, const RE::BGSEquipSlot*, bool);
	EmptySlot_t                g_origEmptySlot = nullptr;
	std::atomic<std::uint32_t> g_emptyRefused{ 0 };  // per summon

	void EmptySlot(RE::ActorEquipManager* a_manager, RE::Actor* a_actor, const RE::BGSEquipSlot* a_slot, bool a_flag)
	{
		const auto clone = g_aiClone.load();
		if (clone && a_actor && a_slot && (a_slot == g.leftSlot || a_slot == g.rightSlot) && a_actor->GetHandle().native_handle() == clone) {
			const bool left = a_slot == g.leftSlot;
			const auto* held = a_actor->GetEquippedObject(left);
			if (held && held == g_aiHand[left ? 1 : 0].load()) {
				if (g_emptyRefused.fetch_add(1) == 0) {
					logger::info("doppel AI: wanted to empty the {} hand, {:08X} \"{}\" kept (first of this clone)", left ? "left" : "right",
						held->GetFormID(), held->GetName());
				}
				return;
			}
		}
		g_origEmptySlot(a_manager, a_actor, a_slot, a_flag);
	}

	// Weapon pickup: with fists (the player's empty hands) the combat AI counts the clone as disarmed, and its acquire-weapon branch
	// (race flag kCanPickupItems) sent it across the fight to pick up a dropped weapon, which the gate above then refused, so it kept
	// looking and rarely attacked. CombatBehaviorContextAcquireWeapon::Enter
	// (46341, 47583) takes, for the clone, the engine's own exit when the race can't pick up (1.7.104 disasm): SetFailed + Ascend.
	using AcquireEnter_t = void (*)(RE::CombatBehaviorContextAcquireWeapon*);
	AcquireEnter_t             g_origAcquire = nullptr;
	std::atomic<std::uint32_t> g_pickupBlocked{ 0 };  // per summon

	void AcquireWeaponEnter(RE::CombatBehaviorContextAcquireWeapon* a_this)
	{
		const auto clone = g_aiClone.load();
		auto*      controller = clone ? RE::CombatBehaviorController::GetCurrentCombatController() : nullptr;
		auto*      thread = controller ? RE::GetStaticTLSData()->combatAIThread : nullptr;
		if (!thread || controller->attackerHandle.native_handle() != clone) {
			g_origAcquire(a_this);
			return;
		}
		if (g_pickupBlocked.fetch_add(1) == 0) {
			logger::info("doppel AI: weapon pickup refused (first of this clone)");
		}
		thread->SetFailed(true);
		thread->Ascend();
	}

	void InstallGate()
	{
		const REL::Relocation<std::uintptr_t> acquire{ RELOCATION_ID(46341, 47583) };
		g_origAcquire = reinterpret_cast<AcquireEnter_t>(clib_utilsQTR::write_prologue_hook(acquire.address(), AcquireWeaponEnter));
		logger::info("doppel: weapon pickup guard {}", g_origAcquire ? "installed" : "FAILED");
		const REL::Relocation<std::uintptr_t> empty{ RELOCATION_ID(37949, 38905) };
		g_origEmptySlot = reinterpret_cast<EmptySlot_t>(clib_utilsQTR::write_prologue_hook(empty.address(), EmptySlot));
		logger::info("doppel: empty hand guard {}", g_origEmptySlot ? "installed" : "FAILED");
		// slot 0x0F of every weapon / spell / staff candidate class (verified on 1.7.104)
		const std::array<REL::VariantID, 1>* vtbls[] = {
			&RE::VTABLE_CombatInventoryItemMelee,
			&RE::VTABLE_CombatInventoryItemRanged,
			&RE::VTABLE_CombatInventoryItemMagic,
			&RE::VTABLE_CombatInventoryItemStaff,
#define VSDT_CASTER(c)                                                                \
	&RE::VTABLE_CombatInventoryItemMagicT_CombatInventoryItemMagic_CombatMagicCaster##c##_, \
		&RE::VTABLE_CombatInventoryItemMagicT_CombatInventoryItemStaff_CombatMagicCaster##c##_,
			VSDT_CASTER(Armor) VSDT_CASTER(BoundItem) VSDT_CASTER(Cloak) VSDT_CASTER(Disarm) VSDT_CASTER(Invisibility) VSDT_CASTER(Light)
				VSDT_CASTER(Offensive) VSDT_CASTER(Paralyze) VSDT_CASTER(Reanimate) VSDT_CASTER(Restore) VSDT_CASTER(Script)
					VSDT_CASTER(Stagger) VSDT_CASTER(Summon) VSDT_CASTER(TargetEffect) VSDT_CASTER(Ward)
#undef VSDT_CASTER
		};
		static_assert(std::size(vtbls) <= std::tuple_size_v<decltype(g_gate)>);
		for (const auto* id : vtbls) {
			REL::Relocation<std::uintptr_t> vtbl{ (*id)[0] };
			auto&                           e = g_gate[g_gateCount++];
			e.vtbl = vtbl.address();
			e.func = reinterpret_cast<ShouldEquip_t>(vtbl.write_vfunc(0x0F, ShouldEquip));
		}
		g_aiGate = true;
		logger::info("doppel: combat AI hand gate installed ({} candidate classes, CheckShouldEquip 0x0F)", g_gateCount);
	}

	// the player's equip change: worn gear and ammo first (copy / remove), then hands, shout, hand spells and style
	void SyncGear(RE::Actor* a_clone, RE::PlayerCharacter* a_player, const char* a_why)
	{
		PublishHands(a_clone, a_player);
		const auto want = ReadLoadout(a_player);
		int        removed = 0, equipped = 0;
		for (auto& [object, data] : a_clone->GetInventory()) {
			if (object && data.first > 0 && IsGear(object) && std::ranges::none_of(want.items, [object](const Item& it) { return it.object == object; })) {
				a_clone->RemoveItem(object, data.first, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
				++removed;
			}
		}
		auto  worn = Worn(a_clone);
		auto* equip = RE::ActorEquipManager::GetSingleton();
		for (const auto& it : want.items) {
			if (auto w = std::ranges::find(worn, std::pair{ it.object, it.left }); w != worn.end()) {
				worn.erase(w);
				continue;
			}
			const auto need = it.object->IsAmmo() ? 1 :
			                                        static_cast<std::int32_t>(std::ranges::count_if(want.items, [&](const Item& o) { return o.object == it.object; }));
			RE::ExtraDataList* xList = nullptr;
			if (CountOf(a_clone, it.object) < need) {
				xList = ExtraOf(it);
				a_clone->AddObjectToContainer(it.object, xList, it.count, nullptr);
			}
			equip->EquipObject(a_clone, it.object, xList, it.object->IsAmmo() ? it.count : 1, HandSlot(it.object, it.left), false, true, false, false);
			++equipped;
		}
		for (const bool left : { false, true }) {
			SyncHand(a_clone, a_player, left, a_why);
		}
		SyncShout(a_clone, a_player, a_why);
		DropOldHandSpells(a_clone, a_player);
		ApplyStyle(a_clone, a_player, a_why);
		if (removed || equipped) {
			logger::info("doppel {:08X}: gear synced ({}): {} removed, {} equipped", a_clone->GetFormID(), a_why, removed, equipped);
		}
	}

	// whatever the clone has that isn't a copy of the player's gear (base 0x7's container, distributed items): removed
	void RemoveForeignItems(RE::Actor* a_clone, const Loadout& a_loadout)
	{
		for (auto& [object, data] : a_clone->GetInventory()) {
			if (!object || data.first <= 0) {
				continue;
			}
			if (std::ranges::none_of(a_loadout.items, [object](const Item& it) { return it.object == object; })) {
				logger::info("doppel {:08X}: foreign item {:08X} \"{}\" x{} removed", a_clone->GetFormID(), object->GetFormID(), object->GetName(),
					data.first);
				a_clone->RemoveItem(object, data.first, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
			}
		}
	}

	// ===== Stats =====
	// The player's current values forced onto the clone once at the summon (carries perk, spell and set bonuses; 1.3's vsdtcopystats).

	constexpr AV kCopied[] = { AV::kOneHanded, AV::kTwoHanded, AV::kArchery, AV::kBlock, AV::kHeavyArmor, AV::kLightArmor, AV::kSneak,
		AV::kAlteration, AV::kConjuration, AV::kDestruction, AV::kIllusion, AV::kRestoration, AV::kDamageResist, AV::kPoisonResist,
		AV::kResistFire, AV::kResistShock, AV::kResistFrost, AV::kResistMagic, AV::kOneHandedModifier, AV::kTwoHandedModifier,
		AV::kMarksmanModifier, AV::kBlockModifier, AV::kOneHandedPowerModifier, AV::kTwoHandedPowerModifier, AV::kMarksmanPowerModifier,
		AV::kAlterationModifier, AV::kConjurationModifier, AV::kDestructionModifier, AV::kIllusionModifier, AV::kRestorationModifier,
		AV::kAlterationPowerModifier, AV::kConjurationPowerModifier, AV::kDestructionPowerModifier, AV::kIllusionPowerModifier,
		AV::kRestorationPowerModifier, AV::kWeaponSpeedMult, AV::kLeftWeaponSpeedMultiply, AV::kUnarmedDamage, AV::kCriticalChance,
		AV::kAttackDamageMult, AV::kSpeedMult, AV::kMagickaRate, AV::kStaminaRate, AV::kHealRate };

	void ForceAV(RE::Actor* a_actor, AV a_av, float a_value)
	{
		const float delta = a_value - Value(a_actor, a_av);
		if (std::abs(delta) > 0.001f) {
			a_actor->AsActorValueOwner()->ModBaseActorValue(a_av, delta);
		}
	}

	void CopyStats(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		for (const auto av : kCopied) {
			ForceAV(a_clone, av, Value(a_player, av));
		}
		// H/M/S by the permanent value (base + abilities), so an ability the clone has as well (copied perks) doesn't count twice
		auto* avs = a_clone->AsActorValueOwner();
		for (const auto av : { AV::kHealth, AV::kMagicka, AV::kStamina }) {
			const float delta = a_player->AsActorValueOwner()->GetPermanentActorValue(av) - avs->GetPermanentActorValue(av);
			if (std::abs(delta) > 0.001f) {
				avs->ModBaseActorValue(av, delta);
			}
			avs->RestoreActorValue(av, 100000.0f);  // full
		}
	}

	// ===== Perks =====
	// The player's perks onto the clone. An NPC's Actor::AddPerk is empty (1.7.104: `ret`); an NPC's perks are its base's
	// rank array, applied into its AI process at init. So each entry is applied on its own (BGSPerkEntry::ApplyPerkEntry: entry points into
	// the clone's process lists, abilities as spells added to the reference). All of it lives on the clone and goes with it.
	// Skipped: perks base 0x7 already gives it, quest entries, abilities with script effects (other mods' player scripts) or value
	// modifiers (CopyStats carries those already; they would count twice). HasPerk conditions on the clone stay false.
	bool OnBase(const RE::TESNPC* a_npc, const RE::BGSPerk* a_perk)
	{
		for (std::uint32_t i = 0; a_npc && i < a_npc->perkCount; ++i) {
			if (a_npc->perks[i].perk == a_perk) {
				return true;
			}
		}
		return false;
	}

	bool CopiedAbility(const RE::SpellItem* a_spell)
	{
		using Arch = RE::EffectArchetypes::ArchetypeID;
		return a_spell && std::ranges::none_of(a_spell->effects, [](const RE::Effect* a_effect) {
			const auto* base = a_effect ? a_effect->baseEffect : nullptr;
			return !base || base->HasArchetype(Arch::kScript) || base->HasArchetype(Arch::kValueModifier) ||
			       base->HasArchetype(Arch::kPeakValueModifier) || base->HasArchetype(Arch::kDualValueModifier);
		});
	}

	void CopyPerks(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		const auto* npc = a_clone->GetActorBase();
		int         perks = 0, entries = 0, onBase = 0, skipped = 0;
		for (auto* perk : a_player->GetPlayerRuntimeData().perks) {
			if (!perk) {
				continue;
			}
			if (OnBase(npc, perk)) {
				++onBase;
				continue;
			}
			bool any = false;
			for (auto* entry : perk->perkEntries) {
				if (!entry) {
					continue;
				}
				const auto type = entry->GetType();
				if (type == RE::PERK_ENTRY_TYPE::kEntryPoint ||
					(type == RE::PERK_ENTRY_TYPE::kAbility && CopiedAbility(static_cast<RE::BGSAbilityPerkEntry*>(entry)->ability))) {
					entry->ApplyPerkEntry(a_clone);
					++entries;
					any = true;
				} else {
					++skipped;
				}
			}
			perks += any;
		}
		logger::info("doppel {:08X}: {} perk(s) copied ({} entries; {} skipped: quest, scripted or value abilities; {} already on the base)",
			a_clone->GetFormID(), perks, entries, skipped, onBase);
	}

	// ===== Placement =====

	// beside the player (1.3's DoppelRecall: sdtdoppeldistance to the right, 50 in combat), facing the player's way
	RE::NiPoint3 SpotBeside(RE::PlayerCharacter* a_player)
	{
		const float dist = a_player->IsInCombat() ? 50.0f : g_distance.load();
		const float z = a_player->GetAngleZ();
		auto        pos = a_player->GetPosition();
		pos.x += std::cos(z) * dist;
		pos.y -= std::sin(z) * dist;
		return pos;
	}

	// ===== Sync hold (1.3's held sync key) =====
	void KeepPackage(RE::Actor* a_clone);
	// Recall key held: the shown clone's movement controller is driven by the player's controls (as Papyrus SetPlayerControls; AI kept
	// on so its 3D and graph update), it turns with the player (not while the player attacks: the mimic faces the target then), and its
	// own combat AI makes no moves (the mimic copies yours). Let go: AI-driven again.
	bool              g_syncHeld = false;
	bool              g_syncControls = false;  // the clone's movement is controls-driven (not in hold-to-pause)
	std::uint32_t     g_syncRun = 0;
	constexpr int     kSyncStepMs = 16;

	void SyncEnd(RE::Actor* a_clone, const char* a_why)
	{
		if (!g_syncHeld) {
			return;
		}
		g_syncHeld = false;
		Mimic::SetSyncHeld(false);
		const bool controls = std::exchange(g_syncControls, false);
		if (a_clone && controls) {
			a_clone->SetPlayerControls(false);
			a_clone->EnableAI(true);
			KeepPackage(a_clone);
			a_clone->EvaluatePackage(true, false);
		}
		logger::info("doppel: sync off ({})", a_why);
	}

	// while the sync key is held: locked on (TDM), the clone faces your target from where it stands; else your heading
	void SyncFace(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		const auto target = Mimic::LockOnTarget();
		if (target && target.get() != a_clone) {
			const auto d = target->GetPosition() - a_clone->GetPosition();
			a_clone->SetHeading(std::atan2(d.x, d.y));
		} else if (a_player->AsActorState()->GetAttackState() == RE::ATTACK_STATE_ENUM::kNone) {
			a_clone->SetHeading(a_player->GetHeading(false));
		}
	}

	void SyncStep(std::uint32_t a_run)
	{
		auto* clone = CloneRef(g_clone);
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_syncHeld || !g_syncControls || a_run != g_syncRun) {
			return;
		}
		if (!clone || !player || !g_revealed || clone->IsDead() || !clone->Get3D(false)) {
			SyncEnd(clone, "clone gone");
			return;
		}
		SyncFace(clone, player);
		Later(kSyncStepMs, [a_run]() { SyncStep(a_run); });
	}

	void Recall(RE::Actor* a_clone, RE::PlayerCharacter* a_player, const char* a_why)
	{
		a_clone->MoveTo(a_player);
		a_clone->SetPosition(SpotBeside(a_player), true);
		// locked on (TDM): it faces your target, else your heading
		const auto target = Mimic::LockOnTarget();
		if (target && target.get() != a_clone) {
			const auto d = target->GetPosition() - a_clone->GetPosition();
			a_clone->SetHeading(std::atan2(d.x, d.y));
		} else {
			a_clone->SetHeading(a_player->GetHeading(false));
		}
		logger::info("doppel {:08X}: recalled to the player ({}){}", a_clone->GetFormID(), a_why,
			target ? std::format(", facing your target {:08X}", target->GetFormID()) : std::string());
	}

	// ===== Follow =====
	// Base 0x7 has no follow package and must not get one: the clone's own reference carries doppel_simple (follow the player) as a
	// created package, put again whenever the AI dropped it outside combat. UNVERIFIED in game: how long the engine keeps it.

	void KeepPackage(RE::Actor* a_clone)
	{
		if (!g.package || a_clone->IsInCombat() || a_clone->IsDead()) {
			return;
		}
		auto* current = a_clone->GetCurrentPackage();
		if (current == g.package) {
			return;
		}
		a_clone->PutCreatedPackage(g.package, true, false, true);
		auto* now = a_clone->GetCurrentPackage();
		if (!g_packageLogged || now != g.package) {
			g_packageLogged = true;
			logger::info("doppel {:08X}: follow package put (was {:08X}, now {:08X})", a_clone->GetFormID(), current ? current->GetFormID() : 0,
				now ? now->GetFormID() : 0);
		}
	}

	// ===== AI =====
	// Aggression 0 (unaggressive: never attacks on sight; 1.3 had 1), Assistance 2 (helps friends and allies), Confidence 4 (foolhardy:
	// never flees). Set on the clone's reference as Papyrus SetActorValue does; the player's own values are logged beside them to show
	// base 0x7 stays untouched. Whoever fights the player is attacked by Defend; fear and frenzy are dispelled at once.

	void SetAI(RE::Actor* a_clone)
	{
		auto* avs = a_clone->AsActorValueOwner();
		avs->SetBaseActorValue(AV::kAggression, 0.0f);
		avs->SetBaseActorValue(AV::kAssistance, 2.0f);
		avs->SetBaseActorValue(AV::kConfidence, 4.0f);
		auto* player = RE::PlayerCharacter::GetSingleton();
		logger::info("doppel {:08X}: AI aggression/assistance/confidence {:.0f}/{:.0f}/{:.0f} (player {:.0f}/{:.0f}/{:.0f})", a_clone->GetFormID(),
			Value(a_clone, AV::kAggression), Value(a_clone, AV::kAssistance), Value(a_clone, AV::kConfidence), Value(player, AV::kAggression),
			Value(player, AV::kAssistance), Value(player, AV::kConfidence));
	}

	// a live actor in combat with the player, not one of the player's side
	bool IsPlayerAttacker(RE::Actor* a_actor)
	{
		return a_actor && !a_actor->IsPlayerRef() && !a_actor->IsDead() && a_actor->GetFormID() != g_clone && !a_actor->IsPlayerTeammate() &&
		       !a_actor->IsCommandedActor() && a_actor->IsInCombat() &&
		       a_actor->GetActorRuntimeData().currentCombatTarget.get().get() == RE::PlayerCharacter::GetSingleton();
	}

	// the clone, idle and shown, attacks a_attacker (or the nearest actor fighting the player); a fighting clone keeps its target
	void Defend(RE::Actor* a_clone, RE::Actor* a_attacker, const char* a_why)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_revealed || !player || g_taunt || a_clone->IsDead() || a_clone->IsInCombat()) {
			return;
		}
		if (!a_attacker) {
			float best = 4096.0f;
			RE::ProcessLists::GetSingleton()->ForAllActors([&](RE::Actor* a_actor) {
				if (IsPlayerAttacker(a_actor)) {
					if (const float d = a_actor->GetPosition().GetDistance(player->GetPosition()); d < best) {
						best = d;
						a_attacker = a_actor;
					}
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		if (!IsPlayerAttacker(a_attacker)) {
			return;
		}
		CallMethod(a_clone, "Actor", "StartCombat", {}, static_cast<RE::Actor*>(a_attacker));
		logger::info("doppel {:08X}: attacks {:08X} '{}' (in combat with the player; {})", a_clone->GetFormID(), a_attacker->GetFormID(),
			a_attacker->GetName(), a_why);
	}

	// fear (would make it flee) and frenzy (would turn it on anyone) are dispelled
	class FindUnwanted final : public RE::MagicTarget::ForEachActiveEffectVisitor
	{
	public:
		RE::BSContainer::ForEachResult Accept(RE::ActiveEffect* a_effect) override
		{
			const auto* base = a_effect ? a_effect->GetBaseObject() : nullptr;
			if (base && !a_effect->flags.any(RE::ActiveEffect::Flag::kDispelled) &&
				(base->HasArchetype(RE::EffectSetting::Archetype::kDemoralize) || base->HasArchetype(RE::EffectSetting::Archetype::kFrenzy))) {
				found.push_back(a_effect);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		}

		std::vector<RE::ActiveEffect*> found;
	};

	void DispelUnwanted(RE::Actor* a_clone)
	{
		FindUnwanted v;
		a_clone->AsMagicTarget()->VisitEffects(v);
		for (auto* effect : v.found) {
			logger::info("doppel {:08X}: {} effect {:08X} dispelled", a_clone->GetFormID(),
				effect->GetBaseObject()->HasArchetype(RE::EffectSetting::Archetype::kDemoralize) ? "fear" : "frenzy", effect->GetBaseObject()->GetFormID());
			effect->Dispel(true);
		}
	}

	// ===== Devil form =====
	// The clone's form: the kind chosen at the tap. With "mimic SDT" on, every change of the player's form (any cause: clip, duration,
	// magicka, Dante's form) is copied, silently (the player's own transformation brings the flash and sound). Off: the kind stays.
	// Whatever else takes the clone's form away is undone. A change waits 1 s before the next (the ability applies a frame later).

	Clock::time_point g_formWait{};
	void              ApplyLook(RE::Actor* a_clone);

	void KeepForm(RE::Actor* a_clone, RE::PlayerCharacter* a_player)
	{
		const bool player = Transform::IsTransformed(a_player);
		if (player != g_playerForm) {
			g_playerForm = player;
			if (g_mimic.load() && g_cloneForm != player) {
				g_cloneForm = player;
				logger::info("doppel {:08X}: the player {}; the clone follows", a_clone->GetFormID(), player ? "transformed" : "untransformed");
			}
		}
		if (Transform::IsTransformed(a_clone) == g_cloneForm || Clock::now() < g_formWait) {
			return;
		}
		g_formWait = Clock::now() + std::chrono::seconds(1);
		if (g_cloneForm) {
			Transform::Activate(a_clone, true, true, 450);  // grows over the player's fade-in time
		} else {
			Transform::Deactivate(a_clone, true, 150);  // shrinks fast, as the player's
		}
		const auto id = a_clone->GetFormID();
		Later(100, [id]() {  // the costume's 3D: half-transparent as the rest
			if (auto* c = CloneRef(id); c && id == g_clone && g_summoned && c->Is3DLoaded()) {
				ApplyLook(c);
			}
		});
		// the costume swap rebuilds the body parts; the aura's membrane stays on the old geometry: give it again
		Later(250, [id]() {
			auto* c = CloneRef(id);
			if (!c || id != g_clone || !g_summoned || !g_revealed || Clock::now() < g_auraAfter) {
				return;
			}
			TakeAura(c);
			Later(100, [id]() {
				if (auto* d = CloneRef(id); d && id == g_clone && g_summoned && g_revealed) {
					Give(d, g.auraSpell);
					logger::info("doppel {:08X}: aura given again after the form change (effect live {})", id, Has(d, g.auraEffect));
					FillAuraLater(id, { 150, 500 });
				}
			});
		});
	}

	// ===== Aura =====
	// One membrane per geometry: a part still held by another effect shader when the aura is given stays without blue (head, hands,
	// boots in human form). Fill passes put the aura's shader once more on the whole clone; it lands only on the parts that
	// have none, so the covered ones don't blink. Fills are stopped with the aura.
	void FillAura(RE::FormID a_id, int a_pass)
	{
		auto* c = CloneRef(a_id);
		if (!c || a_id != g_clone || !g_summoned || !g_revealed || !g.aura || !Has(c, g.auraEffect) || !c->Is3DLoaded()) {
			return;
		}
		c->ApplyEffectShader(g.aura, 1.0e6f);  // return value unusable on 1.7.104
		if (a_pass == 0) {
			logger::info("doppel {:08X}: aura fill passes started", a_id);
		}
	}

	void FillAuraLater(RE::FormID a_id, std::initializer_list<int> a_ms)
	{
		int pass = 0;
		for (const int ms : a_ms) {
			Later(ms, [a_id, pass]() { FillAura(a_id, pass); });
			++pass;
		}
	}

	// the aura ability off, and every shader of it on the clone (the fills' too)
	void TakeAura(RE::Actor* a_clone)
	{
		Take(a_clone, g.auraSpell, g.auraEffect);
		if (!g.aura) {
			return;
		}
		RE::ProcessLists::GetSingleton()->ForEachShaderEffect([&](RE::ShaderReferenceEffect* a_effect) {
			if (a_effect && !a_effect->finished && a_effect->effectData == g.aura && a_effect->target.get().get() == a_clone) {
				a_effect->finished = true;
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
	}

	// The clone's visuals (blue membrane vsdtdoppelshader + the blue flame art object) come from vsdtdoppelfxSP, given when the clone
	// shows: an effect shader also draws on a clone at alpha 0 (a blue outline at the summon tap). Order as 1.3
	// (vsdtsummon): alpha 0 -> visuals spell -> devil form -> alpha 0.5; visuals after the alpha made the clone solid blue in 1.3.
	// The devil form now comes before the visuals (it must be drawn while the clone is invisible); the mode spell carries no visuals on
	// the clone (its cost effect with vsdtshader skips an actor with vsdtdoppelMGEF, given first).

	bool HasShader(RE::Actor* a_actor, const RE::TESEffectShader* a_shader)
	{
		bool found = false;
		RE::ProcessLists::GetSingleton()->ForEachShaderEffect([&](RE::ShaderReferenceEffect* a_effect) {
			if (a_effect && !a_effect->finished && a_effect->effectData == a_shader && a_effect->target.get().get() == a_actor) {
				found = true;
				return RE::BSContainer::ForEachResult::kStop;
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		return found;
	}

	// the visuals ability on (again, if the AI or a reload dropped it); a shader lost while the ability stays is only logged:
	// putting it on directly would come after the alpha (the 1.3 order bug)
	void KeepAura(RE::Actor* a_clone, bool a_log)
	{
		if (!Has(a_clone, g.auraEffect)) {
			const int fades = Visual::FinishFades(a_clone);  // the fade-in's own fade-out held parts (head, hands, boots without blue)
			Give(a_clone, g.auraSpell);
			if (fades) {
				logger::info("doppel {:08X}: {} fade shader(s) ended before the aura", a_clone->GetFormID(), fades);
			}
			logger::info("doppel {:08X}: aura {} (effect live {})", a_clone->GetFormID(), a_log ? "on" : "on again", Has(a_clone, g.auraEffect));
			// parts another shader still holds get the aura from the fill passes as they come free
			FillAuraLater(a_clone->GetFormID(), { 60, 300, 650, 1000, 1400 });
			return;
		}
		if (!a_clone->Is3DLoaded() || !g.aura) {
			return;
		}
		const bool shader = HasShader(a_clone, g.aura);
		if (!shader && !g_auraLost) {
			g_auraLost = true;
			logger::warn("doppel {:08X}: aura effect live, its shader is gone (3D reload?)", a_clone->GetFormID());
		} else if (a_log) {
			logger::info("doppel {:08X}: aura already on (shader {})", a_clone->GetFormID(), shader);
		}
	}

	// the SDT spark aura while the clone is in devil form (the mode spell's own sparks skip the clone: vsdtcost3MGEF's condition)
	void KeepSparks(RE::Actor* a_clone)
	{
		if (!g.sparksSpell || !g.sparksEffect) {
			return;
		}
		const bool want = g_revealed && Transform::IsTransformed(a_clone);
		if (want != Has(a_clone, g.sparksEffect)) {
			if (want) {
				Give(a_clone, g.sparksSpell);
			} else {
				Take(a_clone, g.sparksSpell, g.sparksEffect);
			}
			logger::info("doppel {:08X}: devil sparks {}", a_clone->GetFormID(), want ? "on" : "off");
		}
	}

	// ===== Light =====
	// a dim blue point light on the shown clone, both forms: the vanilla projectile light Blade Waves uses
	// (MagicLightIllusionNegProjectile01 07479B) made dynamic on a node at chest height, coloured as the ghost membrane's fill
	// (vsdtdoppelshader 60,190,225); put again when the clone's 3D is rebuilt, faded out with the banish dissolve
	constexpr float       kLightRadius = 250.0f;
	constexpr float       kLightFade = 0.6f;  // intensity
	constexpr float       kLightHeight = 90.0f;
	constexpr RE::NiColor kLightColor{ 60.0f / 255.0f, 190.0f / 255.0f, 225.0f / 255.0f };

	struct CloneLight
	{
		RE::NiPointer<RE::NiNode>  node;
		RE::NiPointer<RE::NiLight> light;
		RE::FormID                 owner = 0;
		RE::NiAVObject*            root = nullptr;  // compared only, never used
		std::uint32_t              fadeRun = 0;     // a fade-out running for this light
	};
	CloneLight    g_light;
	std::uint32_t g_lightFades = 0;

	void Unlight(const char* a_why)
	{
		if (!g_light.light && !g_light.node) {
			return;
		}
		if (g_light.light) {
			if (auto* shadows = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
				shadows->RemoveLight(g_light.light.get());
			}
			if (auto* parent = g_light.light->parent) {
				parent->DetachChild(g_light.light.get());
			}
		}
		if (g_light.node && g_light.node->parent) {
			g_light.node->parent->DetachChild(g_light.node.get());
		}
		logger::info("doppel {:08X}: light off ({})", g_light.owner, a_why);
		g_light = {};
	}

	void KeepLight(RE::Actor* a_clone)
	{
		auto* root = a_clone->Get3D(false);
		if (g_light.light && g_light.owner == a_clone->GetFormID() && g_light.root == root && g_light.node && g_light.node->parent == root) {
			return;
		}
		if (g_light.fadeRun && g_light.owner == a_clone->GetFormID()) {
			return;  // fading out with the banish
		}
		Unlight(g_light.owner == a_clone->GetFormID() ? "3D rebuilt" : "other clone");
		auto* node = root ? root->AsNode() : nullptr;
		static auto* base = [] {
			auto* data = RE::TESDataHandler::GetSingleton();
			return data ? data->LookupForm<RE::TESObjectLIGH>(0x07479B, "Skyrim.esm") : nullptr;
		}();
		if (!node || !base) {
			return;
		}
		RE::NiPointer<RE::NiNode> holder{ RE::NiNode::Create(0) };
		holder->local.translate.z = kLightHeight;
		node->AttachChild(holder.get(), true);
		RE::NiPointer<RE::NiLight> light{ base->GenDynamic(a_clone, holder.get(), 1, 1, 0) };
		if (!light) {
			node->DetachChild(holder.get());
			logger::warn("doppel {:08X}: no light (GenDynamic failed)", a_clone->GetFormID());
			return;
		}
		auto& data = light->GetLightRuntimeData();
		data.diffuse = kLightColor;
		data.radius = { kLightRadius, kLightRadius, kLightRadius };
		data.fade = kLightFade;
		g_light = { holder, light, a_clone->GetFormID(), root, 0 };
		logger::info("doppel {:08X}: light on (radius {:.0f}, intensity {:.2f})", a_clone->GetFormID(), kLightRadius, kLightFade);
	}

	// the light dims to nothing over a_ms (100 ms steps), then goes
	void FadeLight(RE::FormID a_id, int a_ms)
	{
		if (!g_light.light || g_light.owner != a_id) {
			return;
		}
		const auto run = g_light.fadeRun = ++g_lightFades;
		const int  steps = std::max(1, a_ms / 100);
		for (int i = 1; i <= steps; ++i) {
			Later(i * 100, [run, i, steps]() {
				if (!g_light.light || g_light.fadeRun != run) {
					return;
				}
				if (i == steps) {
					Unlight("banish");
				} else {
					g_light.light->GetLightRuntimeData().fade = kLightFade * (1.0f - static_cast<float>(i) / steps);
				}
			});
		}
	}

	// ===== Body scales =====
	// RaceMenu's sliders (height = scale of node "NPC", the others on NPC/CME bones) are NiOverride transforms kept for the player's
	// reference only: the clone's skeleton has the default scales. The player's bone scales are copied by node name (skeleton bones only,
	// so armor or weapon nodes some mod hides by scale stay alone); checked every tick, since a rebuilt skeleton drops them.

	bool IsBone(std::string_view a_name) { return a_name.starts_with("NPC") || a_name.starts_with("CME"); }

	int CopyBoneScales(RE::Actor* a_clone)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* own = player ? player->Get3D(false) : nullptr;
		auto* root = a_clone->Get3D(false);
		if (!own || !root) {
			return 0;
		}
		std::unordered_map<std::string_view, float> scales;
		RE::BSVisit::TraverseScenegraphObjects(own, [&](RE::NiAVObject* a_node) {
			const std::string_view name = a_node->name.c_str();
			if (a_node != own && IsBone(name) && a_node->local.scale > 0.0f) {
				scales.emplace(name, a_node->local.scale);
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		int set = 0;
		RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* a_node) {
			if (a_node == root) {
				return RE::BSVisit::BSVisitControl::kContinue;  // the root carries the reference's own scale (devil form size)
			}
			if (const auto it = scales.find(a_node->name.c_str()); it != scales.end() && std::abs(a_node->local.scale - it->second) > 0.0001f) {
				a_node->local.scale = it->second;
				++set;
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
		return set;
	}

	// ===== Player name =====
	// A clone is a reference of base 0x7, which also holds the player's name, and the name can fall back to Skyrim.esm's default
	// ("Prisoner") around a clone's removal; the save's file name and header read base 0x7's fullName. So the player's name is kept:
	// - every change of the base's name is undone while a clone exists or for a few seconds after one was removed; outside that window a
	//   change is a rename (RaceMenu) and kept, unless it is Skyrim.esm's default (never a rename, never the player's name);
	// - a watch (every 250 ms from the game load) undoes a reset to the default at any time;
	// - the name is kept in the co-save (record 'NAME'); a save whose base carries the default gets it back, else the load-order name.
	constexpr std::string_view kMasterNames[] = { "Prisoner", "Gefangener" };  // Skyrim.esm FULL of 0x7, English / German
	std::string       g_defaultName;  // base 0x7's name in the load order, read at data load
	std::string       g_playerName;   // the player's name
	std::string       g_savedName;    // the player's name from the loaded save's co-save (empty: none)
	std::string       g_seenName;     // base 0x7's name at the last check
	Clock::time_point g_nameGuard{};  // until then (and while a clone exists) a change of the name is undone
	bool              g_nameWatch = false;
	int               g_nameResets = 0;  // put-backs since the load (logged: the first few, then every 50th)

	bool LogNameReset() { return ++g_nameResets <= 3 || g_nameResets % 50 == 0; }

	bool IsDefaultName(std::string_view a_name)
	{
		return a_name.empty() || std::ranges::find(kMasterNames, a_name) != std::end(kMasterNames);
	}

	void PutName(RE::TESNPC* a_base, const std::string& a_name, std::string_view a_had, const char* a_why)
	{
		a_base->fullName = a_name;
		a_base->AddChange(RE::TESNPC::ChangeFlags::kFullName);
		g_seenName = a_name;
		if (LogNameReset()) {
			logger::info("doppel: player name '{}' put back (base {:08X} had become '{}'; {}; {} put-back(s) since the load)", a_name,
				a_base->GetFormID(), a_had, a_why, g_nameResets);
		}
	}

	void KeepName(const char* a_when)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* base = player ? player->GetActorBase() : nullptr;
		if (!base) {
			return;
		}
		const std::string now = base->fullName.c_str() ? base->fullName.c_str() : "";
		if (now != g_seenName) {
			if (!IsDefaultName(now) || g_nameResets < 3) {
				logger::info("doppel: base {:08X} name '{}' -> '{}' ({}; clone {:08X})", base->GetFormID(), g_seenName, now, a_when, g_clone);
			}
			g_seenName = now;
		}
		if (g_playerName.empty()) {
			if (!IsDefaultName(now)) {
				g_playerName = now;
				return;
			}
			// the base carries the default name (a save written after a reset): the co-save's name, else the load-order name
			if (!IsDefaultName(g_savedName)) {
				g_playerName = g_savedName;
				PutName(base, g_playerName, now, std::format("{}; from the co-save", a_when).c_str());
			} else if (!IsDefaultName(g_defaultName)) {
				g_playerName = g_defaultName;
				PutName(base, g_playerName, now, std::format("{}; load-order name, no co-save name", a_when).c_str());
			}
			return;
		}
		if (now == g_playerName) {
			return;
		}
		if (g_clone || Clock::now() < g_nameGuard || IsDefaultName(now)) {
			PutName(base, g_playerName, now, a_when);
		} else {
			logger::info("doppel: player renamed '{}' -> '{}' ({})", g_playerName, now, a_when);
			g_playerName = now;
		}
	}

	// co-save record 'NAME' v1: the player's name (no record: none known)
	constexpr std::uint32_t kNameRecord = 'NAME';

	void SaveName(SKSE::SerializationInterface* a_intfc)
	{
		KeepName("co-save");
		if (IsDefaultName(g_playerName) || !a_intfc->OpenRecord(kNameRecord, 1)) {
			return;
		}
		const auto size = static_cast<std::uint32_t>(g_playerName.size());
		a_intfc->WriteRecordData(size);
		a_intfc->WriteRecordData(g_playerName.data(), size);
	}

	void LoadName(SKSE::SerializationInterface* a_intfc)
	{
		std::uint32_t type = 0;
		std::uint32_t version = 0;
		std::uint32_t length = 0;
		while (a_intfc->GetNextRecordInfo(type, version, length)) {
			std::uint32_t size = 0;
			if (type == Yamato::kRecord) {
				Yamato::Load(a_intfc);
				continue;
			}
			if (type != kNameRecord || version != 1 || !a_intfc->ReadRecordData(size) || size > 256) {
				continue;
			}
			std::string name(size, ' ');
			if (a_intfc->ReadRecordData(name.data(), size) == size) {
				g_savedName = name;
				logger::info("doppel: co-save player name '{}'", g_savedName);
			}
		}
	}

	void RevertName(SKSE::SerializationInterface*) { g_savedName.clear(); }

	// a clone was removed: the name is watched every 250 ms for a while (the tick no longer runs)
	void GuardName(int a_ms, const char* a_when)
	{
		g_nameGuard = (std::max)(g_nameGuard, Clock::now() + std::chrono::milliseconds(a_ms));
		if (g_nameWatch) {
			return;
		}
		g_nameWatch = true;
		struct Watch
		{
			static void Run(const char* a_why)
			{
				KeepName(a_why);
				if (Clock::now() < g_nameGuard) {
					Later(250, [a_why]() { Run(a_why); });
				} else {
					g_nameWatch = false;
				}
			}
		};
		Later(250, [a_when]() { Watch::Run(a_when); });
	}

	// every 250 ms from a game load until the next load (each load bumps g_nameRun): the name watch of the fourth fix
	std::uint32_t g_nameRun = 0;

	void WatchName(std::uint32_t a_run)
	{
		Later(250, [a_run]() {
			if (a_run != g_nameRun) {
				return;
			}
			KeepName("watch");
			WatchName(a_run);
		});
	}

	// ===== Art placement =====
	// the arrival flash (doppelarrival.nif): its sparks and streaks fly along the nif's +y with z up; its size, where it sits between
	// the clone (0) and the player (1), and how high (mid-body; the nif's emitters sit at its origin)
	constexpr int   kArrivalAxis = 1;
	constexpr float kArrivalScale = 2.5f;
	constexpr float kArrivalToward = 0.9f;  // the streaks start near the player and fly to the clone
	constexpr float kArrivalHeight = 70.0f;

	void AimArtNow(RE::ObjectRefHandle a_handle, RE::BGSArtObject* a_art, RE::NiPoint3 a_dir, int a_axis, RE::NiPoint3 a_offset, float a_scale, int a_try)
	{
		const auto ref = a_handle.get();
		auto*      root = ref ? ref->Get3D(false) : nullptr;
		if (!root) {
			return;
		}
		RE::NiAVObject* art3D = nullptr;
		if (auto* lists = RE::ProcessLists::GetSingleton()) {
			lists->ForEachModelEffect([&](RE::ModelReferenceEffect* a_effect) {
				if (a_effect->artObject == a_art && a_effect->target.get() == ref && a_effect->artObject3D) {
					art3D = a_effect->artObject3D.get();
					return RE::BSContainer::ForEachResult::kStop;
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		if (!art3D) {
			if (a_try < 30) {
				Later(16, [=]() { AimArtNow(a_handle, a_art, a_dir, a_axis, a_offset, a_scale, a_try + 1); });
			} else {
				logger::info("doppel: art {:08X} on {:08X}: no 3D within 0.5 s, not aimed", a_art->GetFormID(), ref->GetFormID());
			}
			return;
		}
		RE::NiPoint3 d{ a_dir.x, a_dir.y, 0.0f };
		if (d.Length() < 1.0f) {
			return;
		}
		d.Unitize();
		const RE::NiPoint3 up{ 0.0f, 0.0f, 1.0f };
		// world rotation: columns = where local x, y, z go; a_axis -> d, the next axis -> up (right-handed)
		RE::NiPoint3 col[3];
		col[a_axis] = d;
		col[(a_axis + 1) % 3] = up;
		col[(a_axis + 2) % 3] = d.Cross(up);
		RE::NiMatrix3 world;
		for (int c = 0; c < 3; ++c) {
			world.entry[0][c] = col[c].x;
			world.entry[1][c] = col[c].y;
			world.entry[2][c] = col[c].z;
		}
		auto*      parent = art3D->parent ? art3D->parent : root;
		const auto toLocal = parent->world.rotate.Transpose();
		art3D->local.rotate = toLocal * world;
		art3D->local.translate = (toLocal * a_offset) / (parent->world.scale > 0.0f ? parent->world.scale : 1.0f);
		art3D->local.scale = a_scale;
		logger::info("doppel: art {:08X} on {:08X} aimed (axis {}, after {} ms)", a_art->GetFormID(), ref->GetFormID(), "xyz"[a_axis], a_try * 16);
	}

	void AimArtAt(RE::Actor* a_actor, RE::BGSArtObject* a_art, RE::NiPoint3 a_dir, int a_axis, RE::NiPoint3 a_offset = {}, float a_scale = 1.0f)
	{
		if (a_actor && a_art && a_axis >= 0 && a_axis < 3) {
			AimArtNow(a_actor->GetHandle(), a_art, a_dir, a_axis, a_offset, a_scale, 0);
		}
	}

	// every copy of an art on the actor's 3D root, upright, one per height (feet = 0), scaled; copies are taken in the order found
	void StackArtNow(RE::ObjectRefHandle a_handle, RE::BGSArtObject* a_art, std::vector<float> a_heights, float a_scale, int a_try)
	{
		const auto ref = a_handle.get();
		auto*      root = ref ? ref->Get3D(false) : nullptr;
		if (!root) {
			return;
		}
		std::vector<RE::NiAVObject*> arts;
		RE::ProcessLists::GetSingleton()->ForEachModelEffect([&](RE::ModelReferenceEffect* a_effect) {
			if (a_effect->artObject == a_art && a_effect->target.get() == ref && a_effect->artObject3D && !a_effect->finished) {
				arts.push_back(a_effect->artObject3D.get());
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		if (arts.size() < a_heights.size() && a_try < 30) {
			Later(16, [=]() { StackArtNow(a_handle, a_art, a_heights, a_scale, a_try + 1); });
			return;
		}
		for (std::size_t i = 0; i < arts.size() && i < a_heights.size(); ++i) {
			auto*      parent = arts[i]->parent ? arts[i]->parent : root;
			const auto toLocal = parent->world.rotate.Transpose();
			arts[i]->local.rotate = toLocal;  // world axes: upright
			arts[i]->local.translate = (toLocal * RE::NiPoint3{ 0.0f, 0.0f, a_heights[i] }) / (parent->world.scale > 0.0f ? parent->world.scale : 1.0f);
			arts[i]->local.scale = a_scale;
		}
		logger::info("doppel: art {:08X} on {:08X}: {} copies stacked (x{:.0f}, after {} ms)", a_art->GetFormID(), ref->GetFormID(),
			std::min(arts.size(), a_heights.size()), a_scale, a_try * 16);
	}

	// ===== Banish =====

	constexpr int kFadeAfterMs = 300;     // the dissolve starts (the flames first)
	constexpr int kClipFadeAfterMs = 0;   // banish clip: flames and dissolve together (0.455 s, the hand starts back; shout.cpp kPayloadMs)
	constexpr int kDeleteAfterMs = 2000;  // after the disable

	// the DMC5 SE summon look: the clone forms inside a gust of blue flames and ice shards. Arts on its 3D root (nif units, feet at the
	// origin); Coldharbour's hand flames twice, x10, at the knees and the chest
	void Gust(RE::Actor* a_actor, float a_seconds)
	{
		auto* root = a_actor->Get3D(false);
		a_actor->ApplyArtObject(g.shardsArt, a_seconds, nullptr, false, false, root);
		if (g.handFlameArt) {
			a_actor->ApplyArtObject(g.handFlameArt, a_seconds, nullptr, false, false, root);
			a_actor->ApplyArtObject(g.handFlameArt, a_seconds, nullptr, false, false, root);
			StackArtNow(a_actor->GetHandle(), g.handFlameArt, { 35.0f, 95.0f }, 10.0f, 0);
		} else if (g.flamesArt) {
			a_actor->ApplyArtObject(g.flamesArt, a_seconds);  // JCE's yamato flames instead
		}
	}

	constexpr int   kBanishShaderMs = 60;    // aura membrane off first
	constexpr float kBanishSeconds = 2.8f;   // vsdtDoppelBanishFXS holes 0.3 -> 1.8 s
	constexpr int   kBanishArtHideMs = 1400; // holes most of the way through
	constexpr int   kBanishHideMs = 1750;    // holes end at 1.8 s
	constexpr int   kBanishDisableMs = 2700; // the last flames burn out on the dissolved clone

	// Disable() tears the clone's animation graph down on the next frame, and that runs OAR's and AMR's clip hooks; with an attack clip
	// still open AMR wrote through a freed pointer (VR3's VSDT Equip Fix, banish mid power attack: CTD). So the disable waits until the
	// clone has been out of any attack for two polls in a row (the recovery is a motion clip too), sending attackStop every other poll,
	// at most kIdleMaxPolls (it's hidden by then, so the wait doesn't show).
	constexpr int kIdlePollMs = 100;
	constexpr int kIdleMaxPolls = 25;

	bool Attacking(RE::Actor* a_actor)
	{
		bool power = false;
		return a_actor->AsActorState()->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone ||
		       (a_actor->GetGraphVariableBool("IsAttacking", power) && power);
	}

	void WhenIdle(RE::FormID a_id, const char* a_what, std::function<void()> a_then, int a_poll = 0, int a_calm = 0)
	{
		auto* c = CloneRef(a_id);
		if (!c) {
			return;
		}
		const bool attacking = Attacking(c);
		a_calm = attacking ? 0 : a_calm + 1;
		if (a_calm < 2 && a_poll < kIdleMaxPolls) {
			if (attacking && a_poll % 2 == 0) {
				c->NotifyAnimationGraph("attackStop");
			}
			Later(kIdlePollMs, [a_id, a_what, a_then = std::move(a_then), a_poll, a_calm]() mutable {
				WhenIdle(a_id, a_what, std::move(a_then), a_poll + 1, a_calm);
			});
			return;
		}
		if (a_poll > 1) {
			logger::info("doppel {:08X}: {} waited {} ms for its attack to end{}", a_id, a_what, a_poll * kIdlePollMs,
				attacking ? " (still attacking: disabled anyway)" : "");
		}
		a_then();
	}

	void DisableBanished(RE::FormID a_id, bool a_waited = false)
	{
		if (!a_waited) {
			WhenIdle(a_id, "banish", [a_id]() { DisableBanished(a_id, true); });
			return;
		}
		auto* d = CloneRef(a_id);
		if (!d) {
			return;
		}
		Visual::SetCostume(d, false);  // drop its drawn-costume state
		SafeDisable(d);
		logger::info("doppel {:08X} disabled", a_id);
		Later(kDeleteAfterMs, [a_id]() {
			if (auto* e = CloneRef(a_id)) {
				e->SetDelete(true);
				logger::info("doppel {:08X} deleted", a_id);
			}
			KeepName("banish: deleted");
			GuardName(3000, "banish: after the delete");
		});
	}

	void Banish(RE::FormID a_id, const char* a_why, int a_fadeAfterMs = kFadeAfterMs)
	{
		auto* clone = CloneRef(a_id);
		if (!clone) {
			return;
		}
		logger::info("doppel {:08X}: banished ({})", a_id, a_why);
		SyncEnd(clone, "banish");
		GuardName(a_fadeAfterMs + kBanishDisableMs + kDeleteAfterMs + 3000, "banish");
		clone->SetActivationBlocked(true);
		SetTeammate(clone, false);
		PlaySound(g.banishSound, clone);
		if (!PlayerSyncedLately()) {
			SyncFx(RE::PlayerCharacter::GetSingleton(), true);  // the banish is a sync too (a tap played it at its decision already)
		}
		SyncFx(clone, false, false);
		FadeLight(a_id, kBanishHideMs);
		// the body dissolves (vsdtDoppelBanishFXS: membrane + holes) in JCE's yamato flames, as the untransform plays them. One membrane per
		// geometry: the aura and sparks go first, the shader a moment later
		g_banishingId.store(a_id);
		Later(kBanishDisableMs + 500, [a_id]() {
			auto expected = a_id;
			g_banishingId.compare_exchange_strong(expected, 0);
		});
		clone->StopCombat();
		TakeAura(clone);
		Take(clone, g.sparksSpell, g.sparksEffect);
		const std::string_view why = a_why ? a_why : "";
		const bool             burnGround = why == "clip" || why == "taunt end" || why == "fallback after the tap";
		Later(std::max(a_fadeAfterMs, kBanishShaderMs), [a_id, burnGround]() {
			auto* c = CloneRef(a_id);
			if (!c) {
				return;
			}
			c->ApplyEffectShader(g.banishShader, kBanishSeconds);  // return value unusable on 1.7.104
			if (burnGround) {  // cold fire on the ground where it stood (shout / taunt banish)
				c->PlaceObjectAtMe(g.banishHazard, false);
			}
			if (g.flamesArt) {  // not hidden with the other arts below
				c->ApplyArtObject(g.flamesArt, kBanishSeconds);
			}
			logger::info("doppel {:08X}: banish dissolve + yamato flames on", a_id);
			Later(kBanishArtHideMs, [a_id]() {  // art objects on it (devil form's arm / horn flames, sync sparks) ignore the holes
				auto* d = CloneRef(a_id);
				auto* lists = RE::ProcessLists::GetSingleton();
				if (!d || !lists) {
					return;
				}
				int n = 0;
				lists->ForEachModelEffect([&](RE::ModelReferenceEffect* a_effect) {
					if (a_effect && a_effect->target.get().get() == d && a_effect->artObject3D &&
						a_effect->artObject != g.flamesArt) {
						a_effect->artObject3D->GetFlags().set(RE::NiAVObject::Flag::kHidden);
						++n;
					}
					return RE::BSContainer::ForEachResult::kContinue;
				});
				logger::info("doppel {:08X}: {} art object(s) hidden during the dissolve", a_id, n);
			});
			Later(kBanishHideMs, [a_id]() {  // holes through: weapons, scabbards and shadows went on showing a moment longer
				if (auto* d = CloneRef(a_id); d && d->Is3DLoaded()) {
					logger::info("doppel {:08X}: {} part(s) hidden after the dissolve", a_id, Visual::HideBody(d));
				}
			});
			Later(kBanishDisableMs, [a_id]() { DisableBanished(a_id); });
		});
	}

	// body double: the clone blew up (its spells are cast): gone in the same frame (no flames or dissolve), disabled and deleted later so
	// its projectiles and explosions still have their caster
	constexpr int kVanishDisableMs = 1500;

	void Vanish(RE::FormID a_id, const char* a_why)
	{
		auto* clone = CloneRef(a_id);
		if (!clone) {
			return;
		}
		logger::info("doppel {:08X}: vanished ({})", a_id, a_why);
		GuardName(kVanishDisableMs + kDeleteAfterMs + 3000, "vanish");
		clone->SetActivationBlocked(true);
		SetTeammate(clone, false);
		TakeAura(clone);
		Unlight("vanish");
		clone->StopCombat();
		clone->SetAlpha(0.0f);
		Later(100, [a_id]() {  // after the body double's casts (a frame later, from its magic nodes)
			if (auto* c = CloneRef(a_id); c && c->Get3D(false)) {
				c->Get3D(false)->CullNode(true);
			}
		});
		Later(kVanishDisableMs, [a_id]() { WhenIdle(a_id, "vanish", [a_id]() {
			if (auto* d = CloneRef(a_id)) {
				Visual::SetCostume(d, false);
				SafeDisable(d);
				logger::info("doppel {:08X} disabled", a_id);
			}
			Later(kDeleteAfterMs, [a_id]() {
				if (auto* e = CloneRef(a_id)) {
					e->SetDelete(true);
					logger::info("doppel {:08X} deleted", a_id);
				}
				KeepName("vanish: deleted");
				GuardName(3000, "vanish: after the delete");
			});
		}); });
	}

	// ===== Spawn =====
	// 1.3: placed invisible beside the player, prepared (ghost, gear, devil form, AI, stats), then alpha 0.5 + sparks. Summoned by the
	// clip, the clone is placed at the clip's start and shows at the clip's summon sound (hand fully extended, 0.94 s into the summon clips:
	// annotation SoundPlay.doppelsummonsfx, caught on the player's graph); without a clip (fallback sync) it shows after 0.4 s.
	// It waits at a hidden spot below the player (same cell, so its model loads), AI off, ghosted and pinned there: its model and setup
	// (gear, devil form, bone scales, face tint, alpha 0) are done out of sight. Prepared beside the player, the model drew opaque and
	// unscaled for as long as the game took to load it before the first poll hid it, worst right after a save load.
	// Shown: moved beside the player, AI on, faded in. A cue before the setup is done waits for it.

	constexpr int   kShowAfterMs = 400;
	constexpr int   kCueTimeoutMs = 1500;  // no cue by then (clip cut, other clip): shown anyway
	constexpr int   kSetupTries = 30;      // x 100 ms for the 3D
	constexpr float kAlpha = 0.5f;
	constexpr float kHideDepth = 2000.0f;  // below the player: under any floor or terrain, inside the loaded cells (kLostDistance 3000)
	constexpr int   kFadeSteps = 6;        // fade-in 0 → kAlpha
	constexpr int   kFadeStepMs = 35;
	constexpr int   kGhostAfterShowMs = 1000;  // ghosted a moment longer: a fall started at the hidden spot must not land as damage

	void Tick(std::uint32_t a_run);
	void StandStep(std::uint32_t a_run);

	// The clone's look: until it shows, culled + alpha 0; then the fade's alpha (up to 0.5). SetAlpha only reaches the geometry already
	// there, so gear attached later (the clone's AI or SyncHand/SyncGear equipping, the costume) came in opaque: put on again after each
	// gear change and every tick.
	void ApplyLook(RE::Actor* a_clone)
	{
		if (auto* root = a_clone->Get3D(false)) {
			root->SetAppCulled(!g_revealed);
		}
		a_clone->SetAlpha(g_revealed ? g_alpha : 0.0f);
	}

	// The hidden spot has no floor: havok drops the clone and its graph goes into the fall state, so it played a landing clip when shown.
	// While it waits: no gravity, no fall; when shown: the gravity back and the fall reset at the new spot.
	float g_gravity = 1.0f;  // the clone's own, read before the first pin

	void HoldFall(RE::Actor* a_clone, bool a_hold)
	{
		auto* cc = a_clone->GetCharController();
		if (!cc) {
			return;
		}
		if (a_hold && cc->gravity != 0.0f) {
			g_gravity = cc->gravity;
		}
		cc->gravity = a_hold ? 0.0f : g_gravity;
		cc->fallStartHeight = a_clone->GetPosition().z;
		cc->fallTime = 0.0f;
		cc->outVelocity = RE::hkVector4(0.0f, 0.0f, 0.0f, 0.0f);
	}

	// keeps the waiting clone at its hidden spot (no AI, no gravity)
	void Pin(RE::Actor* a_clone)
	{
		if (a_clone->GetPosition().GetDistance(g_hideSpot) > 50.0f) {
			a_clone->SetPosition(g_hideSpot, true);
		}
		HoldFall(a_clone, true);
	}

	void FadeIn(RE::FormID a_id, std::uint32_t a_run, int a_step)
	{
		auto* c = CloneRef(a_id);
		if (!c || a_run != g_run || a_id != g_clone || !g_revealed) {
			return;
		}
		g_alpha = kAlpha * static_cast<float>(a_step) / kFadeSteps;
		ApplyLook(c);
		if (a_step < kFadeSteps) {
			Later(kFadeStepMs, [a_id, a_run, a_step]() { FadeIn(a_id, a_run, a_step + 1); });
		}
	}

	constexpr int   kGustLeadMs = 350;     // gust before the body starts to form
	constexpr float kGustSeconds = 1.6f;
	constexpr int   kAuraMarginMs = 30;    // the aura's membrane only lands on parts no other membrane holds: right after the fade-in

	void Reveal(const char* a_why)
	{
		auto* c = CloneRef(g_clone);
		auto* p = RE::PlayerCharacter::GetSingleton();
		if (!c || !p || g_revealed || !g_summoned) {
			return;
		}
		g_waitCue = false;
		if (!g_setUp) {
			if (!g_pendingShow) {
				logger::info("doppel {:08X}: show ({}) waits for the setup", c->GetFormID(), a_why);
			}
			g_pendingShow = a_why;
			return;
		}
		g_pendingShow = nullptr;
		g_revealed = true;
		g_alpha = 0.0f;
		const auto from = c->GetPosition();
		c->SetPosition(g_spawnForTaunt ? TauntSpot(p) : SpotBeside(p), true);  // the taunt's summon: where the dance starts
		c->SetHeading(p->GetHeading(false));
		g_spawnForTaunt = false;
		HoldFall(c, false);
		bool falling = false;
		c->GetGraphVariableBool("bInJumpState", falling);
		c->EnableAI(true);
		KeepPackage(c);
		c->EvaluatePackage(true, false);
		ApplyLook(c);  // uncull at alpha 0; the fade brings it up
		const auto id = c->GetFormID();
		const auto run = g_run;
		// the gust first; the body forms out of holes inside it (SDT fade-in shader), then the aura, or its membrane would cover the fade-in
		Gust(c, kGustSeconds);
		c->PlaceObjectAtMe(g.banishHazard, false);  // the banish's cold fire on the ground, too
		g_auraAfter = Clock::now() + std::chrono::seconds(60);  // set when the fade-in starts
		Later(kGustLeadMs, [id, run]() {
			auto* d = CloneRef(id);
			if (!d || run != g_run || id != g_clone || !g_revealed) {
				return;
			}
			const int fadeMs = static_cast<int>(Visual::Materialize(d) * 1000.0f);
			SyncFx(d, true, false);  // the clone's half of the summon sync
			const int auraMs = fadeMs + kAuraMarginMs;
			g_auraAfter = Clock::now() + std::chrono::milliseconds(auraMs);
			Later(auraMs, [id, run]() {
				if (auto* e = CloneRef(id); e && run == g_run && id == g_clone && g_revealed) {
					KeepAura(e, true);
				}
			});
			Later(kFadeStepMs, [id, run]() { FadeIn(id, run, 1); });
		});
		g_ghostHold = Clock::now() + std::chrono::milliseconds(kGhostAfterShowMs);  // then the setting (tick)
		Later(16, [run]() { StandStep(run); });  // the stand guard's frame loop
		if (g_streaksRun != run) {  // Wizarding Traversal's flash with the gust, unless it left the player's hand already
			// the flash's streaks (particles stretched along their flight) run from the player through the clone, as if it shifted out of the player
			c->ApplyArtObject(g.arrivalArt, 2.0f, nullptr, false, false, c->Get3D(false));
			const auto span = p->GetPosition() - c->GetPosition();
			AimArtAt(c, g.arrivalArt, -span, kArrivalAxis, span * kArrivalToward + RE::NiPoint3{ 0.0f, 0.0f, kArrivalHeight }, kArrivalScale);
		}
		logger::info("doppel {:08X}: shown ({}), moved from the hidden spot ({:.0f} below the player, {:.0f} off it), graph in jump state {}", id,
			a_why, p->GetPosition().z - from.z, from.GetDistance(g_hideSpot), falling);
	}

	// ===== Stand guard =====
	// Like a JoJo Stand: while the player blocks, the shown clone stands close in front of them in the block pose
	// (the mimic already copies and holds the block) and takes the hits meant for the player. Ghost and ghost shield are lifted so
	// attacks land on it; stagger / knockdown stay off (Steady); the player-clone bump is filtered out (Precision's collision filter).
	// Health the clone loses is put back at once and taken from the player's magicka instead; the guard ends when the player stops
	// blocking or the magicka runs out. Placement every frame (16 ms task chain from the show until the banish).
	constexpr float kStandDistance = 55.0f;  // in front of the player, along the player's heading
	constexpr int   kStandStepMs = 16;
	float           g_standHealth = 0.0f;   // the clone's health at the guard's start (kept there)
	float           g_standAbsorbed = 0.0f;

	void StandEnd(RE::Actor* a_clone, const char* a_why)
	{
		if (!g_stand.exchange(false)) {
			return;
		}
		if (a_clone) {
			KeepGhost(a_clone);
			UpdateShield(a_clone);
		}
		logger::info("doppel: stand guard off ({}; {:.0f} damage paid with magicka)", a_why, g_standAbsorbed);
	}

	void StandStep(std::uint32_t a_run)
	{
		if (a_run != g_run || !g_summoned) {
			StandEnd(nullptr, "clone gone");
			return;
		}
		Later(kStandStepMs, [a_run]() { StandStep(a_run); });
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = g_revealed ? CloneRef(g_clone) : nullptr;
		if (!player || !clone || clone->IsDead() || !clone->Get3D(false)) {
			StandEnd(clone, "clone not ready");
			return;
		}
		auto*      av = player->AsActorValueOwner();
		const bool blocking = player->IsBlocking() && g_standOn.load();
		if (!g_stand.load()) {
			if (!blocking || av->GetActorValue(AV::kMagicka) <= 0.0f) {
				return;
			}
			RE::CFilter filter{};
			clone->GetCollisionFilterInfo(filter);
			g_standCloneGroup = filter.GetSystemGroup();
			player->GetCollisionFilterInfo(filter);
			g_standPlayerGroup = filter.GetSystemGroup();
			g_stand = true;
			g_standHealth = Value(clone, AV::kHealth);
			g_standAbsorbed = 0.0f;
			KeepGhost(clone);  // off while guarding
			UpdateShield(clone);
			logger::info("doppel: stand guard on (clone health {:.0f}, groups clone {:X} / you {:X})", g_standHealth, g_standCloneGroup.load(),
				g_standPlayerGroup.load());
		} else if (!blocking) {
			StandEnd(clone, g_standOn.load() ? "block released" : "turned off");
			return;
		}
		// the clone's lost health -> the player's magicka
		if (const float loss = g_standHealth - Value(clone, AV::kHealth); loss > 0.0f) {
			const float magicka = av->GetActorValue(AV::kMagicka);
			const float paid = std::min(loss, std::max(magicka, 0.0f));
			av->DamageActorValue(AV::kMagicka, paid);
			clone->AsActorValueOwner()->RestoreActorValue(AV::kHealth, paid);
			g_standAbsorbed += paid;
			if (paid < loss) {
				g_standHealth = Value(clone, AV::kHealth);
				StandEnd(clone, "magicka empty");
				return;
			}
		}
		// in front of the player, facing the same way
		const float z = player->GetAngleZ();
		auto        pos = player->GetPosition();
		pos.x += std::sin(z) * kStandDistance;
		pos.y += std::cos(z) * kStandDistance;
		clone->SetPosition(pos, true);
		clone->SetHeading(player->GetHeading(false));
	}

	// ===== SSS taunt =====
	// 1.3 (vsdtsync5, needs a taunt mod): with the doppelganger out, the player's combat idle is replaced by OAR "EX Taunt" (33 s, voice,
	// Yamato), the clone placed in front (1.3's offset) plays its own combat idle, replaced by "Doppelganger Exclusive Animations" (dance,
	// music); at the end the player's slash dispels it and heals 20 % of its health. Here: the taunt key plays the combat idle (CombatIdleABC,
	// what Taunt Your Enemies plays). Without the sync key that's all (the moveset's own combat idles); with it the gate lets the EX Taunt clip
	// through and the doppelganger is summoned first if needed. Any taunt mod's combat idle works the same way. The start is the EX Taunt
	// clip's first annotation (PIE.$SDTtauntV1, only in those clips), the end its PIE.$SDTtauntV2 at 28.40 s: the blade (WEAPON bone +Y,
	// forward kinematics) enters the top of the doppel's head there. The dance's root motion ends at (+42.9, -55.7) in the clone's frame
	// (21.7 s), so from 1.3's spot with the player's heading the clone stands at (0.2, 77.2) in front of the player: the overhead cut
	// comes straight down through it (head 28.40 s, mid torso 28.43 s, feet 28.50 s).
	Clock::time_point g_tauntStart{};
	Clock::time_point g_danceCue{};      // the clone's dance clip's first cue (PIE.$SDTtauntdance), main thread
	Clock::time_point g_playerCue{};     // the player's EX Taunt clip's first cue (PIE.$SDTtauntV1), main thread

	// The EX Taunt clips carry PIE.$SDTtauntAlive every second from 1 s to 28 s (heartbeat). Past 1.6 s of world time without one before the
	// slash, the player's clip was cut (moved, attacked, hit): the dance stops and the clone fights again. World time = the doppel-out
	// marker's effect updates (g_worldSeconds), so menus, the console and pauses don't count.
	constexpr float kTauntAliveGap = 1.6f;
	float           g_worldSeconds = 0.0f;  // g_drainLock
	float           g_tauntAlive = 0.0f;    // g_drainLock: world time of the last heartbeat (or the start)

	float WorldNow()
	{
		std::scoped_lock lock(g_drainLock);
		return g_worldSeconds;
	}

	// A hit can push you or the clone out of line without ending the clips, so from the 27th heartbeat (27 s) you turn to the clone, done
	// before the slash (28.4 s). In line, as the dance ends, there is nothing to turn.
	constexpr int    kFaceBeat = 27;
	constexpr int    kMagickaBeat = 8;  // seconds into the dance, about the length of a plain taunt
	constexpr float  kFaceSpeed = 4.0f;  // rad/s: half a turn in 0.8 s
	std::atomic<int> g_tauntBeats{ 0 };

	void FaceClone();
	void TauntStarted(const char* a_how);
	void TauntSlash();
	void CloneDance(RE::FormID a_id, int a_try, Clock::time_point a_start);
	bool g_tauntPrep = false;  // the taunt key waits for the clone and the player (both drawn)

	// ===== Other taunt mods =====
	// They play the same combat idle, so their taunt keeps its own clip unless the recall / sync key is held: OAR's EX Taunt section needs the
	// gate global at 1. While it is, the effect that plays their idle fails its added condition (its script never runs; the spell's other
	// effects still do) and our taunt runs instead, with the summon and the waits. Remote Interactions casts Taunt Your Enemies' spell.
	// The clone's dance section needs the gate above 0, so its combat idles outside the taunt stay its moveset's.
	struct TauntMod
	{
		const char*    file;
		RE::FormID     spell;
		RE::FormID     effect;  // its script plays the combat idle
		RE::FormID     hotkey;  // global with the key code, 0 = none
		RE::SpellItem* form = nullptr;
	};
	TauntMod g_tauntMods[] = {
		{ "Taunt Your Enemies.esp", 0xD65, 0xD63, 0x814 },
		{ "AbilityTaunt.esp", 0xD62, 0xD63, 0 },
	};
	RE::TESGlobal* g_tauntHotkey = nullptr;  // set at data load
	bool           g_syncKeyDown = false;    // main thread: the recall key is down, tap or hold
	bool           g_ownTaunt = false;       // main thread: our combat idle was sent, its clip hasn't started yet

	bool KnowsShout()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		return player && g.shout && player->HasShout(g.shout);
	}

	void UpdateGate()
	{
		if (g.danceGate) {
			const bool open = g_ready && (g_ownTaunt || g_tauntPrep || (g_syncKeyDown && KnowsShout()));
			g.danceGate->value = open ? 1.0f : g_taunt ? 2.0f : 0.0f;
		}
	}

	// The enemies the dance draws put the clone into combat, and its combat AI would walk, turn, swap hands or strike out of the dance.
	// While the dance clip plays: it stands still, its hands aren't touched (Tick) and its own graph events are refused
	// (Mimic::AllowCloneEvent).
	void HoldDance(bool a_on)
	{
		if (g_dancing.exchange(a_on) != a_on) {
			if (auto* clone = CloneRef(g_clone)) {
				CallMethod(clone, "Actor", "SetDontMove", {}, static_cast<bool>(a_on));
			}
		}
	}

	void SetTaunt(bool a_on)
	{
		g_taunt = a_on;
		UpdateGate();
		if (!a_on) {
			HoldDance(false);
			Taunt::DanceEnded();
		}
	}

	void SetOwnTaunt(bool a_on)
	{
		g_ownTaunt = a_on;
		UpdateGate();
	}

	void SetTauntPrep(bool a_on)
	{
		g_tauntPrep = a_on;
		UpdateGate();
	}

	void FindTauntMods()
	{
		auto* data = RE::TESDataHandler::GetSingleton();
		for (auto& mod : g_tauntMods) {
			if (!data->LookupModByName(mod.file)) {
				continue;
			}
			mod.form = data->LookupForm<RE::SpellItem>(mod.spell, mod.file);
			auto* effect = data->LookupForm<RE::EffectSetting>(mod.effect, mod.file);
			int   gated = 0;
			for (std::uint32_t i = 0; mod.form && effect && i < mod.form->effects.size(); ++i) {
				if (auto* item = mod.form->effects[i]; item && item->baseEffect == effect) {
					auto* condition = new RE::TESConditionItem();
					condition->data.functionData.function = RE::FUNCTION_DATA::FunctionID::kGetGlobalValue;
					condition->data.functionData.params[0] = g.danceGate;
					condition->data.comparisonValue.f = 0.0f;
					condition->next = item->conditions.head;
					item->conditions.head = condition;
					++gated;
				}
			}
			if (mod.hotkey) {
				g_tauntHotkey = data->LookupForm<RE::TESGlobal>(mod.hotkey, mod.file);
			}
			logger::info("doppel: taunt mod {}: spell {}, {} effect(s) gated, hotkey {}", mod.file, mod.form ? "found" : "missing", gated,
				mod.hotkey ? (g_tauntHotkey ? "found" : "missing") : "none");
		}
	}

	// The dance was made for empty hands (as in DMC5), but it is the clone's combat idle, which needs the weapon out, and a player
	// teammate can't sheathe while the player's weapon is out (the sheathe action and Papyrus SheatheWeapon are refused). So the held
	// weapons are hidden while it dances: the biped's weapon / shield objects (they move between hand and sheath nodes) and whatever
	// hangs on the sheath nodes (the scabbards), kHidden + scale ~0, kept by the tick. Hiding the skeleton nodes WEAPON / SHIELD
	// doesn't work (something resets them).
	std::vector<std::pair<RE::NiPointer<RE::NiAVObject>, float>> g_hiddenWeapons;  // object, its scale before
	int                                                          g_weaponResets = 0;

	void HideHeldWeapons(RE::Actor* a_actor, bool a_hide, const char* a_why)
	{
		if (!a_hide) {
			for (auto& [object, scale] : g_hiddenWeapons) {
				object->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
				object->local.scale = scale;
			}
			if (a_actor && a_why) {
				logger::info("doppel {:08X}: held weapons shown ({} object(s); {})", a_actor->GetFormID(), g_hiddenWeapons.size(), a_why);
			}
			g_hiddenWeapons.clear();
			return;
		}
		auto* biped = a_actor ? a_actor->GetBiped1(false).get() : nullptr;
		if (!biped) {
			return;
		}
		std::vector<RE::NiAVObject*> objects;
		auto add = [&](RE::NiAVObject* a_object) {
			if (a_object && std::ranges::find(objects, a_object) == objects.end()) {
				objects.push_back(a_object);
			}
		};
		for (const int slot : { 9, 32, 33, 34, 35, 36, 37, 38, 39, 40 }) {  // shield, hand to hand .. crossbow
			add(biped->objects[slot].partClone.get());
		}
		// the scabbards stay on the sheath nodes while the weapon is out: hide what hangs there (not the skeleton nodes themselves)
		std::vector<std::string> sheathNames;
		if (auto* root = a_actor->Get3D(false)) {
			for (const char* name : { "WeaponSword", "WeaponDagger", "WeaponAxe", "WeaponMace", "WeaponBack", "WeaponBow", "WeaponStaff",
					 "WeaponStaffLeft", "QUIVER", "WeaponSwordLeft", "WeaponDaggerLeft", "WeaponAxeLeft", "WeaponMaceLeft" }) {
				auto* node = root->GetObjectByName(RE::BSFixedString(name));
				auto* ni = node ? node->AsNode() : nullptr;
				if (!ni) {
					continue;
				}
				for (auto& child : ni->GetChildren()) {
					if (child) {
						if (a_why && std::ranges::find(objects, child.get()) == objects.end()) {
							sheathNames.push_back(std::format("{}/{}", name, child->name.c_str()));
						}
						add(child.get());
					}
				}
			}
		}
		int added = 0;
		int reset = 0;
		for (auto* object : objects) {
			const auto it = std::ranges::find_if(g_hiddenWeapons, [&](const auto& a_entry) { return a_entry.first.get() == object; });
			if (it == g_hiddenWeapons.end()) {
				g_hiddenWeapons.emplace_back(RE::NiPointer<RE::NiAVObject>(object), object->local.scale);
				++added;
			} else if (!object->GetFlags().any(RE::NiAVObject::Flag::kHidden) || object->local.scale > 0.01f) {
				++reset;
			}
			object->GetFlags().set(RE::NiAVObject::Flag::kHidden);
			object->local.scale = 0.001f;
		}
		if (a_why || added) {
			std::string sheaths;
			for (const auto& name : sheathNames) {
				sheaths += (sheaths.empty() ? "" : ", ") + name;
			}
			logger::info("doppel {:08X}: held weapons hidden ({} object(s), {} new; {}; scabbard nodes: {})", a_actor->GetFormID(),
				g_hiddenWeapons.size(), added, a_why ? a_why : "tick", sheaths.empty() ? "none" : sheaths);
		}
		if (reset && ++g_weaponResets <= 3) {
			logger::info("doppel {:08X}: {} hidden weapon(s) were shown again by something; hidden again", a_actor->GetFormID(), reset);
		}
	}

	// true once the actor's weapon is fully out; otherwise draws it if sheathed. The clone's draw takes ~0.6 s (kDrawing → kDrawn); Skip Equip
	// Animations' InstantEquipAnim doesn't shorten it on NPCs. The graph's equip runs on past kDrawn (a second equip clip for the left
	// hand, ~0.9 s more; graph bool IsEquipping), and an idle sent meanwhile is dropped, so "out" also needs IsEquipping false.
	bool QuickDraw(RE::Actor* a_actor)
	{
		const auto state = a_actor->AsActorState()->GetWeaponState();
		if (state == RE::WEAPON_STATE::kSheathed) {
			a_actor->DrawWeaponMagicHands(true);
			logger::info("doppel: {:08X} weapon draw", a_actor->GetFormID());
		}
		bool equipping = false;
		a_actor->GetGraphVariableBool("IsEquipping", equipping);
		return state == RE::WEAPON_STATE::kDrawn && !equipping;
	}

	// "PIE.$SDTtauntV1" arrives as tag PIE + payload $SDTtauntV1 (or whole)
	bool IsEvent(const RE::BSFixedString& a_tag, const RE::BSFixedString& a_payload, const char* a_wantTag, const char* a_wantPayload)
	{
		const char* tag = a_tag.c_str();
		const char* payload = a_payload.c_str();
		if (!tag) {
			return false;
		}
		if (!a_wantPayload) {
			return _stricmp(tag, a_wantTag) == 0;
		}
		return (_stricmp(tag, a_wantTag) == 0 && payload && _stricmp(payload, a_wantPayload) == 0) ||
		       _stricmp(tag, std::format("{}.{}", a_wantTag, a_wantPayload).c_str()) == 0;
	}

	// ===== Animation cues =====

	// the player's animation events: the summon clip's sound cue shows the waiting clone (graph thread → main thread)
	class CueSink final : public RE::BSTEventSink<RE::BSAnimationGraphEvent>
	{
	public:
		static CueSink* Get()
		{
			static CueSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent* a_event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*) override
		{
			if (a_event && a_event->holder && a_event->holder->IsPlayerRef() && IsCue(a_event->tag, a_event->payload)) {
				SKSE::GetTaskInterface()->AddTask([]() {
					Doppel::SummonCue("summon sound cue");
				});
			}
			if (a_event && a_event->holder && a_event->holder->IsPlayerRef()) {
				if (IsEvent(a_event->tag, a_event->payload, "PIE", "$SDTtauntV1")) {
					SKSE::GetTaskInterface()->AddTask([]() {
						g_playerCue = Clock::now();
						TauntStarted("EX Taunt clip started");
					});
				} else if (IsEvent(a_event->tag, a_event->payload, "PIE", "$SDTdoppelStreaks")) {
					SKSE::GetTaskInterface()->AddTask([]() { Doppel::StreaksFromHand(); });
				} else if (g_taunt && IsEvent(a_event->tag, a_event->payload, "PIE", "$SDTtauntAlive")) {
					std::scoped_lock lock(g_drainLock);
					g_tauntAlive = g_worldSeconds;
					const int beat = ++g_tauntBeats;
					if (beat == kFaceBeat) {
						SKSE::GetTaskInterface()->AddTask([]() { FaceClone(); });
					} else if (beat == kMagickaBeat) {
						SKSE::GetTaskInterface()->AddTask([]() {
							if (g_taunt) {
								Taunt::DanceMagicka();
							}
						});
					}
				} else if (g_taunt && IsEvent(a_event->tag, a_event->payload, "PIE", "$SDTtauntV2")) {
					SKSE::GetTaskInterface()->AddTask([]() { TauntSlash(); });
				} else {
					using enum Shout::Payload;
					constexpr std::pair<const char*, Shout::Payload> kPayloads[] = { { "$SDTmodeON", kTransform }, { "$SDTmodeOFF", kUntransform },
						{ "$SDTdoppel1ON", kSummon }, { "$SDTdoppel2ON", kSummonDevil }, { "$SDTdoppelOFF", kBanish } };
					for (const auto& [name, payload] : kPayloads) {
						if (IsEvent(a_event->tag, a_event->payload, "PIE", name)) {
							SKSE::GetTaskInterface()->AddTask([payload]() { Shout::MovesetPayload(payload); });
							break;
						}
					}
				}
			} else if (a_event && a_event->holder && IsEvent(a_event->tag, a_event->payload, "PIE", "$SDTtauntdance")) {
				const auto id = a_event->holder->GetFormID();
				SKSE::GetTaskInterface()->AddTask([id]() {
					if (id == g_clone) {
						g_danceCue = Clock::now();
						HideHeldWeapons(CloneRef(id), true, "the dance started");
						if (g_taunt) {
							HoldDance(true);
						}
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

	private:
		// "SoundPlay.doppelsummonsfx" arrives as tag SoundPlay + payload doppelsummonsfx
		static bool IsCue(const RE::BSFixedString& a_tag, const RE::BSFixedString& a_payload)
		{
			const char* tag = a_tag.c_str();
			const char* payload = a_payload.c_str();
			return (_stricmp(tag, "SoundPlay") == 0 && _stricmp(payload, "doppelsummonsfx") == 0) || _stricmp(tag, "SoundPlay.doppelsummonsfx") == 0;
		}
	};

	// ===== Setup =====

	void FinishSetup(RE::FormID a_id, Loadout a_loadout, std::uint32_t a_run, int a_try)
	{
		auto* clone = CloneRef(a_id);
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!clone || !player || a_run != g_run || a_id != g_clone) {
			return;
		}
		const bool has3D = clone->Is3DLoaded() && clone->Get3D(false);
		if (!has3D && a_try < kSetupTries) {
			Later(100, [a_id, a_loadout, a_run, a_try]() { FinishSetup(a_id, a_loadout, a_run, a_try + 1); });
			return;
		}
		ApplyLook(clone);
		Pin(clone);
		RemoveForeignItems(clone, a_loadout);
		Give(clone, g.doppelSpell);  // before the devil form: its cost effect (and that effect's shader) skips an actor with this effect
		if (g_devil) {
			Transform::Activate(clone, true);  // silent: mode ability (buffs, costume) and size only; never paid by the clone
		}
		g_formWait = Clock::now() + std::chrono::seconds(1);
		CopyPerks(clone, player);  // before the stats: CopyStats evens out what the perks' abilities add
		CopyStats(clone, player);
		Later(500, [a_id, a_run]() {  // again once the abilities' effects are surely on (still at the hidden spot)
			auto* c = CloneRef(a_id);
			if (c && a_run == g_run && a_id == g_clone) {
				CopyStats(c, RE::PlayerCharacter::GetSingleton());
			}
		});
		SetAI(clone);
		ApplyStyle(clone, player, "setup");
		CopyFaceTint(clone);
		const int bones = CopyBoneScales(clone);
		ApplyLook(clone);
		g_setUp = true;  // the follow package and AI come with the show
		const auto pos = clone->GetPosition();
		logger::info("doppel {:08X} ({}): set up{}; 3D {}, dist {:.0f} (hidden spot), H/M/S {:.0f}/{:.0f}/{:.0f}, ghost {}, teammate {}, transformed {}, "
					 "size {:.2f} (player {:.2f}), {} bone scale(s) copied (NPC {:.2f})",
			a_id, Kind(), has3D ? "" : " without 3D", has3D, pos.GetDistance(player->GetPosition()), Value(clone, AV::kHealth),
			Value(clone, AV::kMagicka), Value(clone, AV::kStamina), clone->IsGhost(), clone->IsPlayerTeammate(), Transform::IsTransformed(clone),
			clone->GetReferenceRuntimeData().refScale / 100.0f, player->GetReferenceRuntimeData().refScale / 100.0f, bones, [&]() {
				auto* root = clone->Get3D(false);
				auto* npc = root ? root->GetObjectByName("NPC") : nullptr;
				return npc ? npc->local.scale : 0.0f;
			}());
		if (g_pendingShow) {
			Reveal(g_pendingShow);
		}
	}

	// ===== Base spell list =====
	// The clone shares base 0x7, so the NPC combat inventory (rebuild 44879 → 44857) walks base 0x7's spell list: spells, then shouts.
	// A null entry there (a form whose plugin left the save, or an engine/mod remove that left a hole) is harmless for the player but
	// crashes that walk (44882+0x37 reads [entry+0x1A], at the clone's first fight).
	// The holes are closed (entries moved down, count lowered; never a null written) at the spawn and every tick.
	template <class T>
	std::uint32_t Compact(T** a_list, std::uint32_t& a_count)
	{
		if (!a_list) {
			return 0;
		}
		std::uint32_t kept = 0;
		for (std::uint32_t i = 0; i < a_count; ++i) {
			if (a_list[i]) {
				a_list[kept++] = a_list[i];
			}
		}
		const auto removed = a_count - kept;
		a_count = kept;
		return removed;
	}

	void ScrubBaseSpells(RE::PlayerCharacter* a_player, const char* a_when)
	{
		auto* base = a_player ? a_player->GetActorBase() : nullptr;
		auto* data = base ? base->actorEffects : nullptr;
		if (!data) {
			return;
		}
		const auto spells = Compact(data->spells, data->numSpells);
		const auto lev = Compact(data->levSpells, data->numlevSpells);
		const auto shouts = Compact(data->shouts, data->numShouts);
		if (spells || lev || shouts) {
			logger::info("doppel: base {:08X} spell list had empty entries, closed ({} spell(s), {} leveled, {} shout(s); {})", base->GetFormID(), spells,
				lev, shouts, a_when);
		}
	}

	void Spawn(RE::PlayerCharacter* a_player, bool a_cue)
	{
		KeepName("spawn");
		ScrubBaseSpells(a_player, "spawn");
		auto ref = a_player->PlaceObjectAtMe(a_player->GetActorBase(), false);
		auto* clone = ref ? ref->As<RE::Actor>() : nullptr;
		if (!clone) {
			logger::error("doppel: PlaceObjectAtMe(player base) failed; the flag goes off");
			g_summoned = false;
			Take(a_player, g.outSpell, g.outEffect);
			return;
		}
		const auto id = clone->GetFormID();
		const auto run = ++g_run;
		g_clone = id;
		g_packageLogged = false;
		g_revealed = false;
		g_setUp = false;
		g_pendingShow = nullptr;
		g_alpha = 0.0f;
		g_waitCue = a_cue;
		g_auraLost = false;
		g_cloneForm = g_devil;
		g_playerForm = Transform::IsTransformed(a_player);
		g_formWait = Clock::now() + std::chrono::seconds(1);
		a_player->AddAnimationGraphEventSink(CueSink::Get());  // once per graph (a rebuilt graph needs it again)
		// to the hidden spot in the placement frame, before its 3D loads (it loads there, out of sight); AI off and ghosted until shown
		g_hideSpot = a_player->GetPosition();
		g_hideSpot.z -= kHideDepth;
		clone->SetPosition(g_hideSpot, true);
		clone->EnableAI(false);
		ApplyLook(clone);
		// the player's name, not base 0x7's default ("Prisoner"): the base's unique-actor reference is now the clone, and the save
		// name seems to be read from it. Its crosshair prompt is hidden (mute.h).
		if (const char* name = a_player->GetDisplayFullName(); name && *name) {
			clone->SetDisplayName(name, true);
		}
		logger::info("doppel {:08X}: name '{}' (player '{}', base {:08X} '{}')", clone->GetFormID(), clone->GetDisplayFullName(),
			a_player->GetDisplayFullName(), a_player->GetActorBase()->GetFormID(), a_player->GetActorBase()->GetName());
		clone->SetHeading(a_player->GetHeading(false));
		clone->SetActivationBlocked(true);
		clone->formFlags |= RE::TESForm::RecordFlags::kIgnoreFriendlyHits;
		SetGhost(clone, true);  // the setting after the show (Reveal)
		SetTeammate(clone, true);
		g_handSpells.clear();
		g_style = -1;
		std::ranges::fill(g_handState, HandState{});
		{
			std::scoped_lock lock(g_gateLogLock);
			g_gateLogged.clear();
		}
		if (const auto n = g_emptyRefused.exchange(0)) {
			logger::info("doppel AI: {} hand emptying(s) of the last clone refused", n);
		}
		if (const auto n = g_pickupBlocked.exchange(0)) {
			logger::info("doppel AI: last clone's weapon pickups refused: {}", n);
		}
		PublishHands(clone, a_player);
		const auto loadout = ReadLoadout(a_player);
		Equip(clone, loadout);
		logger::info("doppel {:08X} ({}): placed, {} item(s) + {} hand spell(s) + shout {:08X} \"{}\" copied", id, Kind(), loadout.items.size(),
			(loadout.spells[0] ? 1 : 0) + (loadout.spells[1] ? 1 : 0), IdOf(loadout.shout), NameOf(loadout.shout));
		Later(100, [id, loadout, run]() { FinishSetup(id, loadout, run, 0); });
		Later(a_cue ? kCueTimeoutMs : kShowAfterMs, [id, run, a_cue]() {
			if (run == g_run && id == g_clone) {
				Reveal(a_cue ? "no sound cue in time" : "no clip");
			}
		});
		Later(250, [run]() { Tick(run); });
	}

	// ===== Ends =====

	void FlagOff(const char* a_why)
	{
		if (!g_summoned) {
			return;
		}
		g_summoned = false;
		if (g_taunt) {
			SetTaunt(false);
		}
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			Take(player, g.outSpell, g.outEffect);
		}
		logger::info("doppel: flag off ({})", a_why);
	}

	// main thread: the player's EX Taunt clip started: the clone to 1.3's spot in front, its combat idle (the dance)
	void TauntStarted(const char* a_how)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = CloneRef(g_clone);
		if (!player || !clone || !g_revealed || clone->IsDead()) {
			logger::info("doppel: taunt clip without a shown doppelganger ({}); nothing to do", a_how);
			return;
		}
		if (g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(30)) {
			return;
		}
		g_tauntBeats = 0;
		SetTaunt(true);
		g_tauntStart = Clock::now();
		{
			std::scoped_lock lock(g_drainLock);
			g_tauntAlive = g_worldSeconds;
		}
		SyncEnd(clone, "taunt");
		const auto pos = TauntSpot(player);
		clone->StopCombat();
		clone->MoveTo(player);
		clone->SetPosition(pos, true);
		clone->SetHeading(player->GetHeading(false));
		logger::info("doppel {:08X}: taunt ({}): placed in front", clone->GetFormID(), a_how);
		clone->AddAnimationGraphEventSink(CueSink::Get());  // the dance's cue (no duplicate if already added)
		CloneDance(clone->GetFormID(), 0, Clock::now());
		Taunt::DanceStarted(clone);
	}

	// the dance is the clone's combat idle (OAR, marker 0x81A), which needs its weapon fully out: a fresh clone is still in its draw,
	// and an idle sent then is dropped. Waits for kDrawn, sends the idle and checks that the dance clip started (its first cue, which also
	// hides the held weapons); if not, sends it again (every 300 ms, 6 tries).
	void CloneDance(RE::FormID a_id, int a_try, Clock::time_point a_start)
	{
		auto* clone = g_taunt ? CloneRef(a_id) : nullptr;
		if (!clone || clone->IsDead() || g_danceCue >= a_start) {
			return;
		}
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - a_start).count();
		if (!QuickDraw(clone)) {
			if (ms < 4000) {
				Later(100, [a_id, a_try, a_start]() { CloneDance(a_id, a_try, a_start); });
			} else {
				logger::info("doppel {:08X}: taunt: weapon not out within 4 s, no dance", a_id);
			}
			return;
		}
		if (a_try >= 6) {
			logger::info("doppel {:08X}: taunt: the dance never started ({} tries)", a_id, a_try);
			return;
		}
		// no IdleForceDefaultState here: on a clone still equipping it dropped the graph into the unarmed idle (MT_Idle) for good, the weapon
		// still counted as drawn, so no combat idle could play any more
		bool danced = false;
		if (auto* process = clone->GetActorRuntimeData().currentProcess; process && g.combatIdle) {
			danced = process->PlayIdle(clone, g.combatIdle, nullptr);
		}
		logger::info("doppel {:08X}: taunt: dance idle {} (try {}, {} ms after the start)", a_id, danced ? "sent" : "refused", a_try + 1, ms);
		Later(300, [a_id, a_try, a_start]() {
			if (g_danceCue >= a_start) {
				logger::info("doppel {:08X}: taunt: dance started", a_id);
			} else {
				CloneDance(a_id, a_try + 1, a_start);
			}
		});
	}

	// main thread: the dance stops with the idle-stop action, the weapon stays out; no IdleForceDefaultState (it can drop a drawn
	// clone into the unarmed idle for good). Only if both stops are refused: a
	// sheathe leaves the combat idle (Mimic::Tick draws again with the player). The held weapons show again.
	void StopDance(RE::Actor* a_clone, const char* a_why)
	{
		const auto id = a_clone->GetFormID();
		HideHeldWeapons(a_clone, false, "taunt cut short");
		const char* how = "ActionIdleStop";
		bool        ok = Mimic::PerformAction(a_clone, RE::DefaultObjectID::kActionIdleStop);
		if (!ok) {
			how = "ActionIdleStopInstant";
			ok = Mimic::PerformAction(a_clone, RE::DefaultObjectID::kActionIdleStopInstant);
		}
		if (!ok) {
			how = "sheathe";
			ok = Mimic::PerformAction(a_clone, RE::DefaultObjectID::kActionSheath);
		}
		logger::info("doppel {:08X}: taunt cut short ({}): dance stopped by {} ({})", id, a_why, how, ok ? "accepted" : "refused");
		a_clone->EvaluatePackage(true, false);
	}

	// tick (250 ms): no heartbeat from the player's clip for kTauntAliveGap of world time before the slash → the taunt was cut short
	void TauntWatch(RE::Actor* a_clone)
	{
		if (!g_taunt || !a_clone) {
			return;
		}
		float gap = 0.0f;
		{
			std::scoped_lock lock(g_drainLock);
			gap = g_worldSeconds - g_tauntAlive;
		}
		if (gap <= kTauntAliveGap) {
			return;
		}
		SetTaunt(false);
		const auto in = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_tauntStart).count();
		logger::info("doppel: taunt: no heartbeat from your clip for {:.1f} s ({:.1f} s after the start)", gap, in / 1000.0);
		StopDance(a_clone, "your clip was interrupted");
	}

	// one step of your turn to the clone; the camera keeps looking where it did
	void FaceStep(Clock::time_point a_start, Clock::time_point a_last, float a_turned)
	{
		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto*      clone = CloneRef(g_clone);
		const auto now = Clock::now();
		if (!g_taunt || !player || !clone || now - a_start > std::chrono::seconds(2)) {
			if (std::abs(a_turned) > 0.02f) {
				logger::info("doppel: taunt: you turned {:.0f} degrees to your doppelganger for the slash", a_turned * 57.2958f);
			}
			return;
		}
		const auto  d = clone->GetPosition() - player->GetPosition();
		const float most = kFaceSpeed * std::min(std::chrono::duration<float>(now - a_last).count(), 0.05f);
		if (std::hypot(d.x, d.y) > 10.0f) {
			const float body = player->GetAngleZ();
			const float turn = std::clamp(std::remainder(std::atan2(d.x, d.y) - body, 6.2831853f), -most, most);
			if (std::abs(turn) > 0.002f) {
				player->SetHeading(body + turn);
				a_turned += turn;
				auto* camera = RE::PlayerCamera::GetSingleton();
				if (camera && camera->currentState && camera->currentState->id == RE::CameraStates::kThirdPerson) {
					auto* third = static_cast<RE::ThirdPersonState*>(camera->currentState.get());
					if (third->freeRotationEnabled) {
						third->freeRotation.x = std::remainder(third->freeRotation.x - turn, 6.2831853f);
					}
				}
			}
		}
		Later(16, [a_start, now, a_turned]() { FaceStep(a_start, now, a_turned); });
	}

	void FaceClone() { FaceStep(Clock::now(), Clock::now(), 0.0f); }

	// main thread: the taunt's slash ($SDTtauntV2, 28.5 s in): the clone is dispelled and the player healed by 20 % of its health (1.3)
	void TauntSlash()
	{
		const auto since = Clock::now() - g_tauntStart;
		if (!g_taunt || since < std::chrono::seconds(20)) {
			return;  // too early: not the taunt clip's slash (the taunt was cut short)
		}
		SetTaunt(false);
		if (since > std::chrono::seconds(40)) {
			return;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = CloneRef(g_clone);
		if (!player || !clone) {
			return;
		}
		const float heal = Value(clone, AV::kHealth) * 0.2f;
		player->AsActorValueOwner()->RestoreActorValue(AV::kHealth, heal);
		logger::info("doppel {:08X}: taunt end: dispelled, player healed {:.0f}", clone->GetFormID(), heal);
		FlagOff("taunt end");
		Doppel::Sync("taunt end");
	}

	// main thread: the combat idle on the player (OAR: EX Taunt while the doppelganger marker is on). PlayIdle says true even when the
	// graph drops the idle (right after a summon + draw), so the clip's first cue is awaited and the idle re-sent (≤ 5 tries).
	void PlayTauntIdle(const char* a_why, int a_try = 0, Clock::time_point a_start = Clock::now())
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* process = player ? player->GetActorRuntimeData().currentProcess : nullptr;
		if (!process || !g.combatIdle || g_playerCue >= a_start) {
			SetOwnTaunt(false);
			return;
		}
		if (a_try >= 5) {
			SetOwnTaunt(false);
			logger::info("doppel: taunt key: the EX Taunt clip never started ({} tries; {})", a_try, a_why);
			return;
		}
		SetOwnTaunt(true);
		const bool ok = process->PlayIdle(player, g.combatIdle, nullptr);
		logger::info("doppel: taunt key: combat idle {} (try {}; {})", ok ? "sent" : "refused", a_try + 1, a_why);
		const std::string why = a_why;
		Later(400, [why, a_try, a_start]() { PlayTauntIdle(why.c_str(), a_try + 1, a_start); });
	}

	// the taunt key without the sync key: the plain combat idle, as a taunt mod plays it (OAR: the moveset's clip); no doppelganger needed.
	// The idle needs the weapon fully out, so a sheathed one is drawn first (≤ 3 s).
	bool g_plainWait = false;

	void PlainTauntRun(int a_try)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* process = player ? player->GetActorRuntimeData().currentProcess : nullptr;
		if (!g_plainWait || !process) {
			return;
		}
		if (QuickDraw(player)) {
			g_plainWait = false;
			Taunt::Expect();
			const bool ok = process->PlayIdle(player, g.combatIdle, nullptr);
			logger::info("doppel: taunt key without the sync key: combat idle {} (after {} ms)", ok ? "sent" : "refused", a_try * 50);
		} else if (a_try < 60) {
			Later(50, [a_try]() { PlainTauntRun(a_try + 1); });
		} else {
			g_plainWait = false;
			logger::info("doppel: taunt key without the sync key: weapon not out within 3 s");
		}
	}

	// while the clone is out: ends (died, lost, duration, magicka), per-second cost, follow, face tint
	constexpr int   kTickMs = 250;
	constexpr float kLostDistance = 3000.0f;
	int             g_defendClock = 0;  // ms towards the next idle check for the player's attackers

	// ===== Sneak =====
	int               g_sneakSends = 0;
	Clock::time_point g_sneakNext{};

	// Sneak with the player. An NPC's sneak state comes from its AI package, not from ActionSneak / Papyrus StartSneaking (both put the
	// graph into Sneak1HM_Idle for ~0.1 s, then the AI stands it up again).
	// doppel_simple (0x820, used by the clone only) gets the package flag Always Sneak while the player sneaks, then the AI re-evaluates.
	bool g_sneakFlag = false;

	// a_now: from the player's SneakStart / SneakStop graph event (no throttle, plus one ActionSneak so the stance changes in this frame;
	// with the package flag set the AI keeps it). The tick (250 ms) is the fallback for sneak changes that send no event.
	void KeepSneak(RE::Actor* a_clone, bool a_want, bool a_now)
	{
		if (!g.package) {
			return;
		}
		const bool want = a_want;
		const auto now = Clock::now();
		if (want == g_sneakFlag || (!a_now && now < g_sneakNext)) {
			return;
		}
		g_sneakNext = now + std::chrono::milliseconds(250);
		g_sneakFlag = want;
		auto& flags = g.package->packData.packFlags;
		if (want) {
			flags.set(RE::PACKAGE_DATA::GeneralFlag::kAlwaysSneak);
		} else {
			flags.reset(RE::PACKAGE_DATA::GeneralFlag::kAlwaysSneak);
		}
		if (!a_clone->IsInCombat()) {
			a_clone->EvaluatePackage(true, false);
			if (a_now && a_clone->AsActorState()->IsSneaking() != want && !Attacking(a_clone)) {
				Mimic::PerformAction(a_clone, RE::DefaultObjectID::kActionSneak);
			}
		}
		const auto id = a_clone->GetFormID();
		const auto n = ++g_sneakSends;
		Later(1000, [id, want, n]() {
			auto* c = CloneRef(id);
			if (c && (n <= 3 || n % 50 == 0)) {
				logger::info("doppel {:08X}: {} with you (package Always Sneak {}; sneaking 1 s later: {}; {} change(s) this session)", id,
					want ? "sneaks" : "stands up", want ? "on" : "off", c->AsActorState()->IsSneaking(), n);
			}
		});
	}

	void Tick(std::uint32_t a_run)
	{
		if (a_run != g_run || !g_summoned) {
			return;
		}
		KeepName("tick");
		auto* player = RE::PlayerCharacter::GetSingleton();
		ScrubBaseSpells(player, "tick");
		auto* clone = CloneRef(g_clone);
		if (clone && !clone->IsDeleted() && g_revealed) {
			KeepGhost(clone);
		}
		UpdateShield(clone && !clone->IsDeleted() ? clone : nullptr);
		if (!player) {
			return;
		}
		const char* end = nullptr;
		if (!clone || clone->IsDeleted()) {
			end = "the clone is gone";
		} else if (clone->IsDead()) {
			end = "the clone died";
		}
		if (end) {
			FlagOff(end);
			Doppel::Sync(end);
			return;
		}
		TauntWatch(clone);
		if (g_taunt && g_danceCue >= g_tauntStart && !g_hiddenWeapons.empty()) {
			HideHeldWeapons(clone, true, nullptr);  // a re-equip or 3D change brings new weapon objects; something may show them again
		}
		// follow: far away or in another cell than an interior player → beside the player again; not shown yet: kept at the hidden spot
		const bool otherCell = player->GetParentCell() && player->GetParentCell()->IsInteriorCell() && clone->GetParentCell() != player->GetParentCell();
		if (!g_revealed) {
			Pin(clone);
		} else if (otherCell || clone->GetPosition().GetDistance(player->GetPosition()) > kLostDistance ||
				   clone->GetWorldspace() != player->GetWorldspace()) {
			Recall(clone, player, otherCell ? "other cell" : "too far");
		}
		if (g_revealed) {
			KeepPackage(clone);
			DispelUnwanted(clone);
			if (g_defendClock += kTickMs; g_defendClock >= 1000) {
				g_defendClock = 0;
				Defend(clone, nullptr, "tick");
			}
			KeepSneak(clone, player->AsActorState()->IsSneaking(), false);
			Mimic::Tick();
		}
		if (g_setUp) {
			KeepForm(clone, player);
		}
		PublishHands(clone, player);
		if (!g_dancing) {  // an equip would end the dance
			for (const bool left : { false, true }) {
				SyncHand(clone, player, left, "tick", !g_aiGate && clone->IsInCombat());  // with the gate the AI never picks another hand
			}
			SyncShout(clone, player, "tick");
		}
		ApplyStyle(clone, player, "tick");
		if (clone->Is3DLoaded()) {
			ApplyLook(clone);
			CopyFaceTint(clone);  // a head rebuild drops it
			if (const int n = CopyBoneScales(clone); n > 0) {
				logger::info("doppel {:08X}: {} bone scale(s) copied again", clone->GetFormID(), n);
			}
			if (g_revealed) {
				KeepLight(clone);
			}
			if (g_revealed && Clock::now() >= g_auraAfter) {
				KeepAura(clone, false);
				KeepSparks(clone);
			}
		}
		Later(kTickMs, [a_run]() { Tick(a_run); });
	}

	// leftover clones of a save (a reference of the player's base that isn't the player): removed
	void RemoveLeftovers()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return;
		}
		std::vector<RE::Actor*> found;
		RE::ProcessLists::GetSingleton()->ForAllActors([&](RE::Actor* a_actor) {
			if (a_actor && !a_actor->IsPlayerRef() && a_actor->IsDynamicForm() && a_actor->GetActorBase() == player->GetActorBase() &&
				!a_actor->IsDeleted()) {
				found.push_back(a_actor);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		// disabled now, deleted later (as Banish): deleted in the load frame, the movement job still updated it (null cell → CTD)
		for (auto* a : found) {
			const auto id = a->GetFormID();
			logger::info("doppel {:08X}: left in the save; disabled, deleted in {} ms", id, kDeleteAfterMs);
			GuardName(kDeleteAfterMs + 3000, "load: leftover");
			SetTeammate(a, false);
			a->StopCombat();
			a->EnableAI(false);
			SafeDisable(a);
			Later(kDeleteAfterMs, [id]() {
				if (auto* e = CloneRef(id); e && e->IsDisabled() && id != g_clone) {
					e->SetDelete(true);
					logger::info("doppel {:08X} deleted (left in the save)", id);
				}
				KeepName("load: leftover deleted");
				GuardName(3000, "load: after the leftover delete");
			});
		}
	}

	// ===== Events =====
	// The player's equip changes (debounced: a weapon swap is an unequip + an equip, a favorites hotkey can change both hands) and the
	// clone entering combat (its new combat controller gets the style at once).

	constexpr int              kGearDelayMs = 150;
	std::atomic<std::uint32_t> g_gearGen{ 0 };

	class EventSink final :
		public RE::BSTEventSink<RE::TESEquipEvent>,
		public RE::BSTEventSink<RE::TESCombatEvent>,
		public RE::BSTEventSink<RE::TESHitEvent>,
		public RE::BSTEventSink<RE::TESSpellCastEvent>
	{
	public:
		static EventSink* Get()
		{
			static EventSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* a_event, RE::BSTEventSource<RE::TESEquipEvent>*) override
		{
			if (a_event && a_event->actor && g_clone && a_event->actor->GetFormID() == g_clone) {
				Later(100, []() {  // its new gear's 3D is attached by then
					if (auto* clone = CloneRef(g_clone); clone && g_summoned && clone->Is3DLoaded()) {
						ApplyLook(clone);
					}
				});
			} else if (a_event && a_event->actor && a_event->actor->IsPlayerRef()) {
				const auto gen = ++g_gearGen;
				Later(kGearDelayMs, [gen]() {
					auto* clone = CloneRef(g_clone);
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (gen == g_gearGen.load() && g_summoned && clone && player && !clone->IsDead()) {
						SyncGear(clone, player, "player equip change");
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		// the player hit by anyone but the clone (blocked hits count, as 1.3's OnImpact): the body double's 0.3 s window
		// a taunt mod's power cast with the recall key held: our taunt instead (its idle effect is gated)
		RE::BSEventNotifyControl ProcessEvent(const RE::TESSpellCastEvent* a_event, RE::BSTEventSource<RE::TESSpellCastEvent>*) override
		{
			if (a_event && a_event->object && a_event->object->IsPlayerRef()) {
				for (const auto& mod : g_tauntMods) {
					if (mod.form && mod.form->GetFormID() == a_event->spell) {
						SKSE::GetTaskInterface()->AddTask([]() { Doppel::TauntByMod("power"); });
					}
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* a_event, RE::BSTEventSource<RE::TESHitEvent>*) override
		{
			if (a_event && a_event->target && a_event->target->IsPlayerRef() &&
				!(a_event->cause && g_clone && a_event->cause->GetFormID() == g_clone)) {
				g_lastHitMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESCombatEvent* a_event, RE::BSTEventSource<RE::TESCombatEvent>*) override
		{
			if (!a_event || !a_event->actor || !g_clone || !a_event->newState.any(RE::ACTOR_COMBAT_STATE::kCombat)) {
				return RE::BSEventNotifyControl::kContinue;
			}
			if (a_event->actor->GetFormID() == g_clone) {
				SKSE::GetTaskInterface()->AddTask([]() {
					auto* clone = CloneRef(g_clone);
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (clone && player) {
						ApplyStyle(clone, player, "combat start");
					}
				});
			} else if (a_event->targetActor && a_event->targetActor->IsPlayerRef()) {
				const auto attacker = a_event->actor->GetFormID();
				SKSE::GetTaskInterface()->AddTask([attacker]() {
					if (auto* clone = CloneRef(g_clone); clone && g_summoned) {
						Defend(clone, RE::TESForm::LookupByID<RE::Actor>(attacker), "it attacks the player");
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
}

namespace Doppel
{
	void Install()
	{
		InstallGate();
		InstallShield();
		InstallGuard();
		InstallDecoyFilter();
		if (auto* serial = SKSE::GetSerializationInterface()) {  // co-save: the player's name (see "Player name"), the scabbard (yamato.h)
			serial->SetUniqueID('VSDT');
			serial->SetSaveCallback([](SKSE::SerializationInterface* a_intfc) {
				SaveName(a_intfc);
				Yamato::Save(a_intfc);
			});
			serial->SetLoadCallback(LoadName);
			serial->SetRevertCallback([](SKSE::SerializationInterface* a_intfc) {
				RevertName(a_intfc);
				Yamato::Revert();
			});
		}
	}

	void OnPluginsLoaded()
	{
		RegisterPrecision();
	}

	void Configure(const Settings& a_settings)
	{
		static Settings last{ -1.0f };
		if (last.cost == a_settings.cost && last.duration == a_settings.duration && last.ghost == a_settings.ghost &&
			last.distance == a_settings.distance && last.mimicForm == a_settings.mimicForm && last.sparePlayer == a_settings.sparePlayer &&
			last.spareAllies == a_settings.spareAllies && last.stand == a_settings.stand && last.shiftCost == a_settings.shiftCost &&
			last.shiftStamina == a_settings.shiftStamina) {
			return;  // menu changes of other options
		}
		last = a_settings;
		g_sparePlayer = a_settings.sparePlayer;
		g_spareAllies = a_settings.spareAllies;
		g_standOn = a_settings.stand;
		g_shiftCost = std::clamp(a_settings.shiftCost, 0.0f, 100.0f) / 100.0f;
		g_shiftStamina = std::clamp(a_settings.shiftStamina, 0.0f, 100.0f) / 100.0f;
		g_cost = std::max(0.0f, a_settings.cost);
		g_duration = std::max(0.0f, a_settings.duration);
		g_ghost = a_settings.ghost;
		g_distance = std::clamp(a_settings.distance, 0.0f, 1000.0f);
		g_mimic = a_settings.mimicForm;
		if (auto* clone = CloneRef(g_clone); clone && g_revealed) {  // menu: a shown clone at once
			KeepGhost(clone);
			UpdateShield(clone);
		}
		logger::info("doppel: cost {:.1f} {}, ghost {}, distance {:.0f}, mimic SDT {}, spare player {}, spare allies {}, stand guard {}, shift magicka {:.0f} % stamina {:.0f} %", g_cost.load(),
			g_duration.load() > 0.0f ? fmt::format("once, lasts {:.0f} s", g_duration.load()) : std::string("per second"), g_ghost.load(),
			g_distance.load(), g_mimic.load(), g_sparePlayer.load(), g_spareAllies.load(), g_standOn.load(), g_shiftCost.load() * 100.0f, g_shiftStamina.load() * 100.0f);
	}

	bool OnDataLoaded()
	{
		bool ok = true;
		g.doppelSpell = Lookup<RE::SpellItem>(0x819, kPlugin, ok);
		g.doppelEffect = Lookup<RE::EffectSetting>(0x81A, kPlugin, ok);
		g.outSpell = Lookup<RE::SpellItem>(0x83B, kPlugin, ok);
		g.outEffect = Lookup<RE::EffectSetting>(0x83A, kPlugin, ok);
		g.package = Lookup<RE::TESPackage>(0x820, kPlugin, ok);
		g.outOfMana = Lookup<RE::TESForm>(0x837, kPlugin, ok);
		g.banishSound = Lookup<RE::TESForm>(0x86C, kPlugin, ok);
		g.aura = Lookup<RE::TESEffectShader>(0x82E, kPlugin, ok);
		g.auraSpell = Lookup<RE::SpellItem>(0xD7D, kPlugin, ok);
		g.auraEffect = Lookup<RE::EffectSetting>(0xD7C, kPlugin, ok);
		g.leftSlot = Lookup<RE::BGSEquipSlot>(0x13F43, "Skyrim.esm", ok);
		g.rightSlot = Lookup<RE::BGSEquipSlot>(0x13F42, "Skyrim.esm", ok);
		g.shout = Lookup<RE::TESShout>(0x826, kPlugin, ok);
		g.styles[kMelee] = Lookup<RE::TESCombatStyle>(0x81E, kPlugin, ok);
		g.styles[kMagic] = Lookup<RE::TESCombatStyle>(0x81F, kPlugin, ok);
		g.styles[kRanged] = Lookup<RE::TESCombatStyle>(0x81D, kPlugin, ok);
		g.styles[kHybrid] = Lookup<RE::TESCombatStyle>(0x882, kPlugin, ok);
		g.styles[kUnarmed] = Lookup<RE::TESCombatStyle>(0xD7E, kPlugin, ok);
		g.uiNote = Lookup<RE::TESForm>(0x8EB, kJCE, ok);
		if (auto* fx = Lookup<RE::EffectSetting>(0x85B, kPlugin, ok)) {
			g.flamesArt = fx->data.hitEffectArt;
		}
		g.arrivalArt = Lookup<RE::BGSArtObject>(0xD81, kPlugin, ok);
		g.shardsArt = Lookup<RE::BGSArtObject>(0xD82, kPlugin, ok);
		g.banishShader = Lookup<RE::TESEffectShader>(0xD8E, kPlugin, ok);
		g.banishHazard = Lookup<RE::BGSHazard>(0xD90, kPlugin, ok);
		g.sparksEffect = Lookup<RE::EffectSetting>(0xD86, kPlugin, ok);
		g.sparksSpell = Lookup<RE::SpellItem>(0xD87, kPlugin, ok);
		g.syncSound = Lookup<RE::TESForm>(0x812, kPlugin, ok);
		g.syncVFX = Lookup<RE::BGSReferenceEffect>(0x884, kPlugin, ok);
		g.selfDestruct = Lookup<RE::SpellItem>(0x88A, kPlugin, ok);
		g.timeSlow = Lookup<RE::SpellItem>(0x813, kPlugin, ok);
		g.cooldown = Lookup<RE::TESGlobal>(0x87B, kPlugin, ok);
		g.danceGate = Lookup<RE::TESGlobal>(0x800, kPlugin, ok);
		g.combatIdle = Lookup<RE::TESIdleForm>(0x0B8C73, "Skyrim.esm", ok);
		// Flames of Coldharbour is not a master: its hand flames (summon) and the body double's cold fire spells are optional
		if (RE::TESDataHandler::GetSingleton()->LookupModByName(kColdharbour)) {
			bool cold = true;
			g.handFlameArt = Lookup<RE::BGSArtObject>(0x83D, kColdharbour, cold);
			g.coldBolt = Lookup<RE::SpellItem>(0x814, kColdharbour, cold);
			g.coldCombustion = Lookup<RE::SpellItem>(0x825, kColdharbour, cold);
			g.coldBlast = Lookup<RE::TESBoundObject>(0x87F, kColdharbour, cold);
		} else {
			logger::info("doppel: {} not loaded: no cold fire at the summon or the body double", kColdharbour);
		}
		if (!ok) {
			logger::error("doppel: forms missing; the doppelganger is off");
			return false;
		}
		FindTauntMods();
		for (int i = 0; i < kStyles; ++i) {
			g_shoutMult[i] = g.styles[i]->generalData.shoutScoreMult;
			// never backs away from its target (the clone's own styles; magic / ranged kept distance this way)
			logger::info("doppel: style {} fall-back {:.2f} -> 0, avoid threat {:.2f}", kStyleName[i], g.styles[i]->closeRangeData.fallbackMult,
				g.styles[i]->generalData.avoidThreatChance);
			g.styles[i]->closeRangeData.fallbackMult = 0.0f;
		}
		auto* events = RE::ScriptEventSourceHolder::GetSingleton();
		events->AddEventSink<RE::TESEquipEvent>(EventSink::Get());
		events->AddEventSink<RE::TESCombatEvent>(EventSink::Get());
		events->AddEventSink<RE::TESHitEvent>(EventSink::Get());
		events->AddEventSink<RE::TESSpellCastEvent>(EventSink::Get());
		if (auto* base = RE::TESForm::LookupByID<RE::TESNPC>(0x7)) {
			g_defaultName = base->fullName.c_str() ? base->fullName.c_str() : "";
			logger::info("doppel: base {:08X} default name '{}'", base->GetFormID(), g_defaultName);
		}
		g_ready = true;
		logger::info("doppel: ready");
		return true;
	}

	void OnGameLoaded()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player) {
			return;
		}
		// dismissed on every load (no persistence): flag off, its marker off, clones left in the save removed
		Take(player, g.outSpell, g.outEffect);
		KeepName("game loaded");
		g_nameResets = 0;
		WatchName(++g_nameRun);
		RemoveLeftovers();
		g_cooldownEnd = {};  // the body double cooldown doesn't outlive a load (1.3's global would stay 1 in a save taken during it)
		if (g.cooldown) {
			g.cooldown->value = 0.0f;
		}
		UpdateGate();  // a save made with the key held carries 1
		logger::info("doppel: game loaded, not summoned");
	}

	void Reset()
	{
		g_playerName.clear();  // another save, maybe another character
		Unlight("reset");
		g_seenName.clear();
		g_nameGuard = {};
		g_summoned = false;
		g_devil = false;
		g_cloneForm = false;
		g_playerForm = false;
		g_defendClock = 0;
		g_clone = 0;
		UpdateShield(nullptr);
		g_ghostHold = {};
		g_aiClone = 0;
		g_endSent = false;
		g_revealed = false;
		g_setUp = false;
		g_pendingShow = nullptr;
		g_waitCue = false;
		g_dancing = false;  // before SetTaunt: no call on the old game's clone
		SetTaunt(false);
		g_tauntPrep = false;
		g_plainWait = false;
		g_syncKeyDown = false;
		SetOwnTaunt(false);
		g_hiddenWeapons.clear();
		g_handSpells.clear();
		g_style = -1;
		++g_run;
	}

	bool IsSummoned() { return g_summoned; }
	bool IsShown() { return g_revealed && CloneRef(g_clone); }

	void OnSave() { KeepName("save"); }

	void OnEffectUpdate(RE::ActiveEffect* a_effect, float a_delta)
	{
		if (!g_ready || a_delta <= 0.0f || !g.outEffect || a_effect->GetBaseObject() != g.outEffect || !g_summoned || g_endSent ||
			a_effect->flags.any(RE::ActiveEffect::Flag::kInactive, RE::ActiveEffect::Flag::kDispelled)) {
			return;
		}
		auto* ref = a_effect->target ? a_effect->target->GetTargetStatsObject() : nullptr;
		if (!ref || !ref->IsPlayerRef()) {
			return;
		}
		auto*       player = static_cast<RE::PlayerCharacter*>(ref);
		{
			std::scoped_lock lock(g_drainLock);
			g_worldSeconds += a_delta;  // the taunt heartbeat's clock
		}
		const char* end = nullptr;
		if (const float dur = g_duration.load(); dur > 0.0f) {
			std::scoped_lock lock(g_drainLock);
			if ((g_outSeconds += a_delta) >= dur) {
				end = "duration over";
			}
		} else {
			auto*       av = player->AsActorValueOwner();
			const float pay = g_cost.load() * a_delta;
			if (av->GetActorValue(AV::kMagicka) >= pay) {
				av->DamageActorValue(AV::kMagicka, pay);
			} else {
				end = "out of magicka";
			}
		}
		if (end && !g_endSent.exchange(true)) {
			SKSE::GetTaskInterface()->AddTask([end]() {
				if (!g_summoned) {
					return;
				}
				if (std::string_view(end) == "out of magicka") {
					if (auto* p = RE::PlayerCharacter::GetSingleton()) {
						PlaySound(g.outOfMana, p);
					}
				}
				FlagOff(end);
				Doppel::Sync(end);
			});
		}
	}

	void HoldGhost(int a_ms, const char* a_why)
	{
		g_ghostHold = (std::max)(g_ghostHold, Clock::now() + std::chrono::milliseconds(a_ms));
		if (auto* clone = CloneRef(g_clone); clone && g_revealed && !clone->IsDeleted()) {
			logger::info("doppel {:08X}: ghosted for {} ms ({})", clone->GetFormID(), a_ms, a_why);
			KeepGhost(clone);
			UpdateShield(clone);
		}
	}

	void SyncHold(bool a_on)
	{
		auto* clone = CloneRef(g_clone);
		if (!a_on) {
			SyncEnd(clone, "recall key let go");
			return;
		}
		if (Dancing()) {
			return;  // the dance has its spot
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !clone || !g_revealed || clone->IsDeleted() || clone->IsDead() || !clone->Is3DLoaded() || g_syncHeld) {
			logger::info("doppel: sync: no doppelganger out");
			return;
		}
		g_syncHeld = true;
		const auto run = ++g_syncRun;
		Mimic::SetSyncHeld(true);
		if (Mimic::GetTrigger() == Mimic::Trigger::kHoldToPause) {
			logger::info("doppel: sync held: mimic paused, the clone fights on its own");
			return;
		}
		g_syncControls = true;
		clone->SetPlayerControls(true);  // AI off + controls-driven movement
		clone->EnableAI(true);           // AI on again (1.3 did the same): with it off the clone's 3D and graph stop updating
		SyncFace(clone, player);
		logger::info("doppel: sync on: the clone moves with your input (controls driven {})", clone->GetPlayerControls());
		Later(kSyncStepMs, [run]() { SyncStep(run); });
	}

	void RecallByKey()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = CloneRef(g_clone);
		if (!player || !clone || !g_revealed || clone->IsDeleted() || clone->IsDead() || !clone->Is3DLoaded()) {
			logger::info("doppel: recall key: no doppelganger out");
			return;
		}
		if (g_tauntPrep || (g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(33))) {
			logger::info("doppel: recall key: ignored during the taunt (the dance has its spot)");
			return;
		}
		Recall(clone, player, "recall key");
		// 1.3's sync: the spark art on the player (vsdtsyncA1's hit art) and the sync VFX on the clone, with JCE's low end-spark sound.
		// Here the whole VFX (art + shader) on both; the player's half came at the key press (RecallPressFx)
		if (!PlayerSyncedLately()) {
			SyncFx(player, true);
		}
		SyncFx(clone, false);
	}

	bool Dancing() { return g_taunt || g_tauntPrep; }
	bool InDance() { return g_taunt; }
	bool DanceHeld() { return g_dancing; }

	void OnTauntCancelled()
	{
		auto* clone = g_taunt ? CloneRef(g_clone) : nullptr;
		if (clone && !clone->IsDead()) {
			SetTaunt(false);
			StopDance(clone, "you dodged / blocked");
		}
	}

	void OnPlayerSneak(bool a_sneaking)
	{
		auto* clone = CloneRef(g_clone);
		if (clone && g_revealed && !clone->IsDead()) {
			KeepSneak(clone, a_sneaking, true);
		}
	}

	void RecallPressFx()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = CloneRef(g_clone);
		if (!player || !clone || !g_revealed || clone->IsDead() || (g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(33))) {
			return;
		}
		SyncFx(player, true);
		g_playerSyncAt = Clock::now();
	}

	void TapSyncFx(const char* a_what)
	{
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			SyncFx(player, true);
			g_playerSyncAt = Clock::now();
			logger::info("doppel: sync sparks at the tap ({})", a_what);
		}
	}

	// 1.3's body double (vsdtdoppelshift BodyDoubleSelfDestruct): a shift within 0.3 s of a hit on the player leaves the clone behind
	// as a decoy that blows up (Flames of Coldharbour bolt + combustion, chain lightning at its target), time slows around the player,
	// the player is healed by 20 % of the clone's health, the clone is banished and no summon works for 30 s (end: spark + sync VFX).
	constexpr int kBodyDoubleWindowMs = 300;
	constexpr int kCooldownSeconds = 30;

	void BodyDouble(RE::PlayerCharacter* a_player, RE::Actor* a_clone)
	{
		auto* target = a_clone->GetActorRuntimeData().currentCombatTarget.get().get();
		g_decoyId = a_clone->GetFormID();
		g_decoyUntilMs = NowMs() + 8000;  // long enough for the bolt's flight and the combustion
		// aimed missiles fly where the caster faces: turn the decoy to its
		// target, cast a frame later (the magic node's transform follows the heading in the next update)
		if (target) {
			const auto d = target->GetPosition() - a_clone->GetPosition();
			a_clone->SetHeading(std::atan2(d.x, d.y));
			a_clone->data.angle.x = -std::atan2(d.z, std::hypot(d.x, d.y));
		}
		const auto cloneHandle = a_clone->GetHandle();
		const auto targetHandle = target ? target->GetHandle() : RE::ActorHandle();
		Later(20, [cloneHandle, targetHandle]() {
			auto clone = cloneHandle.get();
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!clone || !player) {
				return;
			}
			auto  aim = targetHandle.get();
			auto* at = aim ? aim.get() : clone.get();
			if (auto* caster = clone->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
				for (auto* spell : { g.coldBolt, g.coldCombustion, g.selfDestruct }) {
					if (spell) {
						caster->CastSpellImmediate(spell, false, at, 1.0f, false, 0.0f, clone.get());
					}
				}
				// the lightning also goes to the player (a streak between the two; its effects are kept off the player by DecoyAddTarget)
				if (g.selfDestruct) {
					caster->CastSpellImmediate(g.selfDestruct, false, player, 1.0f, false, 0.0f, clone.get());
				}
			}
			if (g.coldBlast) {
				clone->PlaceObjectAtMe(g.coldBlast, false);  // a cold blast where the decoy stood
			}
		});
		Cast(a_player, g.timeSlow);
		const float heal = Value(a_clone, AV::kHealth) * 0.2f;
		a_player->AsActorValueOwner()->RestoreActorValue(AV::kHealth, heal);
		logger::info("doppel {:08X}: body double (target {:08X}): exploded, player healed {:.0f}, summon cooldown {} s", a_clone->GetFormID(),
			target ? target->GetFormID() : 0, heal, kCooldownSeconds);
		FlagOff("body double");
		const auto id = g_clone;  // as Sync's banish, but it vanishes at once
		g_clone = 0;
		UpdateShield(nullptr);
		g_aiClone = 0;
		++g_run;
		Vanish(id, "body double");
		g_cooldownEnd = Clock::now() + std::chrono::seconds(kCooldownSeconds);
		if (g.cooldown) {
			g.cooldown->value = 1.0f;
		}
		Later(kCooldownSeconds * 1000, []() {
			if (Clock::now() + std::chrono::milliseconds(100) < g_cooldownEnd) {
				return;  // a newer cooldown runs
			}
			if (g.cooldown) {
				g.cooldown->value = 0.0f;
			}
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return;
			}
			PlaySound(g.syncSound, player);
			if (g.syncVFX) {
				if (auto* art = g.syncVFX->data.artObject) {
					player->ApplyArtObject(art, -1.0f);
				}
				if (auto* shader = g.syncVFX->data.effectShader) {
					player->ApplyEffectShader(shader, 1.5f);
				}
			}
			logger::info("doppel: body double cooldown over");
		});
	}

	// 1.3's "doppel shift" (vsdtdoppelshift: hold sync + Sprint): the player and the clone swap places at once, for 10 % of the player's
	// max magicka and stamina. The arrival streaks play on both, each along its own jump (from where it was to where it is now).

	void ShiftByKey()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* clone = CloneRef(g_clone);
		if (!player || !clone || !g_revealed || clone->IsDeleted() || clone->IsDead() || !clone->Is3DLoaded()) {
			logger::info("doppel: shift: no doppelganger out");
			return;
		}
		if (g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(33)) {
			logger::info("doppel: shift: ignored during the taunt");
			return;
		}
		if (clone->GetParentCell() != player->GetParentCell() && !(clone->GetWorldspace() && clone->GetWorldspace() == player->GetWorldspace())) {
			logger::info("doppel: shift: the doppelganger is in another cell");
			return;
		}
		auto*       av = player->AsActorValueOwner();
		const float magicka = av->GetPermanentActorValue(AV::kMagicka) * g_shiftCost.load();
		const float stamina = av->GetPermanentActorValue(AV::kStamina) * g_shiftStamina.load();
		if (av->GetActorValue(AV::kMagicka) < magicka) {
			Notify("Doppel shift: not enough Magicka");
			logger::info("doppel: shift refused, magicka {:.0f} < {:.0f}", av->GetActorValue(AV::kMagicka), magicka);
			return;
		}
		av->DamageActorValue(AV::kMagicka, magicka);
		av->DamageActorValue(AV::kStamina, stamina);
		const auto here = player->GetPosition();
		const auto there = clone->GetPosition();
		clone->SetPosition(here, true);
		player->SetPosition(there, true);
		PlaySound(g.syncSound, player);
		if (g.arrivalArt) {
			for (auto [a, dir] : { std::pair<RE::Actor*, RE::NiPoint3>{ player, there - here }, { clone, here - there } }) {
				a->ApplyArtObject(g.arrivalArt, 2.0f, nullptr, false, false, a->Get3D(false));
				AimArtAt(a, g.arrivalArt, dir, kArrivalAxis, RE::NiPoint3{ 0.0f, 0.0f, kArrivalHeight }, kArrivalScale);
			}
		}
		const auto sinceHit = NowMs() - g_lastHitMs.load();
		logger::info("doppel: shift: swapped places ({:.0f} units; paid {:.0f} magicka, {:.0f} stamina; last hit {} ms ago)", here.GetDistance(there),
			magicka, stamina, sinceHit);
		if (sinceHit <= kBodyDoubleWindowMs) {
			BodyDouble(player, clone);
		}
	}

	void SyncKey(bool a_down)
	{
		g_syncKeyDown = a_down;
		UpdateGate();
	}

	int TauntModKey()
	{
		return g_tauntHotkey ? static_cast<int>(g_tauntHotkey->value) : 0;
	}

	void TauntByMod(const char* a_how)
	{
		if (g_syncKeyDown && KnowsShout()) {
			logger::info("doppel: taunt mod's {} with the recall key held: our taunt", a_how);
			TauntByKey();
		}
	}

	void PlainTaunt()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player || !g.combatIdle || g_plainWait || g_tauntPrep || g_ownTaunt ||
			(g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(33))) {
			return;
		}
		if (auto* right = player->GetEquippedObject(false); !right || !right->IsWeapon()) {
			Notify("Taunt needs a weapon in the right hand");
			logger::info("doppel: taunt key: no weapon in the right hand");
			return;
		}
		g_plainWait = true;
		PlainTauntRun(0);
	}

	void TauntByKey()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player || !g.combatIdle || g_tauntPrep || g_ownTaunt || (g_taunt && Clock::now() - g_tauntStart < std::chrono::seconds(33))) {
			return;  // a taunt runs, or the key already waits for one
		}
		// the combat idle only exists in a weapon stance: magic, shield or fists alone play nothing
		auto* right = player->GetEquippedObject(false);
		if (!right || !right->IsWeapon()) {
			Notify("Taunt needs a weapon in the right hand");
			logger::info("doppel: taunt key: no weapon in the right hand");
			return;
		}
		g_plainWait = false;
		SyncEnd(CloneRef(g_clone), "taunt");
		const bool drawn = player->AsActorState()->IsWeaponDrawn();
		const bool out = g_summoned && g_revealed && CloneRef(g_clone);
		if (!out && !g_summoned) {
			// summon as the shout's tap would (cost, human / devil by the weapon state at the press), shown at once
			if (Toggle(drawn) == Tap::kRefused) {
				return;
			}
			g_spawnForTaunt = true;
			Sync("taunt key");
		}
		if (!drawn) {
			player->DrawWeaponMagicHands(true);
		}
		// wait (≤ 5 s) until the clone shows and both weapons are out, then taunt: the clone's dance and the player's clip both start at
		// the clip's first cue and must stay in step to the slash, so the clone may not still be drawing then
		struct Wait
		{
			static void Run(bool a_wasOut, int a_try)
			{
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (!g_summoned || !player) {
					SetTauntPrep(false);
					return;
				}
				auto*      clone = g_revealed ? CloneRef(g_clone) : nullptr;
				const bool cloneReady = clone && QuickDraw(clone);
				const bool ready = QuickDraw(player);  // its equip clips through too
				if (cloneReady && ready) {
					SetTauntPrep(false);
					PlayTauntIdle(a_wasOut ? "doppelganger out" : "after the summon");
					logger::info("doppel: taunt key: both weapons out after {} ms", a_try * 50);
				} else if (a_try < 100) {
					Later(50, [a_wasOut, a_try]() { Run(a_wasOut, a_try + 1); });
				} else {
					SetTauntPrep(false);
					logger::info("doppel: taunt key: doppelganger shown {}, weapons out (player {}, clone {}) not within 5 s", clone != nullptr,
						ready, cloneReady);
				}
			}
		};
		SetTauntPrep(true);
		Wait::Run(out, 0);
	}

	Tap Toggle(bool a_weaponDrawn)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player) {
			return Tap::kRefused;
		}
		if (g_summoned) {
			FlagOff("tap");
			return Tap::kBanish;
		}
		if (const auto now = Clock::now(); now < g_cooldownEnd) {
			const auto left = std::chrono::duration_cast<std::chrono::seconds>(g_cooldownEnd - now).count() + 1;
			PlaySound(g.uiNote, player);
			Notify(fmt::format("Doppelganger: recovering from the body double ({} s)", left).c_str());
			logger::info("doppel: summon refused, body double cooldown ({} s left)", left);
			return Tap::kRefused;
		}
		const float cost = g_cost.load();
		if (Value(player, AV::kMagicka) < cost) {
			PlaySound(g.uiNote, player);
			Notify("Doppelganger: Not enough Magicka");
			logger::info("doppel: summon refused, {:.1f} magicka < cost {:.1f}", Value(player, AV::kMagicka), cost);
			return Tap::kRefused;
		}
		player->AsActorValueOwner()->DamageActorValue(AV::kMagicka, cost);
		g_summoned = true;
		g_devil = a_weaponDrawn;
		{
			std::scoped_lock lock(g_drainLock);
			g_outSeconds = 0.0f;
		}
		g_endSent = false;
		Give(player, g.outSpell);
		logger::info("doppel: flag on ({}), paid {:.1f}", Kind(), cost);
		return g_devil ? Tap::kSummonDevil : Tap::kSummon;
	}

	// the arrival streaks leave the player's hand as the summon clip's arm stretches out (swing 0.873 -> 0.923 s, FK), before the clone
	// shows at the sound cue (0.99 s): played on the player, aimed at the spot the clone will take. Started by the clip's
	// cue PIE.$SDTdoppelStreaks (0.875 s): a timer from the clip marker came ~0.4 s early (the clip starts after the marker's blend)
	void StreaksFromHand()
	{
		auto* p = RE::PlayerCharacter::GetSingleton();
		if (!g_summoned || g_revealed || !g_waitCue || g_streaksRun == g_run || !g.arrivalArt || !p || !p->Get3D(false)) {
			return;
		}
		g_streaksRun = g_run;
		const auto spot = g_spawnForTaunt ? TauntSpot(p) : SpotBeside(p);
		const auto span = spot - p->GetPosition();
		p->ApplyArtObject(g.arrivalArt, 2.0f, nullptr, false, false, p->Get3D(false));
		AimArtAt(p, g.arrivalArt, span, kArrivalAxis, span * (1.0f - kArrivalToward) + RE::NiPoint3{ 0.0f, 0.0f, kArrivalHeight }, kArrivalScale);
		logger::info("doppel: arrival streaks from your hand (summon clip cue)");
	}

	// ===== Form clips =====
	// The clone plays its own shout clip with the player's transform / untransform (no effects: the player's clip has them) unless it is
	// busy (attacking, blocking, staggered, in the air): then only its look changes. The look changes at the player's stage time.

	Clock::time_point g_formClipEnd{};
	RE::FormID        g_formClipClone = 0;

	bool Busy(RE::Actor* a_clone, const char*& a_why)
	{
		bool flag = false;
		if (a_clone->AsActorState()->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone) {
			a_why = "attacking";
		} else if (a_clone->IsBlocking()) {
			a_why = "blocking";
		} else if (a_clone->GetGraphVariableBool("IsStaggering", flag) && flag) {
			a_why = "staggered";
		} else if (a_clone->GetGraphVariableBool("bInJumpState", flag) && flag) {
			a_why = "in the air";
		} else {
			return false;
		}
		return true;
	}

	void SummonCue(const char* a_why)
	{
		if (g_waitCue) {
			Reveal(a_why);
		}
	}

	void PlayerFormClip(bool a_transform, int a_stageMs)
	{
		auto* clone = CloneRef(g_clone);
		if (!clone || !g_summoned || !g_revealed || !g_mimic.load() || !clone->Is3DLoaded() || clone->IsDead() ||
			Transform::IsTransformed(clone) == a_transform) {
			return;
		}
		const char* why = nullptr;
		if (Busy(clone, why)) {
			logger::info("doppel {:08X}: no {} clip ({}); only the look follows", clone->GetFormID(), a_transform ? "transform" : "untransform", why);
		} else {
			Shout::PlayOnClone(clone, a_transform);
			g_formClipClone = clone->GetFormID();
			g_formClipEnd = Clock::now() + std::chrono::milliseconds(a_transform ? 1870 : 1240);  // the clips' lengths
		}
		// the look at the player's stage (its stage task was queued first, so the player has changed by then)
		const auto id = clone->GetFormID();
		Later(a_stageMs + 15, [id]() {
			auto* c = CloneRef(id);
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (c && player && id == g_clone && g_summoned) {
				g_formWait = {};
				KeepForm(c, player);
			}
		});
	}

	bool CutFormClip(RE::Actor* a_clone)
	{
		if (!a_clone || a_clone->GetFormID() != g_formClipClone || Clock::now() >= g_formClipEnd) {
			return false;
		}
		g_formClipEnd = {};
		a_clone->NotifyAnimationGraph("shoutStop");
		return true;
	}

	void Sync(const char* a_when, bool a_cue)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g_ready || !player) {
			return;
		}
		const bool out = CloneRef(g_clone) != nullptr;
		if (g_summoned && !out) {
			logger::info("doppel: sync ({}): summoned, no clone -> spawn", a_when);
			Spawn(player, a_cue);
			if (a_cue) {
				// the player's half of the summon sync: played at the tap's decision (TapSyncFx); here only if that didn't happen
				if (!PlayerSyncedLately()) {
					SyncFx(player, true);
				}
			}
		} else if (!g_summoned && g_clone) {
			logger::info("doppel: sync ({}): not summoned -> banish", a_when);
			const auto id = g_clone;
			g_clone = 0;
			UpdateShield(nullptr);
			g_aiClone = 0;
			++g_run;
			Banish(id, a_when, a_cue ? kClipFadeAfterMs : kFadeAfterMs);  // a_cue: from the banish clip's payload time
		}
	}
}
