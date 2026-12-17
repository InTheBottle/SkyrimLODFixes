#pragma once

namespace LODFix::LargeRefFix
{
	/** Keeps non-ESM-overwritten large refs in the filtered RNAM list and releases refs that would hold a cell's LOD on; call at load. */
	void Install();

	/** Logs what both fixes did so far and how many zero formIDs sit in the filtered RNAM lists. */
	void LogState(std::string_view a_reason);
}
