#pragma once

// Small helpers shared by the modules: form lookup, delayed tasks, active effects, casting, sounds, Papyrus calls.

#include <functional>

namespace Util
{
	inline constexpr std::string_view kPlugin = "OmecaOneVergilSDT.esp";
	inline constexpr std::string_view kJCE = "Judgement Cut End - ap05's Remake.esp";  // a master of kPlugin
	inline constexpr std::string_view kColdharbour = "Flames of Coldharbour.esp";      // optional

	// a form by its local ID; a missing one is logged and clears a_ok. LookupForm<T> casts by form type, which generic classes
	// (TESForm, TESBoundObject) don't have: those are cast by hand
	template <class T>
	T* Lookup(RE::FormID a_local, std::string_view a_file, bool& a_ok)
	{
		auto* raw = RE::TESDataHandler::GetSingleton()->LookupForm(a_local, a_file);
		T*    form = nullptr;
		if constexpr (std::is_same_v<T, RE::TESForm>) {
			form = raw;
		} else if constexpr (std::is_same_v<T, RE::TESBoundObject>) {
			form = raw && raw->IsBoundObject() ? static_cast<RE::TESBoundObject*>(raw) : nullptr;
		} else {
			form = raw ? raw->As<T>() : nullptr;
		}
		if (!form) {
			logger::error("form {:03X} not found in {}", a_local, a_file);
			a_ok = false;
		}
		return form;
	}

	// a_fn on the main thread after a_ms milliseconds, unless a save is loaded in between (DropLater)
	void Later(int a_ms, std::function<void()> a_fn);
	void DropLater();

	// the actor has a live (not inactive, not dispelled) effect of this base
	bool Has(RE::Actor* a_actor, const RE::EffectSetting* a_base);

	// dispels every effect of this base on the actor
	void DispelAll(RE::Actor* a_actor, const RE::EffectSetting* a_base);

	// the actor an active effect is on (nullptr for objects)
	RE::Actor* TargetActor(RE::ActiveEffect* a_effect);

	// the actor casts a_spell on itself at once
	void Cast(RE::Actor* a_actor, RE::SpellItem* a_spell);

	// plays a sound (SOUN or SNDR form) at the actor, following its 3D
	void PlaySound(RE::TESForm* a_sound, RE::Actor* a_actor);

	// ===== Papyrus calls (no CommonLib equivalent: Debug.Notification, Game.TeachWord, Actor.AddShout, ObjectReference.RemoveItem) =====

	RE::BSScript::Internal::VirtualMachine* VM();

	// a Papyrus call's bool result, handed to a_fn on the main thread
	class BoolResult final : public RE::BSScript::IStackCallbackFunctor
	{
	public:
		explicit BoolResult(std::function<void(bool)> a_fn) :
			fn(std::move(a_fn)) {}

		void operator()(RE::BSScript::Variable a_result) override;
		void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

	private:
		std::function<void(bool)> fn;
	};

	// a_form.a_fn(a_args...) of Papyrus class a_class on the VM; a_callback (may be empty) gets the result
	template <class... Args>
	bool CallMethod(RE::TESForm* a_form, const char* a_class, const char* a_fn, RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> a_callback,
		Args&&... a_args)
	{
		auto* vm = VM();
		if (!vm || !a_form) {
			return false;
		}
		const auto handle = vm->GetObjectHandlePolicy()->GetHandleForObject(a_form->GetFormType(), a_form);
		if (!vm->DispatchMethodCall(handle, a_class, a_fn, RE::MakeFunctionArguments(std::forward<Args>(a_args)...), a_callback)) {
			logger::warn("{}.{} could not be dispatched", a_class, a_fn);
			return false;
		}
		return true;
	}

	// a static Papyrus function, result ignored
	template <class... Args>
	void CallStatic(const char* a_class, const char* a_fn, Args&&... a_args)
	{
		if (auto* vm = VM()) {
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
			vm->DispatchStaticCall(a_class, a_fn, RE::MakeFunctionArguments(std::forward<Args>(a_args)...), none);
		}
	}

	// Debug.Notification (top-left message)
	void Notify(const char* a_text);
}
