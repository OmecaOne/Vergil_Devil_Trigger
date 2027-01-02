// Visual-only transformation (port of Dante's Devil Trigger visual.cpp, one costume). Design and engine facts from Fitting Room 1.2.0
// (maartenharms/fitting-room, GPL-3, BipedHooks.cpp, REAugments.cpp, BipedPost.cpp, VersionCheck.cpp). AE IDs below; the (SE, AE) pairs
// are in the code. AE IDs and offsets checked on 1.7.104, SE ones taken from Fitting Room (measured there on 1.5.97).
//
// - The engine rebuilds an actor's equipment 3D in ID 24725 (equip change, load, cell change, race menu, UpdateEquipment). At +0x1EF it
//   calls ID 16096 with the worn-armor visitor (vtable ID 195851, loaded by a lea right before the call); that pass stages every worn
//   armor's armature into the biped. We run that pass unchanged with the engine's own visitor (Fitting Room: a proxy visitor crashed
//   Immersive Equipment Displays), then stage the costume with ID 17792 ApplyArmorAddon (last call per slot wins, so it also replaces
//   VisualWardrobe looks drawn during the pass). +0xFC calls 16096 too, with a different (checking) visitor: not hooked.
// - Every other armor slot (amulet, ring, cloak, mod slots) is hidden: NiAVObject kHidden on objects[slot].partClone, at once and
//   again from queued tasks (uncached models get their clone later). Skin parts stay (beast tails), except slot 52 (genitals under the
//   costume) and the slots of the costume's armor record: its one body armature draws the whole demon (head, hands, feet), so skin
//   hands and feet there would poke through. Shields stay too (slot 39 or any armor flagged as a shield). Flags are cleared on the next pass of an actor we hid things on
//   (clones are reused across rebuilds).
// - Gameplay honesty: objects[slot].item of the costume slots is set back to the real worn armor (or the skin); .addon/.part keep drawing
//   the costume. Engine code (armor skill XP, equip conflicts) reads .item.
// - ID 24724 asks InventoryChanges::GetWornMask (ID 16044, call at +0x80) which head slots are covered to hide the FaceGen head and hair.
//   For a transformed actor we add the slots the costume really staged (measured on the biped) plus its armor record's slots (head, hair).
// - The 1st-person pass (player only) is told apart by the biped at visitor+0x18, read only behind the vtable check.
// - Head: with the head bit (slot 30) set, ID 24724 hides only the FaceGen node and skips the hair (disassembly: test mask,
//   1<<headObject -> or [faceNode+0xF4],1 -> return). In game the hair still showed through the costume, so the 3rd-person pass
//   also hides the face node and every head part node (every node whose name contains a head part's editor ID, extra parts included) itself,
//   inside the pass, again from tasks, and from a ~10 s watch after the pass that logs anything visible again. On untransform they are shown again inside the pass only: 24724 runs right after the pass (24725+0x2EB) and hides the
//   hair again if a real helmet asks for it; a queued show would undo that.

#include "visual.h"

#include "yamato.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Visual
{
	namespace
	{
		// ===== Forms =====

		constexpr std::string_view kPlugin = "OmecaOneVergilSDT.esp";
		constexpr RE::FormID       kCostumeID = 0xD63;  // Vergilsindeviltrigger1

		constexpr std::uint32_t kGenitalBit = 22;  // slot 52

		RE::TESObjectARMO* g_costume = nullptr;
		std::uint32_t      g_costumeSlots = 0;  // the armor record's slot mask

		// Psijic-style forming / dissolving (vsdtFadeInFXS 0xD7F / vsdtFadeOutFXS 0xD80, copies of TimeFadeIn/Out01FXS ×0.2)
		constexpr RE::FormID kFadeInID = 0xD7F;
		constexpr RE::FormID kFadeOutID = 0xD80;
		RE::TESEffectShader* g_fadeShader[2] = {};  // [out, in]

		// ===== Engine functions =====

		// stages an armor's armature for the race into the biped (last call per slot wins)
		bool ApplyArmorAddon(RE::TESObjectARMO* a_armor, RE::TESRace* a_race, const RE::BSTSmartPointer<RE::BipedAnim>& a_holder, bool a_female)
		{
			using func_t = bool (*)(RE::TESObjectARMO*, RE::TESRace*, const void*, bool);
			static REL::Relocation<func_t> func{ REL::RelocationID(17392, 17792) };
			return func(a_armor, a_race, &a_holder, a_female);
		}

		// SetEquipFlag + UpdateEquipment: make the engine rebuild the actor's equipment 3D (runs the worn pass)
		void SetEquipFlag(RE::AIProcess* a_process)
		{
			using func_t = void (*)(RE::AIProcess*, std::uint8_t);
			static REL::Relocation<func_t> func{ REL::RelocationID(38867, 39907) };
			func(a_process, 1);
		}

		void UpdateEquipment(RE::AIProcess* a_process, RE::Actor* a_actor)
		{
			using func_t = void (*)(RE::AIProcess*, RE::Actor*);
			static REL::Relocation<func_t> func{ REL::RelocationID(38404, 39395) };
			func(a_process, a_actor);
		}

		// ===== State =====
		// Written on the main thread, read in the passes (NPC 3D can load on other threads), so behind a mutex.

		// Fade (player only, SetCostume with a_fade): the costume is first drawn as an extra layer in a free slot (overlay), nothing hidden,
		// with the fade shader on that layer; then the real swap (in) or nothing (out). want = where the actor is going, costume = the
		// full swap is drawn, overlay = the layer is drawn.
		struct ActorState
		{
			bool          want{ false };
			bool          costume{ false };
			bool          overlay{ false };
			std::uint32_t overlaySlot{ 0 };  // bit + 1 of the layer's slot (0 = none)
			std::uint32_t fadeGeneration{ 0 };  // bumped on every SetCostume change; a stale fade step stops
			std::uint32_t staged{ 0 };     // 3rd person: slots the costume covers (staged + armor slots; 0 = nothing staged)
			std::uint32_t hidden[2]{};     // [3rd, 1st person]: slots we set kHidden on
			std::uint32_t generation[2]{};  // [3rd, 1st person], bumped on every pass; stale queued hides stop
			bool          headHidden{ false };  // we set kHidden on the face / head part nodes
		};

		std::mutex                                g_lock;
		std::unordered_map<RE::FormID, ActorState> g_states;

		// ===== Biped helpers =====

		// the actor's skin armor (NPC record, else race)
		RE::TESObjectARMO* SkinOf(RE::Actor* a_actor)
		{
			if (auto* base = a_actor->GetActorBase(); base && base->skin) {
				return base->skin;
			}
			auto* race = a_actor->GetRace();
			return race ? race->skin : nullptr;
		}

		// slots whose staged addon belongs to a_armor
		std::uint32_t StagedCoverage(RE::BipedAnim* a_biped, RE::TESObjectARMO* a_armor)
		{
			std::uint32_t mask = 0;
			for (std::uint32_t bit = 0; bit < 32; ++bit) {
				auto* addon = a_biped->objects[bit].addon;
				if (!addon) {
					continue;
				}
				for (auto* own : a_armor->armorAddons) {
					if (own == addon) {
						mask |= 1u << bit;
						break;
					}
				}
			}
			return mask;
		}

		// sets kHidden on the masked slots' clones; true while a masked slot has a model but no clone yet
		bool HideNodes(RE::BipedAnim* a_biped, std::uint32_t a_mask)
		{
			bool pending = false;
			for (std::uint32_t bit = 0; bit < 32; ++bit) {
				if (!(a_mask >> bit & 1u)) {
					continue;
				}
				auto& obj = a_biped->objects[bit];
				if (auto* node = obj.partClone.get()) {
					node->flags.set(RE::NiAVObject::Flag::kHidden);
				} else if (obj.part) {
					pending = true;
				}
			}
			return pending;
		}

		// clears kHidden on the masked slots' clones
		void ShowNodes(RE::BipedAnim* a_biped, std::uint32_t a_mask)
		{
			for (std::uint32_t bit = 0; bit < 32; ++bit) {
				if (a_mask >> bit & 1u) {
					if (auto* node = a_biped->objects[bit].partClone.get()) {
						node->flags.reset(RE::NiAVObject::Flag::kHidden);
					}
				}
			}
		}

		struct HeadResult
		{
			int         found{ 0 };    // nodes matched
			int         changed{ 0 };  // nodes whose flag had to change (hide: were visible)
			std::string names;         // the changed nodes' names (for the log)
		};

		// face node + all head parts (hair, brows, eyes, beard, ...) and their extra parts: every geometry in the actor's 3D named
		// exactly like a head part's editor ID (duplicates included). Never a substring match and never a NiNode: a short editor ID
		// (custom race/preset head parts) would otherwise match skeleton bones and hide NPC Root, i.e. the whole body.
		HeadResult SetHeadHidden(RE::Actor* a_actor, bool a_hide)
		{
			HeadResult r;
			auto*      root = a_actor->Get3D(false);
			auto*      base = a_actor->GetActorBase();
			if (!root || !base) {
				return r;
			}
			auto apply = [&](RE::NiAVObject* a_node) {
				if (!a_node) {
					return;
				}
				++r.found;
				if (a_node->flags.all(RE::NiAVObject::Flag::kHidden) == a_hide) {
					return;
				}
				++r.changed;
				if (r.names.size() < 200) {
					r.names += r.names.empty() ? "" : ", ";
					r.names += a_node->name.empty() ? "(unnamed)" : a_node->name.c_str();
				}
				if (a_hide) {
					a_node->flags.set(RE::NiAVObject::Flag::kHidden);
				} else {
					a_node->flags.reset(RE::NiAVObject::Flag::kHidden);
				}
			};
			std::vector<std::string_view> ids;
			for (int type = 0; type < static_cast<int>(RE::BGSHeadPart::HeadPartType::kTotal); ++type) {
				auto* part = base->GetCurrentHeadPartByType(static_cast<RE::BGSHeadPart::HeadPartType>(type));
				if (!part) {
					continue;
				}
				if (!part->formEditorID.empty()) {
					ids.emplace_back(part->formEditorID.c_str());
				}
				for (auto* extra : part->extraParts) {
					if (extra && !extra->formEditorID.empty()) {
						ids.emplace_back(extra->formEditorID.c_str());
					}
				}
			}
			auto* face = a_actor->GetFaceNodeSkinned();
			apply(face);
			RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* a_node) {
				if (a_node != face && !a_node->name.empty()) {
					const std::string_view name = a_node->name.c_str();
					// RaceMenu (SKEE) face overlays: copies of the face mesh under NPC Root, attached again after a load
					if (name.starts_with("Face [Ovl") || name.starts_with("Face [SOvl")) {
						apply(a_node);
						return RE::BSVisit::BSVisitControl::kContinue;
					}
					if (!a_node->AsGeometry()) {
						return RE::BSVisit::BSVisitControl::kContinue;
					}
					for (const auto id : ids) {
						if (name.size() == id.size() && _strnicmp(name.data(), id.data(), id.size()) == 0) {
							apply(a_node);
							break;
						}
					}
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return r;
		}

		// S04 Slotless Armor (Nexus 192608) draws slotless rings/amulets outside the biped slots, each under a node "ARCH_<id>"
		// (e.g. 'SilverRingGarnet_1.nif' under 'ARCH_0000000000000016'). Hidden while transformed like the slotted jewelry; returns
		// how many nodes changed.
		int SetJewelryHidden(RE::Actor* a_actor, bool a_firstPerson, bool a_hide)
		{
			auto* root = a_actor->Get3D(a_firstPerson);
			if (!root) {
				return 0;
			}
			int changed = 0;
			RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* a_node) {
				if (!a_node->name.empty() && std::string_view(a_node->name.c_str()).starts_with("ARCH_")) {
					if (a_node->flags.all(RE::NiAVObject::Flag::kHidden) != a_hide) {
						++changed;
						if (a_hide) {
							a_node->flags.set(RE::NiAVObject::Flag::kHidden);
						} else {
							a_node->flags.reset(RE::NiAVObject::Flag::kHidden);
						}
					}
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return changed;
		}

		// Re-hiding after a pass, in real time (a task queued from a task runs in the same frame, because SKSE drains the queue, so
		// the delays use a sleeping thread). Step 0 runs at once, then every 50 ms for 1 s, then every 250 ms up to 10 s after the pass:
		// RaceMenu re-attaches face overlays and other plugins (S04 smpRenotify) touch the 3D after a load. Anything found visible again
		// is re-hidden (head nodes are logged).
		constexpr int kFastSteps = 20;          // × 50 ms
		constexpr int kWatchSteps = 36;         // × 250 ms

		void QueueHide(RE::ActorHandle a_handle, bool a_firstPerson, std::uint32_t a_mask, std::uint32_t a_generation, int a_step = 0)
		{
			auto task = [=] {
				auto ptr = a_handle.get();
				auto* actor = ptr.get();
				if (!actor) {
					return;
				}
				{
					std::scoped_lock lock(g_lock);
					const auto it = g_states.find(actor->GetFormID());
					if (it == g_states.end() || !it->second.costume || it->second.generation[a_firstPerson ? 1 : 0] != a_generation) {
						return;  // untransformed or rebuilt since
					}
				}
				if (auto* biped = actor->GetBiped1(a_firstPerson).get(); biped && a_mask) {
					HideNodes(biped, a_mask);
				}
				SetJewelryHidden(actor, a_firstPerson, true);
				if (!a_firstPerson) {
					const auto head = SetHeadHidden(actor, true);
					if (a_step > 0 && head.changed > 0) {
						const int ms = a_step <= kFastSteps ? a_step * 50 : kFastSteps * 50 + (a_step - kFastSteps) * 250;
						logger::info("visual: {:08X} head: {} node(s) visible again ~{} ms after the pass, re-hidden: {}", actor->GetFormID(),
							head.changed, ms, head.names);
					}
				}
				// 1st person runs the whole schedule too: S04 attaches its jewelry late
				if (a_step < kFastSteps + kWatchSteps) {
					QueueHide(a_handle, a_firstPerson, a_mask, a_generation, a_step + 1);
				}
			};
			if (a_step == 0) {
				SKSE::GetTaskInterface()->AddTask(std::move(task));
				return;
			}
			const int delay = a_step <= kFastSteps ? 50 : 250;
			std::thread([delay, task = std::move(task)]() mutable {
				std::this_thread::sleep_for(std::chrono::milliseconds(delay));
				SKSE::GetTaskInterface()->AddTask(std::move(task));
			}).detach();
		}

		// after an untransform pass: show the slots again from a task too (clones that arrive late)
		void QueueShow(RE::ActorHandle a_handle, bool a_firstPerson, std::uint32_t a_mask)
		{
			SKSE::GetTaskInterface()->AddTask([=] {
				auto ptr = a_handle.get();
				if (auto* actor = ptr.get()) {
					if (auto* biped = actor->GetBiped1(a_firstPerson).get()) {
						ShowNodes(biped, a_mask);
					}
				}
			});
		}

		// ===== Worn pass =====

		using VisitWorn_t = void (*)(RE::InventoryChanges*, RE::InventoryChanges::IItemChangeVisitor&);
		VisitWorn_t    g_origVisitWorn = nullptr;
		std::uintptr_t g_wornVisitorVtbl = 0;

		// the biped a worn pass fills (visitor+0x18), only for the engine's own visitor
		RE::BipedAnim* PassBiped(RE::InventoryChanges::IItemChangeVisitor& a_visitor)
		{
			const auto base = reinterpret_cast<std::uintptr_t>(&a_visitor);
			if (*reinterpret_cast<std::uintptr_t*>(base) != g_wornVisitorVtbl) {
				return nullptr;  // wrapped by another plugin: can't tell the passes apart
			}
			return *reinterpret_cast<RE::BipedAnim**>(base + 0x18);
		}

		// the real worn armor per slot, read before the pass (Fitting Room's SnapshotRealWorn)
		struct RealWorn
		{
			RE::TESObjectARMO* armor[32]{};
		};

		RealWorn SnapshotRealWorn(RE::InventoryChanges* a_changes)
		{
			RealWorn r;
			if (!a_changes->entryList) {
				return r;
			}
			for (auto* entry : *a_changes->entryList) {
				if (!entry || !entry->object || !entry->object->IsArmor() || !entry->IsWorn()) {
					continue;
				}
				auto* armor = entry->object->As<RE::TESObjectARMO>();
				const auto mask = armor ? armor->GetSlotMask().underlying() : 0u;
				for (std::uint32_t bit = 0; bit < 32; ++bit) {
					if ((mask >> bit & 1u) && !r.armor[bit]) {
						r.armor[bit] = armor;
					}
				}
			}
			return r;
		}

		bool IsShield(RE::TESForm* a_item)
		{
			auto* armor = a_item ? a_item->As<RE::TESObjectARMO>() : nullptr;
			return armor && armor->IsShield();
		}

		// 0 = 3rd person, 1 = 1st person (player only), -1 = a pass we don't know
		int PassView(RE::Actor* a_actor, RE::InventoryChanges::IItemChangeVisitor& a_visitor)
		{
			auto* passBiped = PassBiped(a_visitor);
			if (!passBiped || passBiped == a_actor->GetBiped1(false).get()) {
				return 0;  // a wrapped visitor counts as the 3rd-person pass (Fitting Room does the same)
			}
			if (a_actor->IsPlayerRef() && passBiped == a_actor->GetBiped1(true).get()) {
				return 1;
			}
			return -1;
		}

		// A worn Yamato scabbard shows its devil version: that armor's armature over the worn one's, .item stays the worn one. Returns the
		// worn scabbard's slots the devil version doesn't have (its lace), to be hidden.
		std::uint32_t StageScabbard(RE::BipedAnim* a_biped, const RE::BSTSmartPointer<RE::BipedAnim>& a_holder, RE::TESRace* a_race, bool a_female)
		{
			auto* worn = a_biped->objects[RE::BIPED_OBJECTS::kShield].item;
			auto* devil = Yamato::DevilScabbard(worn);
			if (!devil) {
				return 0;
			}
			ApplyArmorAddon(devil, a_race, a_holder, a_female);
			const auto    staged = StagedCoverage(a_biped, devil);
			std::uint32_t rest = 0;
			for (std::uint32_t bit = 0; bit < 32; ++bit) {
				if (staged >> bit & 1u) {
					a_biped->objects[bit].item = worn;
				} else if (staged && a_biped->objects[bit].item == worn) {
					rest |= 1u << bit;
				}
			}
			logger::info("visual: devil scabbard staged 0x{:08X}, hidden 0x{:08X}", staged, rest);
			return rest;
		}

		// after the engine's pass: stage the costume, report the real armor in its slots, hide the other slots, jewelry and head
		void Dress(RE::Actor* a_actor, bool firstPerson, const RealWorn& a_real, std::uint32_t a_prevHidden, std::uint32_t a_generation)
		{
			const auto& holder = a_actor->GetBiped1(firstPerson);
			auto*       biped = holder.get();
			auto*       race = a_actor->GetRace();
			auto*       base = a_actor->GetActorBase();
			auto*       costume = g_costume;
			if (!biped || !race || !base || !costume) {
				return;
			}
			const int view = firstPerson ? 1 : 0;
			if (a_prevHidden) {
				ShowNodes(biped, a_prevHidden);
			}

			const bool ok = ApplyArmorAddon(costume, race, holder, base->IsFemale());
			const auto staged = StagedCoverage(biped, costume);
			const auto covered = staged ? (staged | g_costumeSlots) : 0u;  // the whole demon: the record's slots are covered too
			std::uint32_t hide = 0;
			if (staged) {
				auto* skin = SkinOf(a_actor);
				for (std::uint32_t bit = 0; bit < 32; ++bit) {
					auto& obj = biped->objects[bit];
					if (staged >> bit & 1u) {
						// honesty: the costume slots report the real armor (or the skin) to engine code that reads .item
						auto* want = a_real.armor[bit] ? a_real.armor[bit] : skin;
						if (want && obj.item != want) {
							obj.item = want;
						}
						continue;
					}
					if (!obj.item && !obj.part) {
						continue;
					}
					if (obj.item == skin && skin && bit != kGenitalBit && !(covered >> bit & 1u)) {
						continue;  // skin parts (beast tails) stay, except under the costume
					}
					if (bit == RE::BIPED_OBJECTS::kShield || IsShield(obj.item)) {
						continue;  // shields stay visible
					}
					hide |= 1u << bit;
				}
				hide |= StageScabbard(biped, holder, race, base->IsFemale());
				if (hide) {
					HideNodes(biped, hide);
				}
				SetJewelryHidden(a_actor, firstPerson, true);
				int headNodes = -1;
				if (!firstPerson) {
					headNodes = SetHeadHidden(a_actor, true).found;
				}
				// again from timed tasks (QueueHide): every 50 ms for 1 s, then every 250 ms up to 10 s
				QueueHide(a_actor->GetHandle(), firstPerson, hide, a_generation);
				if (!firstPerson) {
					logger::info("visual: {:08X} head nodes hidden: {}", a_actor->GetFormID(), headNodes);
				}
			}
			{
				std::scoped_lock lock(g_lock);
				auto& state = g_states[a_actor->GetFormID()];
				state.hidden[view] = hide;
				if (!firstPerson) {
					state.staged = covered;
					state.headHidden = staged != 0;
				}
			}
			logger::info("visual: {:08X} '{}' {} pass: {} staged 0x{:08X} (ApplyArmorAddon {}), covered 0x{:08X}, hidden 0x{:08X}",
				a_actor->GetFormID(), a_actor->GetName(), firstPerson ? "1st" : "3rd", costume->GetName(), staged, ok, covered, hide);
			if (!staged) {
				logger::warn("visual: the costume has no armature for race {:08X} '{}'; actor left as it is", race->GetFormID(), race->GetName());
			}
		}

		// 3rd-person pass of an actor in a fade: the costume as an extra layer in a free mod slot (44–60, not 52), nothing hidden. ID 17792
		// stages the addon into the slots it and the armor declare, so both masks point at that slot for the call only.
		void StageOverlay(RE::Actor* a_actor)
		{
			const auto& holder = a_actor->GetBiped1(false);
			auto*       biped = holder.get();
			auto*       race = a_actor->GetRace();
			auto*       base = a_actor->GetActorBase();
			if (!biped || !race || !base || !g_costume) {
				return;
			}
			int bit = -1;
			for (int b = 30; b >= 14; --b) {
				const auto& obj = biped->objects[b];
				if (b != static_cast<int>(kGenitalBit) && !obj.item && !obj.part && !obj.addon) {
					bit = b;
					break;
				}
			}
			std::uint32_t staged = 0;
			bool          ok = false;
			if (bit >= 0) {
				using Slots = REX::EnumSet<RE::BGSBipedObjectForm::BipedObjectSlot, std::uint32_t>;
				const Slots slot{ static_cast<RE::BGSBipedObjectForm::BipedObjectSlot>(1u << bit) };
				const Slots armorSlots = g_costume->bipedModelData.bipedObjectSlots;
				std::vector<std::pair<RE::TESObjectARMA*, Slots>> addonSlots;
				for (auto* addon : g_costume->armorAddons) {
					if (addon) {
						addonSlots.emplace_back(addon, addon->bipedModelData.bipedObjectSlots);
						addon->bipedModelData.bipedObjectSlots = slot;
					}
				}
				g_costume->bipedModelData.bipedObjectSlots = slot;
				ok = ApplyArmorAddon(g_costume, race, holder, base->IsFemale());
				g_costume->bipedModelData.bipedObjectSlots = armorSlots;
				for (auto& [addon, slots] : addonSlots) {
					addon->bipedModelData.bipedObjectSlots = slots;
				}
				staged = StagedCoverage(biped, g_costume);
			}
			{
				std::scoped_lock lock(g_lock);
				if (const auto it = g_states.find(a_actor->GetFormID()); it != g_states.end()) {
					it->second.overlaySlot = (staged >> bit & 1u) ? static_cast<std::uint32_t>(bit) + 1 : 0;
				}
			}
			logger::info("visual: {:08X} fade layer in slot {} (ApplyArmorAddon {}, staged 0x{:08X})", a_actor->GetFormID(),
				bit >= 0 ? bit + 30 : -1, ok, staged);
		}

		// logs a pass of a known actor that took longer than 3 ms (to find hitches)
		struct PassTimer
		{
			std::chrono::steady_clock::time_point start{ std::chrono::steady_clock::now() };
			RE::Actor*                            actor{ nullptr };
			int                                   view{ -1 };
			const char*                           what{ "" };
			~PassTimer()
			{
				const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
				if (actor && ms > 3.0) {
					logger::info("visual: {:08X} {} pass ({}) took {:.1f} ms", actor->GetFormID(), view == 1 ? "1st" : "3rd", what, ms);
				}
			}
		};

		// hook at 24725+0x1EF: the engine's pass, then the costume (transformed) or the undo of our hiding (just untransformed)
		void WornPass(RE::InventoryChanges* a_changes, RE::InventoryChanges::IItemChangeVisitor& a_visitor) noexcept
		{
			PassTimer timer;
			bool      passRan = false;
			try {
				auto* owner = a_changes ? a_changes->owner : nullptr;
				auto* actor = owner ? owner->As<RE::Actor>() : nullptr;
				bool          costume = false;
				bool          overlay = false;
				std::uint32_t prevHidden = 0;
				std::uint32_t generation = 0;
				bool          known = false;
				bool          headHidden = false;
				const int     view = actor ? PassView(actor, a_visitor) : -1;
				if (view >= 0) {
					std::scoped_lock lock(g_lock);
					if (const auto it = g_states.find(actor->GetFormID()); it != g_states.end()) {
						known = true;
						costume = it->second.costume;
						overlay = it->second.overlay;
						if (!overlay) {
							it->second.overlaySlot = 0;
						}
						prevHidden = it->second.hidden[view];
						generation = ++it->second.generation[view];
						headHidden = it->second.headHidden;
					}
				}
				if (!known) {
					g_origVisitWorn(a_changes, a_visitor);
					return;
				}
				timer.actor = actor;
				timer.view = view;
				timer.what = costume ? "costume" : overlay ? "fade layer" : "untransform";
				const auto real = costume ? SnapshotRealWorn(a_changes) : RealWorn{};
				g_origVisitWorn(a_changes, a_visitor);
				passRan = true;

				if (costume) {
					Dress(actor, view == 1, real, prevHidden, generation);
					return;
				}
				// untransformed or in a fade: bring back what we hid in this view (reused clones keep the flag), then forget the actor
				if (prevHidden) {
					if (auto* biped = actor->GetBiped1(view == 1).get()) {
						ShowNodes(biped, prevHidden);
					}
					QueueShow(actor->GetHandle(), view == 1, prevHidden);
				}
				if (view == 0 && headHidden) {
					SetHeadHidden(actor, false);  // 24724 runs next and hides the hair again if a real helmet asks for it
				}
				SetJewelryHidden(actor, view == 1, false);
				if (overlay && view == 0) {
					StageOverlay(actor);
				}
				std::scoped_lock lock(g_lock);
				if (const auto it = g_states.find(actor->GetFormID()); it != g_states.end() && !it->second.costume) {
					it->second.hidden[view] = 0;
					if (view == 0) {
						it->second.staged = 0;
						it->second.headHidden = false;
					}
					if (!it->second.hidden[0] && !it->second.hidden[1] && !it->second.headHidden && !it->second.want && !it->second.overlay) {
						g_states.erase(it);
					}
				}
			} catch (...) {
				if (!passRan) {
					try {
						g_origVisitWorn(a_changes, a_visitor);
					} catch (...) {
					}
				}
			}
		}

		// ===== Worn mask =====

		using GetWornMask_t = std::uint32_t (*)(RE::InventoryChanges*);
		GetWornMask_t g_origGetWornMask = nullptr;

		// hook at 24724+0x80: a transformed actor's worn mask also has the slots the costume staged (hides FaceGen head / hair)
		std::uint32_t WornMask(RE::InventoryChanges* a_changes) noexcept
		{
			const auto real = g_origGetWornMask(a_changes);
			try {
				auto* owner = a_changes ? a_changes->owner : nullptr;
				if (!owner || !owner->IsActor()) {
					return real;
				}
				std::scoped_lock lock(g_lock);
				const auto it = g_states.find(owner->GetFormID());
				if (it != g_states.end() && it->second.costume) {
					const auto mask = real | it->second.staged;  // staged 0 (no pass yet / unsupported race): vanilla answer
					static RE::FormID    lastActor = 0;
					static std::uint32_t lastMask = 0;
					if (lastActor != owner->GetFormID() || lastMask != mask) {
						lastActor = owner->GetFormID();
						lastMask = mask;
						logger::info("visual: {:08X} worn mask {:08X} -> {:08X}", lastActor, real, mask);
					}
					return mask;
				}
			} catch (...) {
			}
			return real;
		}

		// ===== Install checks =====
		// (SE, AE) ID pairs from Fitting Room's VersionCheck.cpp. The byte offsets are hints measured on SE 1.5.97 and AE 1.6.1170/1.7.104;
		// if the hint isn't the expected call, the parent function is scanned for it (other AE builds may move it).

		constexpr REL::RelocationID kWornPassParent{ 24231, 24725 };   // equipment 3D rebuild (AE: the SE wrapper is inlined)
		constexpr REL::RelocationID kWornPassVisit{ 15856, 16096 };    // InventoryChanges::ExecuteVisitorOnWorn
		constexpr REL::RelocationID kWornVisitorVtbl{ 241890, 195851 };
		constexpr REL::RelocationID kWornMaskParent{ 24220, 24724 };   // head part update
		constexpr REL::RelocationID kGetWornMask{ 15806, 16044 };      // InventoryChanges::GetWornMask

		// destination of the E8 call at a_site
		std::uintptr_t CallTarget(std::uintptr_t a_site)
		{
			return a_site + 5 + *reinterpret_cast<const std::int32_t*>(a_site + 1);
		}

		bool InExe(std::uintptr_t a_addr)
		{
			const auto base = REL::Module::get().base();
			return a_addr >= base && a_addr < base + 0x4000000u;
		}

		// a rip-relative lea (48/4C 8D modrm with mod 00, rm 101) in the 0x80 bytes before the call that loads a_target
		bool LeaBefore(std::uintptr_t a_site, std::uintptr_t a_target)
		{
			for (std::uintptr_t p = a_site - 0x80; p + 7 <= a_site; ++p) {
				const auto* b = reinterpret_cast<const std::uint8_t*>(p);
				if ((b[0] == 0x48 || b[0] == 0x4C) && b[1] == 0x8D && (b[2] & 0xC7) == 0x05) {
					if (p + 7 + *reinterpret_cast<const std::int32_t*>(p + 3) == a_target) {
						return true;
					}
				}
			}
			return false;
		}

		// The call to a_callee inside a_parent (with a lea of a_anchor before it, if given). The hint first, where another plugin's
		// hook is chained; else the only matching call in the parent's first 0x600 bytes. 0 = not found: the override stays off.
		std::uintptr_t LocateCall(const char* a_name, REL::RelocationID a_parent, std::ptrdiff_t a_hint, REL::RelocationID a_callee,
			std::uintptr_t a_anchor)
		{
			const auto parent = a_parent.address();
			const auto callee = a_callee.address();
			const auto hint = parent + a_hint;
			const auto anchored = [&](std::uintptr_t a_site) { return !a_anchor || LeaBefore(a_site, a_anchor); };

			if (*reinterpret_cast<const std::uint8_t*>(hint) == 0xE8 && anchored(hint)) {
				const auto target = CallTarget(hint);
				if (target == callee) {
					return hint;
				}
				if (!InExe(target)) {
					logger::warn("visual: {}: already hooked by another plugin (target {:X}); chaining", a_name, target);
					return hint;
				}
			}
			std::uintptr_t found = 0;
			int            hits = 0;
			for (std::uintptr_t p = parent; p < parent + 0x600; ++p) {
				if (*reinterpret_cast<const std::uint8_t*>(p) == 0xE8 && CallTarget(p) == callee && anchored(p)) {
					found = p;
					++hits;
				}
			}
			if (hits != 1) {
				logger::error("visual: {}: no call at +0x{:X} and {} matching call(s) in the function; visual override disabled", a_name,
					a_hint, hits);
				return 0;
			}
			logger::info("visual: {}: call found at +0x{:X} (hint +0x{:X})", a_name, found - parent, a_hint);
			return found;
		}

		// another plugin that replaces the head part update wouldn't ask our worn mask
		void ReportHeadFunction()
		{
			const auto  entry = kWornMaskParent.address();
			const auto* b = reinterpret_cast<const std::uint8_t*>(entry);
			if (b[0] == 0xE9 || (b[0] == 0xFF && b[1] == 0x25)) {
				logger::warn("visual: head part update starts with a jump ({:02X} {:02X}): another plugin replaced it", b[0], b[1]);
			} else {
				logger::info("visual: head part update entry unpatched ({:02X} {:02X} {:02X} {:02X})", b[0], b[1], b[2], b[3]);
			}
		}
	}

	// ===== Public =====

	bool Install()
	{
		g_wornVisitorVtbl = kWornVisitorVtbl.address();
		const auto passSite = LocateCall("worn pass", kWornPassParent, REL::Relocate<std::ptrdiff_t>(0x81, 0x1EF), kWornPassVisit,
			g_wornVisitorVtbl);
		const auto maskSite = LocateCall("worn mask", kWornMaskParent, REL::Relocate<std::ptrdiff_t>(0x7C, 0x80), kGetWornMask, 0);
		if (!passSite || !maskSite) {
			return false;
		}
		auto& trampoline = SKSE::GetTrampoline();
		g_origVisitWorn = reinterpret_cast<VisitWorn_t>(trampoline.write_call<5>(passSite, WornPass));
		g_origGetWornMask = reinterpret_cast<GetWornMask_t>(trampoline.write_call<5>(maskSite, WornMask));
		logger::info("visual: hooks installed (worn pass {}+0x{:X}, worn mask {}+0x{:X})", kWornPassParent.id(),
			passSite - kWornPassParent.address(), kWornMaskParent.id(), maskSite - kWornMaskParent.address());
		return true;
	}

	bool Preload(const char* a_model, const char* a_what)
	{
		static std::vector<std::pair<std::string, RE::NiPointer<RE::NiNode>>> kept;
		if (!a_model || !*a_model) {
			return false;
		}
		std::string path = a_model;
		if (std::ranges::any_of(kept, [&](const auto& a_entry) { return _stricmp(a_entry.first.c_str(), path.c_str()) == 0; })) {
			return true;
		}
		RE::NiPointer<RE::NiNode>                  model;
		const RE::BSModelDB::DBTraits::ArgsType args{};
		const auto                                 start = std::chrono::steady_clock::now();
		const auto                                 result = RE::BSModelDB::Demand(path.c_str(), model, args);
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		if (result != RE::BSResource::ErrorCode::kNone || !model) {
			logger::warn("visual: preload of {} '{}' failed (code {})", a_what, path, static_cast<int>(result));
			return false;
		}
		logger::info("visual: preloaded {} '{}' ({} ms)", a_what, path, ms);
		kept.emplace_back(std::move(path), std::move(model));
		return true;
	}

	void PreloadCostume()
	{
		if (!g_costume) {
			return;
		}
		for (auto* addon : g_costume->armorAddons) {
			if (!addon) {
				continue;
			}
			for (auto& model : addon->bipedModels) {
				Preload(model.GetModel(), "costume model");
			}
		}
	}

	void OnDataLoaded()
	{
		ReportHeadFunction();
		g_costume = RE::TESDataHandler::GetSingleton()->LookupForm<RE::TESObjectARMO>(kCostumeID, kPlugin);
		if (!g_costume) {
			logger::error("visual: costume armor {:03X} not found in {}", kCostumeID, kPlugin);
			return;
		}
		g_costumeSlots = g_costume->GetSlotMask().underlying();
		logger::info("visual: costume '{}' slots 0x{:08X}", g_costume->GetName(), g_costumeSlots);
		auto* dh = RE::TESDataHandler::GetSingleton();
		g_fadeShader[0] = dh->LookupForm<RE::TESEffectShader>(kFadeOutID, kPlugin);
		g_fadeShader[1] = dh->LookupForm<RE::TESEffectShader>(kFadeInID, kPlugin);
		if (!g_fadeShader[0] || !g_fadeShader[1]) {
			logger::warn("visual: fade shaders {:03X}/{:03X} not found in {}; the costume swaps without a fade", kFadeInID, kFadeOutID, kPlugin);
		}
	}

	namespace
	{
		// main thread: make the engine rebuild the actor's equipment 3D (runs the worn pass); false when the actor isn't loaded
		bool Rebuild(RE::Actor* a_actor)
		{
			auto* process = a_actor->GetActorRuntimeData().currentProcess;
			if (!process || !process->middleHigh || !a_actor->Get3D(false)) {
				return false;  // not loaded: the next load runs the pass
			}
			SetEquipFlag(process);
			UpdateEquipment(process, a_actor);
			return true;
		}

		// how long the shader takes until the costume is fully formed / gone: its holes end time (+ a frame or two)
		float FadeSeconds(const RE::TESEffectShader* a_shader) { return std::clamp(a_shader->data.holesEndTime + 0.05f, 0.1f, 3.0f); }

		void Later(int a_ms, std::function<void()> a_task)
		{
			std::thread([a_ms, task = std::move(a_task)]() mutable {
				std::this_thread::sleep_for(std::chrono::milliseconds(a_ms));
				SKSE::GetTaskInterface()->AddTask(std::move(task));
			}).detach();
		}

		// the fade's end: layer off, the actor's target state drawn (in: the real swap; out: nothing)
		void EndFade(RE::ActorHandle a_handle, std::uint32_t a_generation, const char* a_why)
		{
			auto  ptr = a_handle.get();
			auto* actor = ptr.get();
			if (!actor) {
				return;
			}
			bool want = false;
			{
				std::scoped_lock lock(g_lock);
				const auto it = g_states.find(actor->GetFormID());
				if (it == g_states.end() || it->second.fadeGeneration != a_generation || !it->second.overlay) {
					return;  // changed since
				}
				want = it->second.want;
				it->second.overlay = false;
				it->second.costume = want;
			}
			logger::info("visual: {:08X} fade {} done ({}): costume {}", actor->GetFormID(), want ? "in" : "out", a_why, want ? "on" : "off");
			Rebuild(actor);
			if (want) {
				Yamato::Refresh(actor);  // off: done when the dissolve started
			}
		}

		// the layer sits in a mod slot, so the engine leaves the shapes with a body partition (SBP 32: body, head, arms, claws) hidden;
		// only the partition-less wings and tail would show. Turns every partition on. Returns the count turned on.
		int ShowPartitions(RE::NiAVObject* a_node)
		{
			int shown = 0;
			RE::BSVisit::TraverseScenegraphGeometries(a_node, [&](RE::BSGeometry* a_geometry) {
				auto* skin = a_geometry->GetGeometryRuntimeData().skinInstance.get();
				auto* dismember = skin ? netimmerse_cast<RE::BSDismemberSkinInstance*>(skin) : nullptr;
				if (dismember) {
					auto& data = dismember->GetRuntimeData();
					for (std::int32_t i = 0; i < data.numPartitions; ++i) {
						if (!data.partitions[i].visible) {
							dismember->UpdateDismemberPartion(data.partitions[i].slot, true);
							++shown;
						}
					}
				}
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return shown;
		}

		// the layer's node, or null while it isn't (or no longer) staged
		RE::NiAVObject* LayerNode(RE::Actor* a_actor, std::uint32_t a_slot)
		{
			auto* biped = a_actor->GetBiped1(false).get();
			return biped && a_slot ? biped->objects[a_slot - 1].partClone.get() : nullptr;
		}

		// the actor's own look under the layer: every body-slot part (30-61) but the layer and the shield, plus the face; weapons stay
		std::vector<RE::NiAVObject*> HumanNodes(RE::Actor* a_actor, std::uint32_t a_slot)
		{
			std::vector<RE::NiAVObject*> nodes;
			auto*                        biped = a_actor->GetBiped1(false).get();
			if (biped) {
				for (std::uint32_t i = 0; i <= RE::BIPED_OBJECT::kFX01; ++i) {
					auto* node = biped->objects[i].partClone.get();
					if (node && i + 1 != a_slot && i != RE::BIPED_OBJECT::kShield && std::ranges::find(nodes, node) == nodes.end()) {
						nodes.push_back(node);
					}
				}
			}
			auto* root = a_actor->Get3D(false);
			auto* face = root ? root->GetObjectByName(RE::BSFixedString("BSFaceGenNiNodeSkinned")) : nullptr;
			if (face && std::ranges::find(nodes, face) == nodes.end()) {
				nodes.push_back(face);
			}
			return nodes;
		}

		// waits (up to ~1 s) for the layer's 3D, then puts the fade shader on it and ends the fade when the shader is through
		void StartFade(RE::ActorHandle a_handle, std::uint32_t a_generation, int a_try = 0)
		{
			auto  ptr = a_handle.get();
			auto* actor = ptr.get();
			if (!actor) {
				return;
			}
			bool          want = false;
			std::uint32_t slot = 0;
			{
				std::scoped_lock lock(g_lock);
				const auto it = g_states.find(actor->GetFormID());
				if (it == g_states.end() || it->second.fadeGeneration != a_generation || !it->second.overlay) {
					return;
				}
				want = it->second.want;
				slot = it->second.overlaySlot;
			}
			auto* node = LayerNode(actor, slot);
			if (!node) {
				if (a_try < 60) {
					Later(16, [=] { StartFade(a_handle, a_generation, a_try + 1); });
				} else {
					EndFade(a_handle, a_generation, slot ? "layer 3D never came" : "no free slot for the layer");
				}
				return;
			}
			const int   shown = ShowPartitions(node);
			auto*       shader = g_fadeShader[want ? 1 : 0];
			const float seconds = FadeSeconds(shader);
			// the duration outlasts the fade: the layer is removed by the rebuild at its end, so the shader never lets it pop back
			actor->ApplyEffectShader(shader, seconds + 1.0f, nullptr, false, false, node, false);  // return value unusable on 1.7.104
			// crossfade: while the armor forms, the actor's own look dissolves, so it can't poke through the slimmer armor
			std::size_t human = 0;
			if (want) {
				for (auto* part : HumanNodes(actor, slot)) {
					actor->ApplyEffectShader(g_fadeShader[0], seconds + 1.0f, nullptr, false, false, part, false);
					++human;
				}
			}
			logger::info("visual: {:08X} fade {} started on slot {} after {} ms ({:.2f} s, {} partitions shown, {} own parts dissolving)",
				actor->GetFormID(), want ? "in" : "out", slot + 29, a_try * 16, seconds, shown, human);
			// once more a few frames later, in case the engine's own partition update runs after the attach
			Later(100, [=] {
				auto  p = a_handle.get();
				auto* n = p ? LayerNode(p.get(), slot) : nullptr;
				if (n == node) {
					if (const int late = ShowPartitions(n)) {
						logger::info("visual: {:08X} fade layer: {} partitions shown late", p->GetFormID(), late);
					}
				}
			});
			Later(static_cast<int>(seconds * 1000.0f), [=] { EndFade(a_handle, a_generation, "shader through"); });
		}
	}

	void SetCostume(RE::Actor* a_actor, bool a_costume, bool a_fade)
	{
		if (!a_actor) {
			return;
		}
		const bool fade = a_fade && g_fadeShader[0] && g_fadeShader[1] && a_actor->Get3D(false);
		std::uint32_t generation = 0;
		{
			std::scoped_lock lock(g_lock);
			const auto it = g_states.find(a_actor->GetFormID());
			if ((it != g_states.end() ? it->second.want : false) == a_costume) {
				return;
			}
			auto& state = it != g_states.end() ? it->second : g_states[a_actor->GetFormID()];
			state.want = a_costume;
			generation = ++state.fadeGeneration;
			// costume / overlay kept as they are drawn until the next pass has shown the hidden slots again
			state.costume = fade ? false : a_costume;
			state.overlay = fade;
		}
		logger::info("visual: {:08X} '{}' costume {}{}", a_actor->GetFormID(), a_actor->GetName(), a_costume ? "on" : "off",
			fade ? " (fade layer first)" : "");
		if (Rebuild(a_actor) && fade) {
			StartFade(a_actor->GetHandle(), generation);
		}
		if (!a_costume || !fade) {  // a forming costume: at its end
			Yamato::Refresh(a_actor);
		}
	}

	static float FadeWhole(RE::Actor* a_actor, bool a_in, float a_holdSeconds)
	{
		auto* biped = a_actor ? a_actor->GetBiped1(false).get() : nullptr;
		auto* shader = g_fadeShader[a_in ? 1 : 0];
		if (!biped || !shader) {
			return 0.0f;
		}
		std::vector<RE::NiAVObject*> nodes;
		for (auto& object : biped->objects) {
			if (auto* node = object.partClone.get(); node && std::ranges::find(nodes, node) == nodes.end()) {
				nodes.push_back(node);
			}
		}
		auto* root = a_actor->Get3D(false);
		if (auto* face = root ? root->GetObjectByName(RE::BSFixedString("BSFaceGenNiNodeSkinned")) : nullptr;
			face && std::ranges::find(nodes, face) == nodes.end()) {
			nodes.push_back(face);
		}
		const float seconds = FadeSeconds(shader);
		for (auto* node : nodes) {
			a_actor->ApplyEffectShader(shader, seconds + a_holdSeconds, nullptr, false, false, node, false);
		}
		logger::info("visual: {:08X} {} ({} parts, {:.2f} s)", a_actor->GetFormID(), a_in ? "materializes" : "dissolves", nodes.size(), seconds);
		return seconds;
	}

	float Materialize(RE::Actor* a_actor) { return FadeWhole(a_actor, true, 0.0f); }

	int FinishFades(RE::Actor* a_actor)
	{
		int n = 0;
		RE::ProcessLists::GetSingleton()->ForEachShaderEffect([&](RE::ShaderReferenceEffect* a_effect) {
			if (a_effect && !a_effect->finished && a_effect->target.get().get() == a_actor &&
				(a_effect->effectData == g_fadeShader[0] || a_effect->effectData == g_fadeShader[1])) {
				a_effect->finished = true;
				++n;
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		return n;
	}

	int HideBody(RE::Actor* a_actor)
	{
		auto* root = a_actor ? a_actor->Get3D(false) : nullptr;
		if (!root) {
			return 0;
		}
		std::vector<RE::NiAVObject*> nodes;
		auto add = [&](RE::NiAVObject* a_node) {
			if (a_node && std::ranges::find(nodes, a_node) == nodes.end()) {
				nodes.push_back(a_node);
			}
		};
		if (auto* biped = a_actor->GetBiped1(false).get()) {
			for (auto& object : biped->objects) {
				add(object.partClone.get());
			}
		}
		// drawn weapon, sheathed weapons and their scabbards hang under these skeleton nodes
		for (const char* name : { "BSFaceGenNiNodeSkinned", "WEAPON", "SHIELD", "WeaponSword", "WeaponDagger", "WeaponAxe", "WeaponMace",
				 "WeaponBack", "WeaponBow", "WeaponStaff", "WeaponStaffLeft", "QUIVER", "WeaponSwordLeft", "WeaponDaggerLeft", "WeaponAxeLeft",
				 "WeaponMaceLeft", "AnimObjectR", "AnimObjectL" }) {
			add(root->GetObjectByName(RE::BSFixedString(name)));
		}
		for (auto* node : nodes) {
			node->GetFlags().set(RE::NiAVObject::Flag::kHidden);
		}
		return static_cast<int>(nodes.size());
	}

	bool IsDressed(RE::FormID a_actor)
	{
		std::scoped_lock lock(g_lock);
		const auto it = g_states.find(a_actor);
		return it != g_states.end() && it->second.costume;
	}

	void Reset()
	{
		std::scoped_lock lock(g_lock);
		g_states.clear();
	}
}
