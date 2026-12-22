/**
 * Furnace Tracker - multi-system chiptune tracker
 * Copyright (C) 2021-2026 tildearrow and contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef _PS1_H
#define _PS1_H

#include "../dispatch.h"
#include "../macroInt.h"
#include "sound/ps1spu/bridge.h"

// the noise clock the platform starts with after a reset (SPUCNT bits 13-8)
#define PS1_NOISE_DEFAULT 0x20

// Special macro (ex1, PS1_SPECIAL_* bits) as the exports see it: the bits a note can ever
// have (OR over the values), whether they stay the same for the whole note (no macro, or one
// value with no delay, or every value equal), and the bits from the first macro tick.
// a sequence is read from its values; an ADSR or LFO macro holds generator parameters in
// val[], so it is run through the macro interpreter for a held note instead.
static inline void ps1SpecialTrace(const DivInstrument* ins, int& any, int& first, bool& same) {
  const DivInstrumentMacro& m=ins->std.ex1Macro;
  any=0; first=0; same=true;
  if (m.len==0) return;
  if (((m.open>>1)&3)==0) {
    // the first value plays on the note's first tick; a macro delay only holds it longer
    first=m.val[0]&7;
    for (int i=0; i<m.len; i++) {
      any|=m.val[i]&7;
      if ((m.val[i]&7)!=first) same=false;
    }
    return;
  }
  DivInstrumentMacro src=m;
  DivMacroStruct st(DIV_MACRO_EX1);
  st.init();
  st.prepare(src,NULL);
  bool seen=false;
  for (int t=0; t<1024 && st.has; t++) {
    st.doMacro(src,false,true);
    if (!st.had) continue;
    int v=st.val&7;
    if (!seen) {
      first=v;
      seen=true;
    } else if (v!=first) {
      same=false;
    }
    any|=v;
  }
}
static inline int ps1SpecialAny(const DivInstrument* ins) {
  int any, first;
  bool same;
  ps1SpecialTrace(ins,any,first,same);
  return any;
}
static inline int ps1SpecialFirst(const DivInstrument* ins) {
  int any, first;
  bool same;
  ps1SpecialTrace(ins,any,first,same);
  return first;
}
static inline bool ps1SpecialStatic(const DivInstrument* ins) {
  int any, first;
  bool same;
  ps1SpecialTrace(ins,any,first,same);
  return same;
}

// whether an instrument uses the volume sweep (the exports cannot carry it): a sweep on a side
// or a Sweep L/R macro (ex2/ex3).
static inline bool ps1SweepUsed(const DivInstrument* ins) {
  if (ins->type==DIV_INS_PS1 && (ins->ps1.sweepL || ins->ps1.sweepR)) return true;
  return ins->std.ex2Macro.len>0 || ins->std.ex3Macro.len>0;
}

// Sony PlayStation SPU, emulated by the pcsx-redux core (sound/ps1spu).
// note on/off with samples, per-instrument ADSR, volume, panning, the per-voice
// reverb/noise/pitch-mod enable bits (Special macro), reverb presets (system flags) and the
// noise clock (1Dxx, Noise Freq macro).
class DivPlatformPS1: public DivDispatch {
  struct Channel: public SharedChannel {
    int sample;
    bool volumeChanged;
    unsigned char panL, panR;
    unsigned short adsr1, adsr2;
    bool reverb, noise, pitchMod, useEnv, specialChanged;
    // sweep words (0x8000|...) the instrument starts at key-on (0 = side off) and their fixed start levels (0-127)
    unsigned short keyOnSweep[2];
    unsigned char sweepStart[2];
    // sweep words from effects 20xx-23xx and the Sweep macros, written on the next tick (0 = none)
    unsigned short sweepPending[2];
    // noise/reverb/pitch mod as last set by 11xx/12xx/13xx (PS1_SPECIAL_* bits): every note starts
    // from it. fxSet marks the bits an effect wrote since the last tick, which win over the Special
    // macro on that tick (an effect on a note's row beats the macro's first step).
    unsigned char fxSpecial, fxSet;
    // the note the sample map plays for a slide or legato target. a raw frequency is not mapped.
    int mapNote(int n) const {
      return (n&DIV_NOTE_RAW_FLAG)?n:(n+sampleNoteDelta);
    }
    Channel(bool linear=true):
      SharedChannel(127,linear),
      sample(-1),
      volumeChanged(false),
      panL(255),
      panR(255),
      adsr1(0x000f),
      adsr2(0x0008),
      reverb(false),
      noise(false),
      pitchMod(false),
      useEnv(true),
      specialChanged(false),
      fxSpecial(0),
      fxSet(0) {
      keyOnSweep[0]=keyOnSweep[1]=0;
      sweepStart[0]=sweepStart[1]=0;
      sweepPending[0]=sweepPending[1]=0;
    }
  };
  Channel chan[24];
  DivDispatchOscBuffer* oscBuf[24];
  // per-voice output of the last acquire, for the oscilloscope (24 x oscLen)
  std::vector<short> oscData;
  bool isMuted[24];
  DivPitchTableManager samplePitchTable;

  PS1SPUBridge* spu;

  unsigned char* sampleMem;
  size_t sampleMemLen;
  unsigned int* sampleOff;
  bool* sampleLoaded;
  DivMemoryComposition memCompo;
  unsigned short regPool[256];
  // per-voice enable bits (bit n = voice n), as last written to PMON/NON/EON.
  unsigned int pmonMask, nonMask, eonMask;
  // system flags: reverb preset (index into the psx-spx preset table, 0 = off,
  // REVERB_CUSTOM = registers edited), the reverb output volume (vLOUT/vROUT = vol<<8,
  // -128..127), and the resolved register set (see reverbResolve).
  int reverbPreset;
  int reverbVolL, reverbVolR;
  unsigned short rvbRegs[32];
  unsigned int rvbBase, rvbRequired;
  int rvbWarn;
  // samples that did not fit below the work area in the last renderSamples.
  int rvbSamplesDropped;
  // SPUCNT bits 13-8: noise clock (shift<<2 | step).
  unsigned char noiseFreq;
  // sound RAM: the core's own 512 KB, or a block shared with other cores (the PS2 system).
  // ramTop is one past the end of this core's reverb work area, which sits right below it;
  // sampleTop, when not 0, is where samples must stop (below every sharing core's work area).
  // sampleOwner, when set, is the core that places and uploads the samples; this one plays
  // them from the same RAM.
  unsigned short* sharedRam;
  unsigned int ramSize, ramTop, sampleTop;
  DivPlatformPS1* sampleOwner;

  friend void putDispatchChip(void*,int);
  friend void putDispatchChan(void*,int,int);

  void spuWrite(unsigned int addr, unsigned short val);
  void voiceWrite(int ch, unsigned int reg, unsigned short val);
  void uploadSamples();
  void writeMask(unsigned int regLo, unsigned int& mask, int ch, bool on, bool force=false);
  void writeSpecial(int ch);
  void writeCtrl();
  void writeReverb();
  unsigned int reverbBase();
  unsigned int samplesEnd();
  public:
    // a release (not a hard note off) as the platform saw it, with the envelope mode latched at
    // the note-on it ends. Set by the xmplayer export while it plays the song through.
    struct ReleaseEvent {
      int chan, order, row;
      bool useEnv;
    };
    std::vector<ReleaseEvent>* releaseLog=NULL;
    void acquire(short** buf, size_t len);
    int dispatch(DivCommand c);
    SharedChannel* getChanState(int chan);
    void getPaired(int ch, std::vector<DivChannelPair>& ret);
    DivChannelModeHints getModeHints(int ch);
    DivMacroInt* getChanMacroInt(int ch);
    DivDispatchOscBuffer* getOscBuffer(int chan);
    unsigned char* getRegisterPool();
    int getRegisterPoolSize();
    int getRegisterPoolDepth();
    void reset();
    void forceIns();
    void tick(bool sysTick=true);
    void muteChannel(int ch, bool mute);
    int getOutputCount();
    void notifyInsChange(int ins);
    void notifyInsDeletion(void* ins);
    void notifyPitchTable(int sample=-1);
    unsigned int getMaxFreq(int ch);
    void setFlags(const DivConfig& flags);
    void poke(unsigned int addr, unsigned short val);
    void poke(std::vector<DivRegWrite>& wlist);
    const void* getSampleMem(int index=0);
    size_t getSampleMemCapacity(int index=0);
    size_t getSampleMemUsage(int index=0);
    bool isSampleLoaded(int index, int sample);
    bool hasSamplePtrHeader(int index=0);
    const DivMemoryComposition* getMemCompo(int index);
    void renderSamples(int chipID);
    int init(DivEngine* parent, int channels, int sugRate, const DivConfig& flags);
    void quit();
    static const int REVERB_PRESETS=10;
    // "reverbPreset" value once any reverb register has been edited (reverb on).
    static const int REVERB_CUSTOM=10;
    // reverbResolve warnings
    enum {
      REVERB_WARN_CLAMPED=1, // base + required size ran past the end of SPU RAM: base lowered
      REVERB_WARN_LOW=2,     // base was inside the capture buffers: raised to the sample area
      REVERB_WARN_ALIAS=4    // the required size does not fit above the capture buffers at all
    };
    struct ReverbSetup {
      int preset;
      unsigned short regs[32];
      // work area start in bytes (multiple of 8), bytes the registers address (derived),
      // REVERB_WARN_* bits. Off: base=RAM_SIZE, required=0.
      unsigned int base, required;
      int warn;
    };
    // preset name, in flag order ("reverbPreset" 0..REVERB_PRESETS-1, REVERB_CUSTOM)
    static const char* reverbPresetName(int preset);
    // work area size in bytes of a preset as listed by psx-spx (0 for off)
    static unsigned int reverbSize(int preset);
    // psx-spx register name (index 0..31 = 1F801DC0h..1F801DFEh); flag key is "rvb_"+name
    static const char* reverbRegName(int reg);
    // readable label and psx-spx description of the same register
    static const char* reverbRegLabel(int reg);
    static const char* reverbRegDoc(int reg);
    static unsigned short reverbPresetReg(int preset, int reg);
    // whether register reg is an address (dAPF/m*/d*, 8-byte units) rather than a volume
    static bool reverbRegIsAddr(int reg);
    // bytes of work area the address registers reach (see ps1.cpp)
    static unsigned int reverbRequired(const unsigned short* regs);
    // flags -> register set, base and warnings (the loading rule, see ps1.cpp)
    static void reverbResolve(const DivConfig& flags, ReverbSetup& s);
    void toggleRegisterDump(bool enable);
    // SPU RAM byte address where renderSamples starts placing samples (after the capture buffers)
    unsigned int getSampleBase();
    // SPU RAM byte address of the reverb work area (RAM_SIZE when reverb is off)
    unsigned int getReverbBase();
    int reverbWarnings() { return rvbWarn; }
    // run on bytes of sound RAM at mem, shared with other cores, instead of an own 512 KB
    // (before init). with owner set, the samples are owner's: renderSamples takes its layout.
    void shareRAM(unsigned short* mem, unsigned int bytes, DivPlatformPS1* owner);
    // this core's reverb work area ends at top (exclusive); samples stop at samplesTop (0: at
    // the work area). takes effect at the next setFlags/reset and renderSamples.
    void setRamLayout(unsigned int top, unsigned int samplesTop);
    // bytes of work area the flags give a core (0 with reverb off)
    static unsigned int reverbAreaSize(const DivConfig& flags);
    int reverbSamplesDropped() { return rvbSamplesDropped; }
    DivPlatformPS1();
    ~DivPlatformPS1();
};

#endif
