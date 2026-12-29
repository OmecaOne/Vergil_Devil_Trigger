#include "util.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace
{
	std::atomic<std::uint32_t> g_epoch{ 0 };  // bumped by DropLater (save load / new game)

	// the live effects of one base on an actor
	class FindEffects final : public RE::MagicTarget::ForEachActiveEffectVisitor
	{
	public:
		explicit FindEffects(const RE::EffectSetting* a_base) :
			base(a_base) {}

		RE::BSContainer::ForEachResult Accept(RE::ActiveEffect* a_effect) override
		{
			if (a_effect && a_effect->GetBaseObject() == base && !a_effect->flags.any(RE::ActiveEffect::Flag::kDispelled)) {
				found.push_back(a_effect);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		}

		const RE::EffectSetting*       base;
		std::vector<RE::ActiveEffect*> found;
	};
}

namespace Util
{
	void Later(int a_ms, std::function<void()> a_fn)
	{
		std::thread([a_ms, epoch = g_epoch.load(), fn = std::move(a_fn)]() mutable {
			std::this_thread::sleep_for(std::chrono::milliseconds(a_ms));
			SKSE::GetTaskInterface()->AddTask([epoch, fn = std::move(fn)]() {
				if (epoch == g_epoch.load()) {
					fn();
				}
			});
		}).detach();
	}

	void DropLater() { ++g_epoch; }

	bool Has(RE::Actor* a_actor, const RE::EffectSetting* a_base)
	{
		if (!a_actor || !a_base) {
			return false;
		}
		FindEffects v(a_base);
		a_actor->AsMagicTarget()->VisitEffects(v);
		return std::ranges::any_of(v.found, [](auto* e) { return !e->flags.any(RE::ActiveEffect::Flag::kInactive); });
	}

	void DispelAll(RE::Actor* a_actor, const RE::EffectSetting* a_base)
	{
		if (!a_actor || !a_base) {
			return;
		}
		FindEffects v(a_base);
		a_actor->AsMagicTarget()->VisitEffects(v);
		for (auto* effect : v.found) {
			effect->Dispel(true);
		}
	}

	RE::Actor* TargetActor(RE::ActiveEffect* a_effect)
	{
		auto* ref = a_effect->target ? a_effect->target->GetTargetStatsObject() : nullptr;
		return ref ? ref->As<RE::Actor>() : nullptr;
	}

	void Cast(RE::Actor* a_actor, RE::SpellItem* a_spell)
	{
		if (auto* caster = a_spell ? a_actor->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant) : nullptr) {
			caster->CastSpellImmediate(a_spell, false, a_actor, 1.0f, false, 0.0f, a_actor);
		}
	}

	void PlaySound(RE::TESForm* a_sound, RE::Actor* a_actor)
	{
		RE::BSISoundDescriptor* descriptor = nullptr;
		if (auto* sound = a_sound ? a_sound->As<RE::TESSound>() : nullptr) {
			descriptor = sound->descriptor;
		} else if (auto* form = a_sound ? a_sound->As<RE::BGSSoundDescriptorForm>() : nullptr) {
			descriptor = form;
		}
		auto* audio = RE::BSAudioManager::GetSingleton();
		if (!descriptor || !audio) {
			return;
		}
		RE::BSSoundHandle handle;
		audio->GetSoundHandle(handle, descriptor);
		if (!handle.IsValid()) {
			return;
		}
		handle.SetPosition(a_actor->GetPosition());
		if (auto* node = a_actor->Get3D()) {
			handle.SetObjectToFollow(node);
		}
		handle.Play();
	}

	RE::BSScript::Internal::VirtualMachine* VM() { return RE::BSScript::Internal::VirtualMachine::GetSingleton(); }

	void BoolResult::operator()(RE::BSScript::Variable a_result)
	{
		const bool ok = a_result.IsBool() && a_result.GetBool();
		SKSE::GetTaskInterface()->AddTask([f = fn, ok]() { f(ok); });
	}

	void Notify(const char* a_text) { CallStatic("Debug", "Notification", RE::BSFixedString(a_text)); }
}
