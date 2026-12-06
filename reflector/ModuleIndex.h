#pragma once

// ModuleIndex -- a module's slot in tcd's per-module arrays, locks and maps
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstdint>

// Up to 64 modules, and one slot for a key or packet of no module
constexpr int kMaxModules = 64;
constexpr int kModuleSlots = kMaxModules + 1;
constexpr int kModuleOther = kMaxModules;

struct SModuleSlotTable
{
	uint8_t slot[256];
	constexpr SModuleSlotTable() : slot()
	{
		for (int i = 0; i < 256; i++)
			slot[i] = (i >= 'A' && i <= 'Z') ? uint8_t(i - 'A') : uint8_t(kModuleOther);
	}
};

// The slot of a module code: 0-25 for A-Z, kModuleOther for anything else until
// SetModuleSlot assigns it (tcd gives the internal codes 0x80 + slot of several
// reflectors their slots, once at start, before any thread runs)
inline SModuleSlotTable g_ModuleSlotTable;
inline uint8_t (&g_ModuleSlotOf)[256] = g_ModuleSlotTable.slot;

inline int ModuleSlot(char module) { return g_ModuleSlotOf[uint8_t(module)]; }
// of a stream key (CTranscoderPacket::GetStreamKey: the module in bits 16-23)
inline int ModuleSlotOfKey(uint32_t key) { return ModuleSlot(char((key >> 16) & 0xffu)); }
inline void SetModuleSlot(char code, int slot) { g_ModuleSlotOf[uint8_t(code)] = uint8_t(slot); }
