// Ours. Definitions for the SPU impl members whose upstream files are not vendored:
// freeze.cc (save states), debug.cc and cfg.cc (ImGui windows). None is used by Furnace.
#include "spu/interface.h"

void PCSX::SPU::impl::save(SaveStates::SPU &) {}
void PCSX::SPU::impl::load(const SaveStates::SPU &) {}
// Redux builds reset() on the save state machinery (freeze.cc); the bridge never calls it.
void PCSX::SPU::impl::reset() {}
void PCSX::SPU::impl::debug() {}
void PCSX::SPU::impl::drawScopes() {}
// The scope rings are read by the bridge (voice output for Furnace's oscilloscope), so this
// one is real: same body as debug.cc's.
void PCSX::SPU::impl::clearScopeChunk(int n) {
    for (int ns = 0; ns < n; ns++) {
        const unsigned index = (m_mixPos + ns) & (kScopeSamples - 1);
        for (auto &tap : m_scope) {
            for (auto &ring : tap) ring[index].store(0, std::memory_order_relaxed);
        }
    }
}
bool PCSX::SPU::impl::configure() { return false; }
