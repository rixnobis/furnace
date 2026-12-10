// Ours. PS2 SPU2 as two PS1 SPU cores (24 voices each) at 48 kHz, for composing and
// rendering inside Furnace. Channels 0-23 are core 0, 24-47 core 1. Output is the two cores
// summed: on a real SPU2 that is core 1's external input at full volume, routed to its dry
// path and not to its reverb. The cores share one 2 MB sample RAM, as on the real chip: core
// 0's reverb work area is at its top, core 1's right below it, and the samples below both.
// There are no ADMA/streaming voices.
#ifndef _PS2_H
#define _PS2_H

#include "ps1.h"

class DivPlatformPS2: public DivDispatch {
  DivPlatformPS1 core[2];
  DivConfig coreFlags;
  short* tmp[2][2];
  size_t tmpLen;
  // the shared sound RAM (RAM_SIZE bytes)
  unsigned short* ram;

  DivPlatformPS1& of(int ch) { return core[ch>=24?1:0]; }
  static int local(int ch) { return ch%24; }
  void makeCoreFlags(const DivConfig& flags);
  void layoutRam();

  public:
    static const int CORE_CLOCK=48000*768;
    // SPU2 sound RAM, shared by both cores
    static const unsigned int RAM_SIZE=2*1024*1024;
    void acquire(short** buf, size_t len);
    int dispatch(DivCommand c);
    SharedChannel* getChanState(int ch);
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
    void toggleRegisterDump(bool enable);
    // register writes: addresses are a PS1 SPU address (0xc00-0xdff) for core 0, the same
    // with 0x1000 added for core 1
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
    DivPlatformPS1& getCore(int i) { return core[i&1]; }
    // the sound RAM both cores play from
    const void* getSharedRam() { return ram; }
    DivPlatformPS2();
    ~DivPlatformPS2();
};

#endif
