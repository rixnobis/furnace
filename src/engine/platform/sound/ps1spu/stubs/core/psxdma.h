// Stands in for pcsx-redux core/psxdma.h: there is no DMA controller here, so a DMA4 never
// waits between blocks and dma4Resume() has nothing to resume.
#pragma once
inline void dma4Resume() {}
