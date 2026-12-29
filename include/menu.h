#pragma once

// SKSE Menu Framework section "Vergil's Devil Trigger" (optional: without the framework nothing is registered), one page per INI section:
// "Sin Devil Trigger" ([SinDevilTrigger]) and "Doppelganger" ([Doppelganger]).
// Every INI setting (settings.cpp, Settings::Options): slider or checkbox + Default button, applied at once and written to
// OmecaOneVergilSDT.ini when the control is released.

namespace Menu
{
	// at data load, after the INI was read
	void Register();
}
