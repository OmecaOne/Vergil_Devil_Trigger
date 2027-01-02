#pragma once

// Settings: Data\OmecaOneVergilSDT.ini, section [SinDevilTrigger], written into the forms the transformation uses and changed live by
// the menu (menu.cpp). Same scheme as Dante's Devil Trigger (its SDT form):
// - Perk entries of vsdtPerkSDT (attack, power attack, power attack stamina, incoming damage, incoming stagger): read by the engine
//   whenever it evaluates them, so a change applies at once.
// - Effect magnitudes of the mode ability vsdtmodeSP (movement, stamina regen, defense, resist, shout cooldown, attack speed, health
//   regen): an active ability keeps its magnitudes, so a change applies at the next transformation.
// - Globals read by effect conditions and the DLL (duration, cost, water walking, no fall damage): saved in the save, so they are set
//   again after every load; a change applies at once.
// - Module settings: cost per second + drain delay (cost.cpp), shout hold time (shout.cpp), size (transform.cpp).
// Attack speed: a bonus (0.3 = +30 %). Comprehensive Attack Rate Patch makes WeaponSpeedMult default to 1, so the bonus is added as is;
// without it the base is 0 ("normal speed") and the magnitude gets +1.
// Shout cooldown: a multiplier (0.2 = a fifth); the engine subtracts the magnitude from ShoutRecoveryMult's 1, so the magnitude is 1 - value.

namespace Settings
{
	// one INI value: [SinDevilTrigger] sdt<key> (or [<section>] sdt<key>)
	struct Option
	{
		const char* key;  // without the sdt prefix
		const char* label;
		const char* help;
		float       min;
		float       max;
		const char* format;  // slider format; nullptr = checkbox (0/1, written as true/false)
		float       defaultValue;
		const char* section = nullptr;  // INI section; nullptr = SinDevilTrigger
		bool        isKey = false;      // a key / button code (input.h; 0 = none): the menu captures it instead of a slider
		const char* choices = nullptr;  // '|'-separated names of the values 0, 1, …: radio buttons instead of a slider
		const char* page = nullptr;     // menu page; nullptr = the section's
	};

	// every option the menu shows, in menu order
	std::span<const Option> Options();

	// at data load: read the INI and apply everything
	void Load();

	// after a save load / new game: globals again (they are saved), attack speed offset from the player's WeaponSpeedMult base
	void OnGameLoaded();

	// current value of an option (INI value, else its default)
	float Get(const Option& a_option);

	// menu: new value; applied on the main thread (SKSE task), not saved
	void Set(const Option& a_option, float a_value);

	// menu: write the option's current value into the INI
	void Save(const Option& a_option);
}
