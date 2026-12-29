#include "LargeRefFix.h"

#include "Settings.h"

#include <atomic>
#include <bit>
#include <format>
#include <unordered_map>
#include <vector>

namespace LODFix::LargeRefFix
{
	namespace
	{
		constexpr std::size_t kRemoveScan = 0x80;
		// Patched at its entry, not at InitItemImpl's call, so wrappers of that call (LoadAccel) keep working.
		constexpr REL::RelocationID kRemoveID{ 17804, 18216 };

		constexpr std::uintptr_t kCellStateMapOffset = 0xD0;
		constexpr std::uintptr_t kExtraListOffset = 0x70;
		constexpr std::int8_t kModelLoaded = 2;
		constexpr auto kNeverLoads = RE::TESForm::RecordFlags::kDisabled | RE::TESForm::RecordFlags::kDeleted;

		constexpr REL::RelocationID kPromoteCellID{ 17821, 18236 };
		constexpr REL::RelocationID kTaskFinishID{ 17865, 18269 };
		constexpr REL::RelocationID kRelease3DID{ 17809, 18221 };
		constexpr REL::RelocationID kReAddID{ 17806, 18218 };
		constexpr REL::RelocationID kIsLargeRefID{ 17807, 18219 };
		constexpr REL::RelocationID kSetOwnerCellID{ 11511, 11657 };
		// AE stores cell state through one function; SE inlines it around a try-insert called twice.
		constexpr REL::RelocationID kStoreCellStateID{ 17832, 18245 };
		constexpr std::size_t kTaskFinishScan = 0x100;
		constexpr std::size_t kReAddScan = 0x60;

		constexpr REL::RelocationID kReleaseCellID{ 17822, 18237 };
		constexpr REL::RelocationID kDemoteID{ 15158, 15331 };
		constexpr REL::RelocationID kSet3DTryLockedID{ 12233, 12358 };
		constexpr REL::RelocationID kRemoveReferenceID{ 18568, 19032 };
		constexpr std::size_t kReleaseCellScan = 0x3C0;

		std::atomic<std::uint32_t> g_kept{ 0 };
		std::atomic<std::uint32_t> g_released{ 0 };
		bool g_installed = false;
		bool g_countInstalled = false;

		using Release3D_t = void(RE::BGSLargeRefData*, RE::TESObjectREFR*);
		Release3D_t* g_release3D = nullptr;
		std::uintptr_t g_largeRefCheckSite = 0;

		std::uintptr_t CallTarget(std::uintptr_t a_site)
		{
			return a_site + 5 + static_cast<std::intptr_t>(*reinterpret_cast<const std::int32_t*>(a_site + 1));
		}

		bool InModule(std::uintptr_t a_address)
		{
			const auto text = REL::Module::get().segment(REL::Segment::textx);
			return a_address >= text.address() && a_address < text.address() + text.size();
		}

		std::vector<std::uintptr_t> CallsIn(std::uintptr_t a_func, std::size_t a_scan)
		{
			const auto* code = reinterpret_cast<const std::uint8_t*>(a_func);
			std::vector<std::uintptr_t> sites;
			for (std::size_t i = 0; i + 5 <= a_scan; ++i) {
				if (code[i] == 0xE8) {
					sites.push_back(a_func + i);
				}
			}
			return sites;
		}

		std::vector<std::uintptr_t> CallsTo(std::uintptr_t a_func, std::size_t a_scan, std::uintptr_t a_target)
		{
			auto sites = CallsIn(a_func, a_scan);
			std::erase_if(sites, [&](std::uintptr_t a_site) { return CallTarget(a_site) != a_target; });
			return sites;
		}

		// The engine's remove: unhooked prologue, then two calls to one in-exe helper (filtered map, full map).
		bool IsRemoveShape(std::uintptr_t a_remove)
		{
			const auto* code = reinterpret_cast<const std::uint8_t*>(a_remove);
			const auto calls = CallsIn(a_remove, kRemoveScan);
			return code[0] == 0x48 && code[1] == 0x89 && calls.size() == 2 &&
			       CallTarget(calls[0]) == CallTarget(calls[1]) && InModule(CallTarget(calls[0]));
		}

		// Engine helper never stores the shrunk count; filtered list kept so the ref stays large.
		void RemoveFromFullMap(RE::BGSLargeRefData* a_data, RE::FormID a_formID)
		{
			if (!a_data) {
				return;
			}
			bool found = false;
			for (const auto& entry : a_data->cellFormIDMap) {
				auto* ids = entry.second;
				if (!ids) {
					continue;
				}
				const auto count = ids[0];
				std::uint32_t kept = 0;
				for (std::uint32_t i = 1; i <= count; ++i) {
					if (ids[i] != a_formID) {
						ids[++kept] = ids[i];
					}
				}
				for (auto i = kept + 1; i <= count; ++i) {
					ids[i] = 0;
				}
				ids[0] = kept;
				found = found || kept != count;
			}
			if (found) {
				g_kept.fetch_add(1, std::memory_order_relaxed);
			}
		}

		// The engine makes refs of a non-ESM plugin persistent and its demote refuses those, so the model stays loaded.
		// Same unload as the engine does for an ESM ref, without deleting the ref.
		struct DemoteReference
		{
			static bool Thunk(void* a_manager, RE::TESObjectREFR* a_ref, RE::TESObjectCELL* a_skyCell, bool a_allowActors)
			{
				const bool demoted = original(a_manager, a_ref, a_skyCell, a_allowActors);
				const auto* file = a_ref->GetFile();
				if (!demoted && file && file->recordFlags.none(RE::TESFile::RecordFlag::kMaster) &&
					a_ref->GetParentCell() == a_skyCell && !a_ref->extraList.HasType(RE::ExtraDataType::kPromotedRef)) {
					using Set3D_t = void(RE::TESObjectREFR*, RE::NiAVObject*, bool);
					using RemoveReference_t = void(RE::TESObjectCELL*, RE::TESObjectREFR*);
					static REL::Relocation<Set3D_t> set3D{ kSet3DTryLockedID };
					static REL::Relocation<RemoveReference_t> removeReference{ kRemoveReferenceID };
					set3D(a_ref, nullptr, true);
					removeReference(a_skyCell, a_ref);
				}
				return demoted;
			}

			static inline REL::Relocation<decltype(Thunk)> original;
		};

		// Read per call: the same check gates the engine's 3D-load release, whichever plugin replaced it.
		bool PassesLargeRefCheck(RE::TESObjectREFR* a_ref)
		{
			using Check_t = bool(RE::TESObjectREFR*);
			return reinterpret_cast<Check_t*>(CallTarget(g_largeRefCheckSite))(a_ref);
		}

		void Release(RE::BGSLargeRefData* a_data, RE::TESObjectREFR* a_ref)
		{
			g_release3D(a_data, a_ref);
			g_released.fetch_add(1, std::memory_order_relaxed);
		}

		// Counted in-memory refs that will never load 3D or never pass the check are released at once.
		void ReleaseStuckRefs(void* a_cellStateMap, const RE::CellID& a_cell)
		{
			auto* data = reinterpret_cast<RE::BGSLargeRefData*>(reinterpret_cast<std::uintptr_t>(a_cellStateMap) - kCellStateMapOffset);
			const auto it = data->cellFormIDMapFiltered.find(a_cell);
			if (it == data->cellFormIDMapFiltered.end() || !it->second) {
				return;
			}
			const auto* ids = it->second;
			for (std::uint32_t i = 1; i <= ids[0]; ++i) {
				RE::TESObjectREFRPtr ref{ RE::TESForm::LookupByID<RE::TESObjectREFR>(ids[i]) };
				if (!ref || !ref->IsInitialized() || ref->GetReferenceRuntimeData().modelState == kModelLoaded) {
					continue;
				}
				if ((ref->GetFormFlags() & kNeverLoads) != 0 || !PassesLargeRefCheck(ref.get())) {
					Release(data, ref.get());
				}
			}
		}

		struct StoreCellState
		{
			static std::uintptr_t Thunk(void* a_map, RE::CellID* a_cell, void* a_state, void* a_out)
			{
				const auto result = original(a_map, a_cell, a_state, a_out);
				ReleaseStuckRefs(a_map, *a_cell);
				return result;
			}

			static inline REL::Relocation<decltype(Thunk)> original;
		};

		struct TryStoreCellState
		{
			static bool Thunk(void* a_map, void* a_sentinel, std::uint32_t a_hash, RE::CellID* a_cell, void* a_state, void* a_out)
			{
				const bool stored = original(a_map, a_sentinel, a_hash, a_cell, a_state, a_out);
				if (stored) {
					ReleaseStuckRefs(a_map, *a_cell);
				}
				return stored;
			}

			static inline REL::Relocation<decltype(Thunk)> original;
		};

		// The task path already releases disabled/deleted refs; refs failing the check are released here.
		struct SetTaskOwnerCell
		{
			static void Thunk(RE::ExtraDataList* a_list, RE::TESObjectCELL* a_cell, std::uint32_t a_cellKey)
			{
				original(a_list, a_cell, a_cellKey);
				if (!a_cell || a_cell->IsInteriorCell()) {
					return;
				}
				auto* world = a_cell->GetRuntimeData().worldSpace;
				auto* ref = reinterpret_cast<RE::TESObjectREFR*>(reinterpret_cast<std::uintptr_t>(a_list) - kExtraListOffset);
				if (world && (ref->GetFormFlags() & kNeverLoads) == 0 && !PassesLargeRefCheck(ref)) {
					Release(&world->largeRefData, ref);
				}
			}

			static inline REL::Relocation<decltype(Thunk)> original;
		};

		// Filtered RNAM lists as last logged: world formID -> cell key -> {array address, count + ids}.
		struct CellSnapshot
		{
			const RE::FormID* array = nullptr;
			std::vector<RE::FormID> ids;
		};
		std::unordered_map<RE::FormID, std::unordered_map<std::uint32_t, CellSnapshot>> g_snapshot;
		bool g_hasSnapshot = false;
		constexpr std::uint32_t kMaxCellDetails = 8;
		constexpr std::uint32_t kMaxSlotDetails = 4;

		bool InFullList(const RE::BGSLargeRefData& a_data, const RE::CellID& a_cell, RE::FormID a_formID)
		{
			const auto it = a_data.cellFormIDMap.find(a_cell);
			if (it == a_data.cellFormIDMap.end() || !it->second) {
				return false;
			}
			for (std::uint32_t i = 1; i <= it->second[0]; ++i) {
				if (it->second[i] == a_formID) {
					return true;
				}
			}
			return false;
		}

		std::uint32_t CountZeros(const RE::FormID* a_ids, std::size_t a_count)
		{
			std::uint32_t zeros = 0;
			for (std::size_t i = 1; i <= a_count; ++i) {
				zeros += a_ids[i] == 0 ? 1 : 0;
			}
			return zeros;
		}

		// Logs every filtered-list change since the last snapshot, then takes a new one.
		void DiffAndSnapshot(std::string_view a_reason, RE::TESDataHandler* a_dataHandler)
		{
			std::unordered_map<RE::FormID, std::unordered_map<std::uint32_t, CellSnapshot>> current;
			std::uint32_t changedWorlds = 0;
			for (auto* world : a_dataHandler->GetFormArray<RE::TESWorldSpace>()) {
				if (!world) {
					continue;
				}
				const auto& data = world->largeRefData;
				auto& cells = current[world->GetFormID()];
				for (const auto& entry : data.cellFormIDMapFiltered) {
					if (!entry.second) {
						continue;
					}
					auto& snap = cells[std::bit_cast<std::uint32_t>(entry.first)];
					snap.array = entry.second;
					snap.ids.assign(entry.second, entry.second + entry.second[0] + 1);
				}
				if (!g_hasSnapshot) {
					continue;
				}

				const auto oldWorld = g_snapshot.find(world->GetFormID());
				const auto* oldCells = oldWorld != g_snapshot.end() ? &oldWorld->second : nullptr;
				std::uint32_t added = 0, removed = 0, moved = 0, recounted = 0, changedCells = 0;
				std::uint32_t zerosFilled = 0, zerosMade = 0, replaced = 0, notInFull = 0, details = 0;
				std::vector<std::string> lines;
				for (const auto& [key, now] : cells) {
					if (!oldCells) {
						++added;
						continue;
					}
					const auto old = oldCells->find(key);
					if (old == oldCells->end()) {
						++added;
						continue;
					}
					const auto& before = old->second;
					const bool arrayMoved = before.array != now.array;
					const bool countChanged = before.ids[0] != now.ids[0];
					const auto common = std::min(before.ids.size(), now.ids.size());
					std::string slots;
					std::uint32_t slotChanges = 0;
					for (std::size_t i = 1; i < common; ++i) {
						if (before.ids[i] == now.ids[i]) {
							continue;
						}
						++slotChanges;
						const auto cell = std::bit_cast<RE::CellID>(key);
						const bool inFull = now.ids[i] != 0 && InFullList(data, cell, now.ids[i]);
						if (before.ids[i] == 0) {
							++zerosFilled;
						} else if (now.ids[i] == 0) {
							++zerosMade;
						} else {
							++replaced;
						}
						if (now.ids[i] != 0 && !inFull) {
							++notInFull;
						}
						if (slotChanges <= kMaxSlotDetails) {
							slots += std::format(" [{}] {:08X}->{:08X}{}", i, before.ids[i], now.ids[i],
								now.ids[i] == 0 ? "" : (inFull ? " (in full list)" : " (NOT in full list)"));
						}
					}
					if (!arrayMoved && !countChanged && slotChanges == 0) {
						continue;
					}
					++changedCells;
					moved += arrayMoved ? 1 : 0;
					recounted += countChanged ? 1 : 0;
					if (details++ < kMaxCellDetails) {
						const auto cell = std::bit_cast<RE::CellID>(key);
						lines.push_back(std::format("    cell ({}, {}): count {}->{}, zeros {}->{}, array {}{}{}", cell.x,
							cell.y, before.ids[0], now.ids[0], CountZeros(before.ids.data(), before.ids.size() - 1),
							CountZeros(now.ids.data(), now.ids.size() - 1), arrayMoved ? "moved" : "same", slots.empty() ? "" : ", slots:",
							slots));
					}
				}
				if (oldCells) {
					for (const auto& [key, before] : *oldCells) {
						removed += cells.contains(key) ? 0 : 1;
					}
				}
				if (!changedCells && !added && !removed) {
					continue;
				}
				++changedWorlds;
				logger::info("[largeref:diff] {}: worldspace {:08X} '{}': {} cells changed ({} arrays moved, {} counts "
							 "changed), {} added, {} removed; slots: {} zeros filled, {} zeroed, {} replaced, {} new ids "
							 "not in the full list",
					a_reason, world->GetFormID(), world->GetFullName(), changedCells, moved, recounted, added, removed,
					zerosFilled, zerosMade, replaced, notInFull);
				for (const auto& line : lines) {
					logger::info("{}", line);
				}
			}
			if (g_hasSnapshot && !changedWorlds) {
				logger::info("[largeref:diff] {}: no filtered RNAM list changed", a_reason);
			}
			g_snapshot = std::move(current);
			g_hasSnapshot = true;
		}

		void InstallCountFix()
		{
			if (!Settings::Get().enableLargeRefCountFix) {
				return;
			}
			if (REL::Module::IsVR()) {
				logger::info("[largeref] cell count fix is not available on Skyrim VR; not installed");
				return;
			}

			const auto base = REL::Module::get().base();
			const std::size_t storesPerCall = REL::Module::IsAE() ? 1 : 2;
			const auto storeCellState = kStoreCellStateID.address();
			const auto release3D = kRelease3DID.address();
			const auto storeSites = CallsTo(kPromoteCellID.address(), REL::Relocate(0x440, 0x3C0), storeCellState);
			const auto ownerSites = CallsTo(kTaskFinishID.address(), kTaskFinishScan, kSetOwnerCellID.address());
			const auto reAddCalls = CallsIn(kReAddID.address(), kReAddScan);
			const bool checkOk = !reAddCalls.empty() &&
			                     (CallTarget(reAddCalls[0]) == kIsLargeRefID.address() || !InModule(CallTarget(reAddCalls[0])));
			const bool releaseOk = CallsTo(release3D, REL::Relocate(0x190, 0x130), storeCellState).size() == storesPerCall;
			const bool storeOk = storeSites.size() == storesPerCall;
			const bool ownerOk = ownerSites.size() == 1;
			if (!storeOk || !ownerOk || !checkOk || !releaseOk) {
				logger::warn("[largeref] cell count functions not recognised (store {}, owner {}, check {}, release {}); "
							 "cell count fix not installed",
					storeOk, ownerOk, checkOk, releaseOk);
				return;
			}

			g_largeRefCheckSite = reAddCalls[0];
			g_release3D = reinterpret_cast<Release3D_t*>(release3D);
			auto& trampoline = SKSE::GetTrampoline();
			for (const auto site : storeSites) {
				if (REL::Module::IsAE()) {
					StoreCellState::original = trampoline.write_call<5>(site, StoreCellState::Thunk);
				} else {
					TryStoreCellState::original = trampoline.write_call<5>(site, TryStoreCellState::Thunk);
				}
			}
			SetTaskOwnerCell::original = trampoline.write_call<5>(ownerSites[0], SetTaskOwnerCell::Thunk);
			g_countInstalled = true;
			logger::info("[largeref] cell count fix installed: store at {:#x}, task owner at {:#x}, check at {:#x}",
				storeSites[0] - base, ownerSites[0] - base, g_largeRefCheckSite - base);
		}
	}

	void Install()
	{
		if (Settings::Get().enableLargeRefFix) {
			const auto base = REL::Module::get().base();
			const auto remove = kRemoveID.address();
			const auto demoteSites = CallsTo(kReleaseCellID.address(), kReleaseCellScan, kDemoteID.address());
			if (IsRemoveShape(remove) && demoteSites.size() == 1) {
				auto& trampoline = SKSE::GetTrampoline();
				trampoline.write_branch<5>(remove, RemoveFromFullMap);
				DemoteReference::original = trampoline.write_call<5>(demoteSites[0], DemoteReference::Thunk);
				g_installed = true;
				logger::info("[largeref] RNAM fix installed: engine remove at {:#x} replaced, demote call at {:#x} hooked",
					remove - base, demoteSites[0] - base);
			} else {
				logger::warn("[largeref] engine remove at {:#x} or its demote calls ({}) are not the expected code (other "
							 "runtime or already hooked?); RNAM fix not installed",
					remove - base, demoteSites.size());
			}
		}
		InstallCountFix();
	}

	void LogState(std::string_view a_reason)
	{
		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		if (!dataHandler) {
			return;
		}

		std::uint32_t worlds = 0;
		std::uint32_t cells = 0;
		std::uint32_t zeros = 0;
		for (auto* world : dataHandler->GetFormArray<RE::TESWorldSpace>()) {
			if (!world) {
				continue;
			}
			std::uint32_t worldZeros = 0;
			for (const auto& entry : world->largeRefData.cellFormIDMapFiltered) {
				const auto* ids = entry.second;
				if (!ids) {
					continue;
				}
				for (std::uint32_t i = 1; i <= ids[0]; ++i) {
					worldZeros += ids[i] == 0 ? 1 : 0;
				}
				++cells;
			}
			if (worldZeros) {
				++worlds;
				zeros += worldZeros;
			}
		}

		logger::info("[largeref] {}: RNAM fix {}, count fix {}, {} non-ESM-overwritten large refs kept, "
					 "{} stuck refs released from cell counts, {} zero formIDs in filtered RNAM ({} cells, {} "
					 "worldspaces affected)",
			a_reason, g_installed ? "on" : "off", g_countInstalled ? "on" : "off",
			g_kept.load(std::memory_order_relaxed), g_released.load(std::memory_order_relaxed), zeros, cells,
			worlds);

		if (Settings::Get().logDiagnostics) {
			DiffAndSnapshot(a_reason, dataHandler);
		}
	}
}
