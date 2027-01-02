// The INI: read, written into perk entries, ability magnitudes, globals and module settings; live changes from the menu.
// Design notes: settings.h. Port of Dante's Devil Trigger settings.cpp (its SDT section).

#include "settings.h"

#include "cost.h"
#include "doppel.h"
#include "input.h"
#include "mimic.h"
#include "shout.h"
#include "taunt.h"
#include "transform.h"
#include "yamato.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace
{
	// ===== Forms =====

	constexpr std::string_view kPlugin = "OmecaOneVergilSDT.esp";
	constexpr const char*      kIniPath = "Data/OmecaOneVergilSDT.ini";
	constexpr const char*      kSection = "SinDevilTrigger";
	constexpr const char*      kPrefix = "sdt";
	constexpr const char*      kDoppelSection = "Doppelganger";
	constexpr const char*      kTauntPage = "Taunt";

	// local form IDs in OmecaOneVergilSDT.esp
	namespace ID
	{
		constexpr RE::FormID Perk = 0xD78;        // vsdtPerkSDT
		constexpr RE::FormID Spell = 0x886;       // vsdtmodeSP
		constexpr RE::FormID CostEffect = 0x84F;  // vsdtcost3MGEF (in the mode ability)

		constexpr RE::FormID MoveSpeed = 0xD79;    // SpeedMult
		constexpr RE::FormID StaminaRate = 0xD7A;  // StaminaRateMult
		constexpr RE::FormID Defense = 0x80E;      // DamageResist
		constexpr RE::FormID ResistFire = 0x80C;   // ResistFire
		constexpr RE::FormID ShoutRate = 0x80D;    // ShoutRecoveryMult
		constexpr RE::FormID AttackSpeed = 0x87A;  // WeaponSpeedMult + LeftWeaponSpeedMult
		constexpr RE::FormID HealRate = 0x818;     // HealRate

		constexpr RE::FormID Duration = 0x814, Cost = 0x85D, WaterWalk = 0x871, NoFall = 0x877;  // sdtmodeduration, sdtmodecost, ...

		constexpr RE::FormID DoppelCost = 0x808, DoppelGhost = 0x81B, DoppelDuration = 0x850, DoppelDistance = 0x893;  // sdtdoppel* globals

		constexpr RE::FormID AbResistFrost = 0x24315, AbResistShock = 0x24318;  // Skyrim.esm
	}

	// ===== Options (menu order; defaults = the shipped INI) =====

	// texts and defaults = Dante's Devil Trigger's SDT options, except the armor bonus (flat DamageResist here)
	constexpr const char* kCostHelp = "Duration 0: magicka per second while transformed (and on activation). Otherwise paid once.";
	constexpr const char* kLater = "Applies at the next transformation.";

	constexpr Settings::Option kOptions[] = {
		{ "modeduration", "Duration (s)", "0 = lasts while you have magicka.", 0.0f, 600.0f, "%.0f", 0.0f },
		{ "modecost", "Magicka cost", kCostHelp, 0.0f, 100.0f, "%.1f", 10.0f },
		{ "costdelay", "Drain delay (s)", "Seconds after the transformation before the per-second drain starts.", 0.0f, 30.0f, "%.1f", 3.0f },
		{ "attackbonus", "Attack damage x", "Normal attack damage multiplier.", 0.5f, 5.0f, "%.2f", 1.5f },
		{ "powerattackbonus", "Power attack damage x", "Power attack damage multiplier.", 0.5f, 5.0f, "%.2f", 1.5f },
		{ "speed", "Attack speed bonus", "Melee attack speed bonus (0.3 = +30 %). Applies at the next transformation.", 0.0f, 2.0f, "%.2f", 0.3f },
		{ "movementspeed", "Movement speed bonus", kLater, 0.0f, 100.0f, "%.0f", 20.0f },
		{ "damagereduction", "Incoming damage x", "Incoming damage multiplier.", 0.0f, 2.0f, "%.2f", 0.5f },
		{ "staggerreduction", "Incoming stagger x", "Incoming stagger multiplier (stagger mods may override it).", 0.0f, 2.0f, "%.2f", 0.0f },
		{ "powerstaminacost", "Power attack stamina x", "Power attack stamina cost multiplier.", 0.0f, 2.0f, "%.2f", 0.8f },
		{ "staminaregen", "Stamina regen bonus", kLater, 0.0f, 200.0f, "%.0f", 20.0f },
		{ "regen", "Health regen", "Added to HealRate (0 = none, as in DMC5). Applies at the next transformation.", 0.0f, 20.0f, "%.1f", 0.0f },
		{ "defense", "Armor bonus", "Flat armor rating, also without worn armor. Applies at the next transformation.", 0.0f, 500.0f, "%.0f",
			75.0f },
		{ "resist", "Fire/frost/shock resist (%)", kLater, 0.0f, 100.0f, "%.0f", 50.0f },
		{ "voicebonus", "Shout cooldown x", "0.2 = a fifth of the cooldown. Applies at the next transformation.", 0.0f, 1.0f, "%.2f", 0.2f },
		{ "nofalldmg", "No fall damage", "", 0.0f, 1.0f, nullptr, 1.0f },
		{ "waterwalking", "Water walking", "", 0.0f, 1.0f, nullptr, 1.0f },
		{ "holdtime", "Shout hold time (s)", "Hold the shout this long to transform / untransform; a shorter press is a tap (summon / banish).",
			0.05f, 1.0f, "%.2f", 0.4f },
		{ "scale", "SDT size", "Size factor while in SDT (1.20 = 20 % larger). Applies at the next SDT transformation.", Transform::kScaleMin,
			Transform::kScaleMax, "%.2f", 1.2f },
		{ "yamatoscabbard", "Yamato: automatic scabbard", "For Chaos Yamato: the scabbard is equipped with the sword and removed with it.", 0.0f, 1.0f,
			nullptr, 1.0f },
		{ "yamatodevil", "Yamato: devil sword in SDT",
			"For Chaos Yamato: the sword and scabbard show their second look (Devil Sword Vergil, if you have that replacer) while you are in SDT. "
			"Applies at the next transformation.",
			0.0f, 1.0f, nullptr, 1.0f },
		{ "doppelcost", "Magicka cost", "Duration 0: magicka per second while the doppelganger is out (and at the summon). Otherwise paid once.",
			0.0f, 100.0f, "%.1f", 5.0f, kDoppelSection },
		{ "doppelduration", "Duration (s)", "0 = stays while you have magicka.", 0.0f, 600.0f, "%.0f", 0.0f, kDoppelSection },
		{ "doppelmimic", "Mimic your moves",
			"On: the doppelganger copies your attacks, power attacks, bashes and blocks (same replacer animation and variant) and "
			"fights on its own while you do nothing. Your dodges are copied only while you hold the recall key. Off: it always fights on its own.",
			0.0f, 1.0f, nullptr, 1.0f, kDoppelSection },
		{ "doppelmimictrigger", "Mimic trigger",
			"Always: your moves are copied; hold the recall key and it also moves with you. Hold to mimic: it fights on its own; while you hold "
			"the recall key it copies your moves and movement. Hold to pause: your moves are copied; while you hold the recall key it fights on "
			"its own. A tap of the recall key always recalls it.",
			0.0f, 2.0f, "%.0f", 0.0f, kDoppelSection, false, "Always|Hold to mimic|Hold to pause" },
		{ "doppelrecallkey", "Recall key", "Tap it to bring the doppelganger back beside you, where a summon shows it, facing your "
			"lock-on target if you are locked on (as Vergil's doppelganger recall in DMC5). Hold it: see Mimic trigger. Not set: your Walk/Run key.",
			0.0f, 281.0f, nullptr, 0.0f, kDoppelSection, true },
		{ "doppeldistance", "Distance", "How far beside you the doppelganger appears and stays (50 in combat). Applies at the next summon or recall.",
			0.0f, 1000.0f, "%.0f", 100.0f, kDoppelSection },
		{ "doppelmimicdelay", "Mimic delay (s)", "How long after you the doppelganger does the same move (0 = at once).", 0.0f, 1.0f, "%.2f", 0.0f,
			kDoppelSection },
		{ "doppelmimicidle", "Own AI after (s)", "Seconds after your last move until the doppelganger attacks, blocks and dodges on its own again.",
			0.0f, 5.0f, "%.1f", 1.5f, kDoppelSection },
		{ "doppelmimicsdt", "Mimic SDT transformations",
			"On: the doppelganger transforms and untransforms with you. Off: a doppelganger summoned as human (weapon sheathed) stays human, "
			"one summoned as devil (weapon drawn) stays devil.",
			0.0f, 1.0f, nullptr, 1.0f, kDoppelSection },
		{ "doppelghost", "Ghost: ignores hits, takes no damage", "On: no damage, no hit impact, never staggered, knocked down or paralyzed, and it doesn't dodge on its own.", 0.0f, 1.0f, nullptr, 0.0f, kDoppelSection },
		// sdtdoppelspareplayer (its melee hits pass through the player) is INI-only, default true
		{ "doppelspareallies", "Its attacks pass through allies",
			"On: the doppelganger's melee hits don't land on followers and everyone not hostile to you (no impact, blood or recoil). "
			"Its current target is always hit.",
			0.0f, 1.0f, nullptr, 1.0f, kDoppelSection },
		{ "doppelstand", "Shield you while you block",
			"On: while you block with the doppelganger out, it steps in front of you and takes the hits; the health it loses is paid "
			"from your magicka (it ends when your magicka is gone). Off: blocking doesn't involve the doppelganger.",
			0.0f, 1.0f, nullptr, 1.0f, kDoppelSection },
		{ "doppelshiftkey", "Shift key", "Hold the recall key and press this key to swap places with the doppelganger at once "
			"(costs magicka and stamina, see the two sliders below). Not set: your Sprint key. With a shift key the recall itself happens when you "
			"release the recall key.",
			0.0f, 281.0f, nullptr, 0.0f, kDoppelSection, true },
		{ "doppelshiftcost", "Shift magicka cost (%)", "Doppel shift costs this share of your max magicka (0 = free).", 0.0f, 100.0f,
			"%.0f", 10.0f, kDoppelSection },
		{ "doppelshiftstamina", "Shift stamina cost (%)", "Doppel shift costs this share of your max stamina (0 = free).", 0.0f, 100.0f,
			"%.0f", 10.0f, kDoppelSection },
		{ "doppeltauntkey", "Taunt key", "Optional. Taunts with your moveset's combat idle; what it does in a fight: see the "
			"options below. With the recall key held: Vergil's taunt, which summons the "
			"doppelganger if it isn't out; it dances in front of you and your slash dispels it at the end (heals you by 20 % of its health). The recall "
			"key does the same for the key or power of Taunt Your Enemies and Taunt Animation. If this key is the same as that mod's key, that mod "
			"does the plain taunt.",
			0.0f, 281.0f, nullptr, 0.0f, kDoppelSection, true, nullptr, kTauntPage },
		{ "tauntmagicka", "Magicka back (%)", "With enemies around, a finished taunt or 8 seconds of the doppelganger's dance give back this share of your max "
			"magicka. Nothing if you move, dodge, block or get hit before that. 0 = off.",
			0.0f, 100.0f, "%.0f", 20.0f, kDoppelSection, false, nullptr, kTauntPage },
		{ "tauntdraw", "Draw the enemies", "Enemies that fight your doppelganger or followers turn to you for 6 seconds. With the recall key, "
			"they go for your dancing doppelganger until the dance ends, frightened ones once their fear is over.",
			0.0f, 1.0f, nullptr, 1.0f, kDoppelSection, false, nullptr, kTauntPage },
		{ "tauntenrage", "Enrage chance (%)", "Chance for each enemy to get enraged for 10 seconds: attacks more, hardly blocks. 0 = off.",
			0.0f, 100.0f, "%.0f", 40.0f, kDoppelSection, false, nullptr, kTauntPage },
		{ "tauntfear", "Fear chance (%)", "Chance for each enemy much weaker than you (at most 60 % of your level, or up to level 5) to flee for 10 seconds "
			"instead. Not undead, daedra, automatons, dragons, unique or essential characters. 0 = off.",
			0.0f, 100.0f, "%.0f", 25.0f, kDoppelSection, false, nullptr, kTauntPage },
	};

	// ===== State =====

	std::mutex                         g_lock;  // g_ini (menu thread + main thread)
	std::map<std::string, std::string> g_ini;   // "section.key" (lower case) -> value
	float                              g_attackSpeedOffset = 0.0f;  // 1 when the player's WeaponSpeedMult base is 0 (no CARP)

	// ===== INI =====

	std::string Lower(std::string s)
	{
		std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	std::string Trim(const std::string& s)
	{
		const auto b = s.find_first_not_of(" \t\r\n");
		const auto e = s.find_last_not_of(" \t\r\n");
		return b == std::string::npos ? std::string{} : s.substr(b, e - b + 1);
	}

	const char* SectionOf(const Settings::Option& a_option) { return a_option.section ? a_option.section : kSection; }

	std::string IniKey(const Settings::Option& a_option) { return Lower(SectionOf(a_option)) + "." + kPrefix + a_option.key; }

	// Data\OmecaOneVergilSDT.ini into g_ini (comments after ';' dropped)
	void LoadIni()
	{
		std::ifstream in(kIniPath);
		if (!in) {
			logger::error("{} not found; using the values stored in {}", kIniPath, kPlugin);
			return;
		}
		std::scoped_lock lock(g_lock);
		std::string      line, section;
		while (std::getline(in, line)) {
			line = Trim(line);
			if (line.empty() || line[0] == ';' || line[0] == '#') {
				continue;
			}
			if (line.front() == '[' && line.back() == ']') {
				section = Lower(Trim(line.substr(1, line.size() - 2)));
				continue;
			}
			const auto eq = line.find('=');
			if (eq == std::string::npos) {
				continue;
			}
			auto value = line.substr(eq + 1);
			if (const auto c = value.find(';'); c != std::string::npos) {
				value = value.substr(0, c);
			}
			g_ini[section + "." + Lower(Trim(line.substr(0, eq)))] = Trim(value);
		}
		logger::info("read {} values from {}", g_ini.size(), kIniPath);
	}

	// [a_section] sdt<key> as a number (true/false = 1/0); nullopt when missing or not a number
	std::optional<float> IniFloat(std::string_view a_key, const char* a_section = kSection)
	{
		std::string raw;
		{
			std::scoped_lock lock(g_lock);
			const auto       it = g_ini.find(Lower(a_section) + "." + kPrefix + std::string(a_key));
			if (it == g_ini.end()) {
				return std::nullopt;
			}
			raw = it->second;
		}
		const auto v = Lower(raw);
		if (v == "true") {
			return 1.0f;
		}
		if (v == "false") {
			return 0.0f;
		}
		try {
			return std::stof(v);
		} catch (...) {
			logger::warn("[{}] {}{} = '{}' is not a number; ignored", a_section, kPrefix, a_key, raw);
			return std::nullopt;
		}
	}

	// writes a_key=a_value into [a_section] of the INI (replaces the key, or adds it below the section header)
	bool SaveIniValue(const char* a_section, const std::string& a_key, const std::string& a_value)
	{
		std::vector<std::string> lines;
		{
			std::ifstream in(kIniPath);
			if (!in) {
				logger::warn("settings: {} not found; {} not saved", kIniPath, a_key);
				return false;
			}
			for (std::string line; std::getline(in, line);) {
				if (!line.empty() && line.back() == '\r') {
					line.pop_back();
				}
				lines.push_back(line);
			}
		}
		const auto  section = Lower(a_section);
		const auto  key = Lower(a_key);
		std::string current;
		std::size_t header = std::string::npos;
		bool        done = false;
		for (std::size_t i = 0; i < lines.size() && !done; ++i) {
			const auto t = Trim(lines[i]);
			if (t.size() > 2 && t.front() == '[' && t.back() == ']') {
				current = Lower(Trim(t.substr(1, t.size() - 2)));
				if (current == section) {
					header = i;
				}
				continue;
			}
			const auto eq = t.find('=');
			if (current == section && eq != std::string::npos && t[0] != ';' && Lower(Trim(t.substr(0, eq))) == key) {
				lines[i] = a_key + "=" + a_value;
				done = true;
			}
		}
		if (!done) {
			if (header == std::string::npos) {
				lines.push_back(std::format("[{}]", a_section));
				header = lines.size() - 1;
			}
			lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(header) + 1, { a_key + "=" + a_value, "" });
		}
		std::ofstream out(kIniPath, std::ios::binary | std::ios::trunc);  // binary: text mode turned "\r\n" into "\r\r\n"
		if (!out) {
			logger::warn("settings: can't write {}", kIniPath);
			return false;
		}
		for (const auto& line : lines) {
			out << line << "\r\n";
		}
		logger::info("settings: saved [{}] {}={}", a_section, a_key, a_value);
		return true;
	}

	// ===== Applying the INI to the forms =====

	// a form of OmecaOneVergilSDT.esp (or a_file) by its local ID; logs a missing one
	template <class T>
	T* Form(RE::FormID a_local, std::string_view a_file = kPlugin)
	{
		auto* form = RE::TESDataHandler::GetSingleton()->LookupForm<T>(a_local, a_file);
		if (!form) {
			logger::error("form {:03X} not found in {}", a_local, a_file);
		}
		return form;
	}

	// the mode perk's one-value entry points (attack, power attack, power attack stamina, incoming damage, incoming stagger)
	void SetPerkValues(bool a_log)
	{
		auto* perk = Form<RE::BGSPerk>(ID::Perk);
		if (!perk) {
			return;
		}
		using EP = RE::BGSEntryPoint::ENTRY_POINT;
		const std::pair<EP, const char*> keys[] = {
			{ EP::kModAttackDamage, "attackbonus" },
			{ EP::kModPowerAttackDamage, "powerattackbonus" },
			{ EP::kModPowerAttackStamina, "powerstaminacost" },
			{ EP::kModIncomingDamage, "damagereduction" },
			{ EP::kModIncomingStagger, "staggerreduction" },
		};
		for (auto* entry : perk->perkEntries) {
			if (!entry || entry->GetType() != RE::PERK_ENTRY_TYPE::kEntryPoint) {
				continue;
			}
			auto* ep = static_cast<RE::BGSEntryPointPerkEntry*>(entry);
			auto* data = ep->functionData;
			if (!data || data->GetType() != RE::BGSEntryPointFunctionData::ENTRY_POINT_FUNCTION_DATA::kOneValue) {
				continue;
			}
			for (const auto& [point, key] : keys) {
				if (ep->entryData.entryPoint.get() == point) {
					if (const auto v = IniFloat(key)) {
						static_cast<RE::BGSEntryPointFunctionDataOneValue*>(data)->data = *v;
						if (a_log) {
							logger::info("  {}{} = {}", kPrefix, key, *v);
						}
					}
				}
			}
		}
	}

	// the mode ability's effect magnitudes (all other buffs)
	void SetSpellMagnitudes(bool a_log)
	{
		auto* spell = Form<RE::SpellItem>(ID::Spell);
		if (!spell) {
			return;
		}
		const auto* frost = Form<RE::EffectSetting>(ID::AbResistFrost, "Skyrim.esm");
		const auto* shock = Form<RE::EffectSetting>(ID::AbResistShock, "Skyrim.esm");

		for (auto* effect : spell->effects) {
			if (!effect || !effect->baseEffect) {
				continue;
			}
			auto*       base = effect->baseEffect;
			const char* key = nullptr;
			float       offset = 0.0f;
			bool        subtract = false;
			if (base == frost || base == shock) {
				key = "resist";
			} else if (base->GetFile(0) && base->GetFile(0)->GetFilename() == kPlugin) {
				switch (base->GetLocalFormID()) {
				case ID::MoveSpeed:   key = "movementspeed"; break;
				case ID::StaminaRate: key = "staminaregen"; break;
				case ID::Defense:     key = "defense"; break;
				case ID::ResistFire:  key = "resist"; break;
				case ID::ShoutRate:   key = "voicebonus"; subtract = true; break;
				case ID::AttackSpeed: key = "speed"; offset = g_attackSpeedOffset; break;
				case ID::HealRate:    key = "regen"; break;
				default: break;
				}
			}
			if (!key) {
				continue;
			}
			if (const auto v = IniFloat(key)) {
				// ShoutRecoveryMult works like vanilla's Fortify Shout effects: the magnitude is subtracted from 1
				effect->effectItem.magnitude = subtract ? 1.0f - *v : *v + offset;
				if (a_log) {
					logger::info("  {}{} = {} -> {} magnitude {}", kPrefix, key, *v, base->GetName(), effect->effectItem.magnitude);
				}
			}
		}
	}

	// duration, cost, water walking, no fall damage (read by effect conditions; saved, so set again after every load)
	void SetGlobals()
	{
		const std::pair<RE::FormID, const char*> globals[] = {
			{ ID::Duration, "modeduration" }, { ID::Cost, "modecost" }, { ID::WaterWalk, "waterwalking" }, { ID::NoFall, "nofalldmg" }
		};
		for (const auto& [id, key] : globals) {
			auto*      global = Form<RE::TESGlobal>(id);
			const auto v = IniFloat(key);
			if (global && v) {
				global->value = *v;
			}
		}
	}

	// the modules' settings: cost, shout hold time, size
	void ConfigureModules(bool a_log)
	{
		Cost::Settings s;
		if (auto* global = Form<RE::TESGlobal>(ID::Cost)) {
			s.rate = global->value;  // the value stored in the ESP when the INI has no key
		}
		s.rate = IniFloat("modecost").value_or(s.rate);
		s.delay = IniFloat("costdelay").value_or(s.delay);
		Cost::Configure(Form<RE::EffectSetting>(ID::CostEffect), s, a_log);
		Shout::SetHoldSeconds(IniFloat("holdtime").value_or(0.4f));
		Transform::SetScale(IniFloat("scale").value_or(1.2f));
		Yamato::Configure(IniFloat("yamatoscabbard").value_or(1.0f) != 0.0f, IniFloat("yamatodevil").value_or(1.0f) != 0.0f);

		// [Doppelganger]; missing keys: the values stored in the ESP's globals
		const auto glob = [](RE::FormID a_id, float a_default) {
			auto* global = Form<RE::TESGlobal>(a_id);
			return global ? global->value : a_default;
		};
		Doppel::Settings d;
		d.cost = IniFloat("doppelcost", kDoppelSection).value_or(glob(ID::DoppelCost, d.cost));
		d.duration = IniFloat("doppelduration", kDoppelSection).value_or(glob(ID::DoppelDuration, d.duration));
		d.ghost = IniFloat("doppelghost", kDoppelSection).value_or(0.0f) != 0.0f;  // default off (the ESP global still says 1: not read)
		d.distance = IniFloat("doppeldistance", kDoppelSection).value_or(glob(ID::DoppelDistance, d.distance));
		d.mimicForm = IniFloat("doppelmimicsdt", kDoppelSection).value_or(1.0f) != 0.0f;
		d.sparePlayer = IniFloat("doppelspareplayer", kDoppelSection).value_or(1.0f) != 0.0f;
		d.spareAllies = IniFloat("doppelspareallies", kDoppelSection).value_or(1.0f) != 0.0f;
		d.stand = IniFloat("doppelstand", kDoppelSection).value_or(1.0f) != 0.0f;
		d.shiftCost = IniFloat("doppelshiftcost", kDoppelSection).value_or(10.0f);
		d.shiftStamina = IniFloat("doppelshiftstamina", kDoppelSection).value_or(10.0f);
		Doppel::Configure(d);
		Taunt::Settings t;
		t.magicka = IniFloat("tauntmagicka", kDoppelSection).value_or(t.magicka);
		t.draw = IniFloat("tauntdraw", kDoppelSection).value_or(1.0f) != 0.0f;
		t.enrage = IniFloat("tauntenrage", kDoppelSection).value_or(t.enrage);
		t.fear = IniFloat("tauntfear", kDoppelSection).value_or(t.fear);
		Taunt::Configure(t);
		Mimic::SetReplay(IniFloat("doppelmimic", kDoppelSection).value_or(1.0f) != 0.0f);
		Mimic::SetTrigger(static_cast<int>(IniFloat("doppelmimictrigger", kDoppelSection).value_or(0.0f)));
		Input::SetRecallKey(static_cast<int>(IniFloat("doppelrecallkey", kDoppelSection).value_or(0.0f)));
		Input::SetTauntKey(static_cast<int>(IniFloat("doppeltauntkey", kDoppelSection).value_or(0.0f)));
		Input::SetShiftKey(static_cast<int>(IniFloat("doppelshiftkey", kDoppelSection).value_or(0.0f)));
		Mimic::SetTiming(IniFloat("doppelmimicdelay", kDoppelSection).value_or(0.0f), IniFloat("doppelmimicidle", kDoppelSection).value_or(1.5f));
	}

	void Apply(bool a_log)
	{
		if (a_log) {
			logger::info("[{}]", kSection);
		}
		SetPerkValues(a_log);
		SetSpellMagnitudes(a_log);
		ConfigureModules(a_log);
		SetGlobals();
	}

	std::string FormatValue(const Settings::Option& a_option, float a_value)
	{
		if (a_option.isKey) {
			return std::to_string(static_cast<int>(a_value));
		}
		if (!a_option.format) {
			return a_value != 0.0f ? "true" : "false";
		}
		return std::format("{:.4g}", a_value);
	}
}

namespace Settings
{
	std::span<const Option> Options() { return kOptions; }

	void Load()
	{
		LoadIni();
		Apply(true);
	}

	void OnGameLoaded()
	{
		SetGlobals();  // globals are stored in the save
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return;
		}
		const float offset = player->AsActorValueOwner()->GetBaseActorValue(RE::ActorValue::kWeaponSpeedMult) == 0.0f ? 1.0f : 0.0f;
		if (offset != g_attackSpeedOffset) {
			g_attackSpeedOffset = offset;
			logger::warn("player's WeaponSpeedMult base is {} (Comprehensive Attack Rate Patch {}): attack speed magnitude {}", offset ? 0 : 1,
				offset ? "missing?" : "active", offset ? "gets +1" : "as in the INI");
			SetSpellMagnitudes(true);
		}
	}

	float Get(const Option& a_option) { return IniFloat(a_option.key, SectionOf(a_option)).value_or(a_option.defaultValue); }

	void Set(const Option& a_option, float a_value)
	{
		{
			std::scoped_lock lock(g_lock);
			g_ini[IniKey(a_option)] = FormatValue(a_option, a_value);
		}
		SKSE::GetTaskInterface()->AddTask([]() { Apply(false); });
	}

	void Save(const Option& a_option)
	{
		SaveIniValue(SectionOf(a_option), std::string(kPrefix) + a_option.key, FormatValue(a_option, Get(a_option)));
	}
}
