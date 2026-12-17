#include "Settings.h"

namespace LODFix
{
	namespace
	{
		constexpr auto kIniPath = L"Data/SKSE/Plugins/SkyrimLODFixes.ini";
	}

	Settings& Settings::Get()
	{
		static Settings singleton;
		return singleton;
	}

	void Settings::Load()
	{
		CSimpleIniA ini;
		ini.SetUnicode();

		if (const auto result = ini.LoadFile(kIniPath); result != SI_OK) {
			logger::info("No config at Data/SKSE/Plugins/SkyrimLODFixes.ini; using defaults");
			return;
		}

		enableLODReset = ini.GetBoolValue("General", "bEnableLODReset", enableLODReset);
		enableInstanceGroupLock =
			ini.GetBoolValue("General", "bEnableInstanceGroupLock", enableInstanceGroupLock);
		enableLargeRefFix = ini.GetBoolValue("General", "bEnableLargeRefFix", enableLargeRefFix);
		enableLargeRefCountFix =
			ini.GetBoolValue("General", "bEnableLargeRefCountFix", enableLargeRefCountFix);
		logDiagnostics = ini.GetBoolValue("General", "bLogDiagnostics", logDiagnostics);

		logger::info("Config: lodReset={} instanceGroupLock={} largeRefFix={} largeRefCountFix={} diagnostics={}",
			enableLODReset, enableInstanceGroupLock, enableLargeRefFix, enableLargeRefCountFix, logDiagnostics);
	}
}
