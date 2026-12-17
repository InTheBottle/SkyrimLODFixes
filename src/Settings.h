#pragma once
#include "SimpleIni.h"

namespace LODFix
{
	/** Plugin configuration, read from SKSE/Plugins/SkyrimLODFixes.ini. */
	struct Settings
	{
		bool enableLODReset = true;

		/** Culling of tree LOD and grass holds the engine's instance-group lock. */
		bool enableInstanceGroupLock = true;

		/** Large refs overwritten by non-ESM plugins stay large refs instead of breaking their cell's LOD. */
		bool enableLargeRefFix = true;

		/** Large refs that will never load their full model stop holding their cell's large-ref LOD on. */
		bool enableLargeRefCountFix = true;

		/** One state line on game load and after each loading screen. Off by default. */
		bool logDiagnostics = false;

		static Settings& Get();

		/** Loads the INI, keeping defaults for anything absent or malformed. */
		void Load();
	};
}
