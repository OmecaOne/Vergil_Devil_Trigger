// Chaos Yamato support: automatic scabbard, devil sword models during the Sin Devil Trigger. Design notes: yamato.h.

#include "yamato.h"

#include "util.h"
#include "visual.h"

#include <algorithm>
#include <atomic>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
	using namespace Util;

	constexpr std::string_view kYamatoPlugin = "ChaosYamato.esp";

	// ===== Forms =====

	enum class Kind
	{
		kNone,
		kNormal,  // meshes\Chaos
		kDevil    // meshes\Chaos2
	};

	template <class T>
	struct Piece
	{
		T*   form;
		Kind kind;
	};

	// filled at data load, read-only afterwards (the weapon hook reads them on any thread)
	std::vector<Piece<RE::TESObjectWEAP>> g_swords;
	std::vector<Piece<RE::TESObjectARMO>> g_scabbards;

	std::atomic_bool g_autoScabbard{ true };
	std::atomic_bool g_devilWanted{ true };
	std::atomic_bool g_devilLoaded{ false };  // the Chaos2 models exist

	bool StartsWith(std::string_view a_text, std::string_view a_prefix)
	{
		return a_text.size() >= a_prefix.size() && _strnicmp(a_text.data(), a_prefix.data(), a_prefix.size()) == 0;
	}

	Kind KindOfModel(const char* a_model)
	{
		std::string_view path = a_model ? a_model : "";
		if (StartsWith(path, "meshes\\")) {
			path.remove_prefix(7);
		}
		return StartsWith(path, "Chaos2\\") ? Kind::kDevil : StartsWith(path, "Chaos\\") ? Kind::kNormal : Kind::kNone;
	}

	template <class T>
	Kind KindOf(const std::vector<Piece<T>>& a_pieces, const RE::TESForm* a_form)
	{
		const auto it = std::ranges::find_if(a_pieces, [a_form](const auto& a_piece) { return a_piece.form == a_form; });
		return a_form && it != a_pieces.end() ? it->kind : Kind::kNone;
	}

	// the first piece of a kind (the ESP lists the scabbard with lace before the one without)
	template <class T>
	T* First(const std::vector<Piece<T>>& a_pieces, Kind a_kind)
	{
		const auto it = std::ranges::find_if(a_pieces, [a_kind](const auto& a_piece) { return a_piece.kind == a_kind; });
		return it != a_pieces.end() ? it->form : nullptr;
	}

	bool DevilOn() { return g_devilWanted && g_devilLoaded; }

	// ===== Scabbard =====

	constexpr int kCheckMs = 150;   // after the last equip event
	constexpr int kAgainMs = 1500;  // once more: a second scabbard added meanwhile by scripts of the Yamato mod

	RE::FormID    g_added = 0;  // the scabbard this plugin gave the player (co-save)
	std::uint32_t g_checkGen = 0;
	bool          g_equipWanted = false;

	// taken away with the sword: the one we added, and Vael's (no equip slot: made to come and go with the sword). Others are the player's own
	bool Ours(const RE::TESObjectARMO* a_scabbard) { return a_scabbard->GetFormID() == g_added || !a_scabbard->GetEquipSlot(); }

	void TakeAway(RE::PlayerCharacter* a_player, RE::TESObjectARMO* a_scabbard, bool a_worn, int a_count)
	{
		const bool ours = Ours(a_scabbard);
		if (a_worn) {
			RE::ActorEquipManager::GetSingleton()->UnequipObject(a_player, a_scabbard, nullptr, 1, nullptr, false, false, false);
		}
		if (ours) {
			CallMethod(a_player, "ObjectReference", "RemoveItem", {}, static_cast<RE::TESForm*>(a_scabbard), static_cast<std::int32_t>(a_count), true,
				static_cast<RE::TESObjectREFR*>(nullptr));
		}
		logger::info("yamato: scabbard {:08X} '{}' {} (x{})", a_scabbard->GetFormID(), a_scabbard->GetName(), ours ? "removed" : "unequipped", a_count);
	}

	// makes the scabbard fit the sword in the right hand. a_equip: the sword was just equipped (a scabbard the player swapped for a shield
	// later isn't forced back)
	void CheckScabbard(bool a_equip)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !g_autoScabbard) {
			return;
		}
		const auto         held = KindOf(g_swords, player->GetEquippedObject(false));
		RE::TESObjectARMO* fits = nullptr;
		bool               fitsWorn = false;
		const auto         inventory = player->GetInventory([](RE::TESBoundObject& a_object) { return KindOf(g_scabbards, &a_object) != Kind::kNone; });
		for (const auto& [object, data] : inventory) {
			auto* scabbard = object->As<RE::TESObjectARMO>();
			if (!scabbard || data.first <= 0) {
				continue;
			}
			const bool worn = data.second && data.second->IsWorn();
			const bool match = held != Kind::kNone && KindOf(g_scabbards, scabbard) == held;
			if (match && (worn || (a_equip && !fits))) {
				fits = scabbard;
				fitsWorn = worn;
				if (data.first > 1 && !scabbard->GetEquipSlot()) {
					TakeAway(player, scabbard, false, data.first - 1);
				}
			} else if (worn || Ours(scabbard)) {
				TakeAway(player, scabbard, worn, scabbard->GetEquipSlot() ? 1 : data.first);  // the player may own another of the original's
				if (scabbard->GetFormID() == g_added) {
					g_added = 0;
				}
			}
		}
		if (held == Kind::kNone || fitsWorn || !a_equip) {
			return;
		}
		const bool add = !fits;
		if (add) {
			fits = First(g_scabbards, held);
			if (!fits) {
				return;
			}
			player->AddObjectToContainer(fits, nullptr, 1, nullptr);
			g_added = fits->GetFormID();
		}
		RE::ActorEquipManager::GetSingleton()->EquipObject(player, fits, nullptr, 1, nullptr, false, false, false);
		logger::info("yamato: scabbard {:08X} '{}' equipped{}", fits->GetFormID(), fits->GetName(), add ? " (added)" : "");
	}

	class EquipSink final : public RE::BSTEventSink<RE::TESEquipEvent>
	{
	public:
		static EquipSink* Get()
		{
			static EquipSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* a_event, RE::BSTEventSource<RE::TESEquipEvent>*) override
		{
			if (!a_event || !a_event->actor || !a_event->actor->IsPlayerRef()) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const auto* form = RE::TESForm::LookupByID(a_event->baseObject);
			const bool  sword = KindOf(g_swords, form) != Kind::kNone;
			if (sword || KindOf(g_scabbards, form) != Kind::kNone) {
				const bool equipped = sword && a_event->equipped;
				SKSE::GetTaskInterface()->AddTask([equipped]() {
					g_equipWanted |= equipped;
					const auto gen = ++g_checkGen;
					Later(kCheckMs, [gen]() {
						if (gen == g_checkGen) {
							CheckScabbard(std::exchange(g_equipWanted, false));
							Later(kAgainMs, []() { CheckScabbard(false); });
						}
					});
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// ===== Devil sword: the model =====
	// BipedAnim's weapon attach (SE 15506 / AE 15683) hands objects[slot].part to the part loader (SE 15526 / AE 15703), once for the
	// player and once for everyone else. Only that argument is swapped: .item and .part keep the real sword.

	using LoadPart_t = RE::NiAVObject* (*)(RE::TESModel*, std::int32_t, RE::TESObjectREFR*, RE::BSTSmartPointer<RE::BipedAnim>*, RE::NiAVObject*);

	constexpr REL::RelocationID kAttachWeaponPart{ 15506, 15683 };
	constexpr REL::RelocationID kLoadPart{ 15526, 15703 };

	LoadPart_t g_origLoad[2]{};  // [player, others]

	// the devil sword's model in the same role: the 1st-person one (WNAM, which the engine uses for the player) or the base one
	RE::TESModel* DevilModel(const RE::TESObjectWEAP* a_sword, RE::TESModel* a_part)
	{
		auto* devil = First(g_swords, Kind::kDevil);
		if (!devil) {
			return a_part;
		}
		const auto* firstPerson = a_sword->firstPersonModelObject;
		if (firstPerson && a_part == static_cast<const RE::TESModel*>(firstPerson) && devil->firstPersonModelObject) {
			return static_cast<RE::TESModel*>(devil->firstPersonModelObject);
		}
		return static_cast<RE::TESModel*>(devil);
	}

	template <int Site>
	RE::NiAVObject* LoadPart(RE::TESModel* a_part, std::int32_t a_slot, RE::TESObjectREFR* a_ref, RE::BSTSmartPointer<RE::BipedAnim>* a_biped,
		RE::NiAVObject* a_root) noexcept
	{
		auto* model = a_part;
		try {
			if (DevilOn() && a_ref && a_biped && a_biped->get() && a_slot >= 0 && a_slot < RE::BIPED_OBJECTS::kTotal) {
				auto* item = (*a_biped)->objects[a_slot].item;
				if (KindOf(g_swords, item) == Kind::kNormal && Visual::IsDressed(a_ref->GetFormID())) {
					model = DevilModel(static_cast<RE::TESObjectWEAP*>(item), a_part);
				}
			}
		} catch (...) {
			model = a_part;
		}
		return g_origLoad[Site](model, a_slot, a_ref, a_biped, a_root);
	}

	std::uintptr_t CallTarget(std::uintptr_t a_site) { return a_site + 5 + *reinterpret_cast<const std::int32_t*>(a_site + 1); }

	// the loader's two calls in the attach function, in order (player, others). The known offsets first (there another plugin's hook is
	// chained), else a scan for exactly two calls.
	bool LocateLoads(std::uintptr_t (&a_sites)[2])
	{
		const auto           parent = kAttachWeaponPart.address();
		const auto           loader = kLoadPart.address();
		const auto           base = REL::Module::get().base();
		const std::ptrdiff_t hints[2] = { REL::Relocate<std::ptrdiff_t>(0x17F, 0x2B1), REL::Relocate<std::ptrdiff_t>(0x1D0, 0x2FA) };
		bool                 ok = true;
		for (int i = 0; i < 2; ++i) {
			a_sites[i] = parent + hints[i];
			const bool call = *reinterpret_cast<const std::uint8_t*>(a_sites[i]) == 0xE8;
			const auto target = call ? CallTarget(a_sites[i]) : 0;
			const bool hooked = call && (target < base || target >= base + 0x4000000u);
			ok = ok && call && (target == loader || hooked);
			if (hooked) {
				logger::warn("yamato: weapon part call {} already hooked by another plugin; chaining", i);
			}
		}
		if (ok) {
			return true;
		}
		int hits = 0;
		for (auto p = parent; p < parent + 0x4C0; ++p) {
			if (*reinterpret_cast<const std::uint8_t*>(p) == 0xE8 && CallTarget(p) == loader) {
				if (hits < 2) {
					a_sites[hits] = p;
				}
				++hits;
			}
		}
		return hits == 2;
	}

	// ===== Devil sword: attaching again =====

	constexpr int kBusyMs = 50;     // poll while the actor attacks, draws or sheathes
	constexpr int kBusyPolls = 200;  // then the sword is attached again anyway

	std::unordered_map<RE::FormID, std::uint32_t> g_refreshGen;  // main thread

	// removes a biped part's 3D (weapons with their sheath)
	void ClearPart(RE::BipedAnim* a_biped, RE::BIPOBJECT* a_object)
	{
		using func_t = void (*)(RE::BipedAnim*, RE::BIPOBJECT*, bool, std::int32_t);
		static REL::Relocation<func_t> func{ REL::RelocationID(15496, 15661) };
		func(a_biped, a_object, true, 0);
	}

	// the engine's equip path for the 3D: 1st and 3rd person, on the sheath node
	void AttachWeapon(RE::Actor* a_actor, RE::TESObjectWEAP* a_weapon)
	{
		using func_t = void (*)(RE::Actor*, RE::TESForm*, bool);
		static REL::Relocation<func_t> func{ REL::RelocationID(19342, 19769) };
		func(a_actor, a_weapon, false);
	}

	// moves the right hand's weapon from the sheath node into the hand (Actor vfunc 0xB4: actor, weapon, draw, left hand)
	void PutInHand(RE::Actor* a_actor, RE::TESObjectWEAP* a_weapon)
	{
		using func_t = void (*)(RE::Actor*, RE::TESObjectWEAP*, bool, bool);
		(*reinterpret_cast<func_t**>(a_actor))[0xB4](a_actor, a_weapon, true, false);
	}

	bool Busy(RE::Actor* a_actor)
	{
		const auto* state = a_actor->AsActorState();
		const auto  weapon = state->GetWeaponState();
		return state->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone || (weapon != RE::WEAPON_STATE::kSheathed && weapon != RE::WEAPON_STATE::kDrawn);
	}

	// The attach function skips a weapon that already has its 3D, so that goes first. The new model's graph (blade and handle shown or
	// hidden) starts in its idle state: done between attacks, it fits what the sword was showing.
	void Reattach(RE::ActorHandle a_handle, std::uint32_t a_gen, int a_poll = 0)
	{
		const auto ptr = a_handle.get();
		auto*      actor = ptr.get();
		if (!actor || g_refreshGen[actor->GetFormID()] != a_gen || !actor->Get3D(false)) {
			return;  // not loaded: the next load asks the hook
		}
		auto* equipped = actor->GetEquippedObject(false);
		if (KindOf(g_swords, equipped) != Kind::kNormal) {
			return;
		}
		if (a_poll < kBusyPolls && Busy(actor)) {
			Later(kBusyMs, [=]() { Reattach(a_handle, a_gen, a_poll + 1); });
			return;
		}
		auto* sword = static_cast<RE::TESObjectWEAP*>(equipped);
		int   cleared = 0;
		bool  inHand = false;
		for (const bool firstPerson : { false, true }) {
			auto* biped = firstPerson && !actor->IsPlayerRef() ? nullptr : actor->GetBiped1(firstPerson).get();
			for (std::uint32_t slot = RE::BIPED_OBJECTS::kOneHandSword; biped && slot <= RE::BIPED_OBJECTS::kCrossbow; ++slot) {
				auto& object = biped->objects[slot];
				if (object.item != sword || !object.partClone) {
					continue;
				}
				const auto* parent = object.partClone->parent;
				inHand |= parent && parent->name == "WEAPON";
				ClearPart(biped, &object);
				++cleared;
			}
		}
		if (!cleared) {
			return;
		}
		AttachWeapon(actor, sword);
		if (inHand) {
			PutInHand(actor, sword);
		}
		logger::info("yamato: {:08X} '{}' shows the {} sword ({} part(s), {}, waited {} ms)", actor->GetFormID(), actor->GetName(),
			DevilOn() && Visual::IsDressed(actor->GetFormID()) ? "devil" : "normal", cleared, inHand ? "in hand" : "sheathed", a_poll * kBusyMs);
	}
}

namespace Yamato
{
	void Install()
	{
		std::uintptr_t sites[2]{};
		if (!LocateLoads(sites)) {
			logger::error("yamato: weapon part calls not found; the devil sword stays off");
			return;
		}
		auto& trampoline = SKSE::GetTrampoline();
		g_origLoad[0] = reinterpret_cast<LoadPart_t>(trampoline.write_call<5>(sites[0], LoadPart<0>));
		g_origLoad[1] = reinterpret_cast<LoadPart_t>(trampoline.write_call<5>(sites[1], LoadPart<1>));
		const auto parent = kAttachWeaponPart.address();
		logger::info("yamato: weapon part hooks installed (+0x{:X}, +0x{:X})", sites[0] - parent, sites[1] - parent);
	}

	void OnDataLoaded()
	{
		auto* data = RE::TESDataHandler::GetSingleton();
		if (!data->LookupModByName(kYamatoPlugin)) {
			logger::info("yamato: {} not loaded; scabbard and devil sword off", kYamatoPlugin);
			return;
		}
		const auto fromPlugin = [](const RE::TESForm* a_form) {
			const auto* file = a_form ? a_form->GetFile(0) : nullptr;
			return file && _stricmp(file->fileName, kYamatoPlugin.data()) == 0;
		};
		for (auto* sword : data->GetFormArray<RE::TESObjectWEAP>()) {
			if (const auto kind = fromPlugin(sword) ? KindOfModel(sword->GetModel()) : Kind::kNone; kind != Kind::kNone) {
				g_swords.push_back({ sword, kind });
			}
		}
		for (auto* armor : data->GetFormArray<RE::TESObjectARMO>()) {
			if (const auto kind = fromPlugin(armor) && armor->IsShield() ? KindOfModel(armor->worldModels[0].GetModel()) : Kind::kNone; kind != Kind::kNone) {
				g_scabbards.push_back({ armor, kind });
			}
		}
		for (const auto& [form, kind] : g_swords) {
			logger::info("yamato: sword {:08X} '{}' = {}", form->GetFormID(), form->GetName(), kind == Kind::kDevil ? "devil" : "normal");
		}
		for (const auto& [form, kind] : g_scabbards) {
			logger::info("yamato: scabbard {:08X} '{}' = {}, {}", form->GetFormID(), form->GetName(), kind == Kind::kDevil ? "devil" : "normal",
				form->GetEquipSlot() ? "shield slot" : "no equip slot");
		}
		if (!g_swords.empty() && !g_scabbards.empty()) {
			RE::ScriptEventSourceHolder::GetSingleton()->AddEventSink<RE::TESEquipEvent>(EquipSink::Get());
		}
	}

	void OnGameLoaded()
	{
		const auto* sword = First(g_swords, Kind::kDevil);
		if (!sword || !g_origLoad[0]) {
			return;
		}
		bool ok = Visual::Preload(sword->GetModel(), "devil sword");
		if (const auto* scabbard = First(g_scabbards, Kind::kDevil)) {
			const auto* player = RE::PlayerCharacter::GetSingleton();
			const auto* base = player ? player->GetActorBase() : nullptr;
			for (const auto* addon : scabbard->armorAddons) {
				if (addon) {
					Visual::Preload(addon->bipedModels[base && base->IsFemale() ? 1 : 0].GetModel(), "devil scabbard");
				}
			}
		}
		if (ok != g_devilLoaded.exchange(ok)) {
			logger::info("yamato: devil sword models {}", ok ? "found" : "missing: the sword keeps its look in SDT");
		}
	}

	void Reset()
	{
		++g_checkGen;
		g_equipWanted = false;
		g_refreshGen.clear();
	}

	void Configure(bool a_scabbard, bool a_devil)
	{
		g_autoScabbard = a_scabbard;
		g_devilWanted = a_devil;
	}

	RE::TESObjectARMO* DevilScabbard(const RE::TESForm* a_worn)
	{
		return DevilOn() && KindOf(g_scabbards, a_worn) == Kind::kNormal ? First(g_scabbards, Kind::kDevil) : nullptr;
	}

	void Refresh(RE::Actor* a_actor)
	{
		if (a_actor && g_devilLoaded && KindOf(g_swords, a_actor->GetEquippedObject(false)) == Kind::kNormal) {
			Reattach(a_actor->GetHandle(), ++g_refreshGen[a_actor->GetFormID()]);
		}
	}

	void Save(SKSE::SerializationInterface* a_intfc)
	{
		if (g_added && a_intfc->OpenRecord(kRecord, 1)) {
			a_intfc->WriteRecordData(g_added);
		}
	}

	void Load(SKSE::SerializationInterface* a_intfc)
	{
		RE::FormID id = 0;
		if (a_intfc->ReadRecordData(id) == sizeof(id) && !a_intfc->ResolveFormID(id, g_added)) {
			g_added = 0;
		}
	}

	void Revert() { g_added = 0; }
}
