// Ours. See ps2.h.
#include "ps2.h"
#include "../engine.h"

void DivPlatformPS2::makeCoreFlags(const DivConfig& flags) {
  coreFlags=flags;
  // the PS2 runs its SPU2 at 48 kHz, where pitch 0x1000 plays a sample at 48000 Hz
  if (flags.getInt("customClock",0)<=0) coreFlags.set("customClock",CORE_CLOCK);
}

// both cores get the same reverb flags, so the same work area size: core 0's at the top of
// the RAM, core 1's below it, samples (placed by core 0) below both.
void DivPlatformPS2::layoutRam() {
  unsigned int area=DivPlatformPS1::reverbAreaSize(coreFlags);
  core[0].setRamLayout(RAM_SIZE,RAM_SIZE-2*area);
  core[1].setRamLayout(RAM_SIZE-area,0);
}

void DivPlatformPS2::acquire(short** buf, size_t len) {
  if (len>tmpLen) {
    for (int i=0; i<2; i++) for (int j=0; j<2; j++) {
      delete[] tmp[i][j];
      tmp[i][j]=new short[len];
    }
    tmpLen=len;
  }
  for (int i=0; i<2; i++) core[i].acquire(tmp[i],len);
  for (int j=0; j<2; j++) {
    for (size_t h=0; h<len; h++) {
      int s=(int)tmp[0][j][h]+(int)tmp[1][j][h];
      buf[j][h]=(short)CLAMP(s,-32768,32767);
    }
  }
}

int DivPlatformPS2::dispatch(DivCommand c) {
  DivPlatformPS1& p=of(c.chan);
  c.chan=local(c.chan);
  return p.dispatch(c);
}

SharedChannel* DivPlatformPS2::getChanState(int ch) {
  return of(ch).getChanState(local(ch));
}

DivChannelModeHints DivPlatformPS2::getModeHints(int ch) {
  return of(ch).getModeHints(local(ch));
}

DivMacroInt* DivPlatformPS2::getChanMacroInt(int ch) {
  return of(ch).getChanMacroInt(local(ch));
}

DivDispatchOscBuffer* DivPlatformPS2::getOscBuffer(int ch) {
  return of(ch).getOscBuffer(local(ch));
}

// the register view shows core 0
unsigned char* DivPlatformPS2::getRegisterPool() {
  return core[0].getRegisterPool();
}

int DivPlatformPS2::getRegisterPoolSize() {
  return core[0].getRegisterPoolSize();
}

int DivPlatformPS2::getRegisterPoolDepth() {
  return core[0].getRegisterPoolDepth();
}

void DivPlatformPS2::reset() {
  for (int i=0; i<2; i++) core[i].reset();
}

void DivPlatformPS2::forceIns() {
  for (int i=0; i<2; i++) core[i].forceIns();
}

void DivPlatformPS2::tick(bool sysTick) {
  for (int i=0; i<2; i++) core[i].tick(sysTick);
}

void DivPlatformPS2::muteChannel(int ch, bool mute) {
  of(ch).muteChannel(local(ch),mute);
}

int DivPlatformPS2::getOutputCount() {
  return 2;
}

void DivPlatformPS2::notifyInsChange(int ins) {
  for (int i=0; i<2; i++) core[i].notifyInsChange(ins);
}

void DivPlatformPS2::notifyInsDeletion(void* ins) {
  for (int i=0; i<2; i++) core[i].notifyInsDeletion(ins);
}

void DivPlatformPS2::notifyPitchTable(int sample) {
  for (int i=0; i<2; i++) core[i].notifyPitchTable(sample);
}

unsigned int DivPlatformPS2::getMaxFreq(int ch) {
  return of(ch).getMaxFreq(local(ch));
}

void DivPlatformPS2::setFlags(const DivConfig& flags) {
  makeCoreFlags(flags);
  layoutRam();
  for (int i=0; i<2; i++) core[i].setFlags(coreFlags);
  chipClock=core[0].chipClock;
  rate=core[0].rate;
}

void DivPlatformPS2::toggleRegisterDump(bool enable) {
  DivDispatch::toggleRegisterDump(enable);
  for (int i=0; i<2; i++) core[i].toggleRegisterDump(enable);
}

void DivPlatformPS2::poke(unsigned int addr, unsigned short val) {
  core[(addr>>12)&1].poke(addr&0xfff,val);
}

void DivPlatformPS2::poke(std::vector<DivRegWrite>& wlist) {
  for (DivRegWrite& i: wlist) poke(i.addr,i.val);
}

// core 0 places the samples in the shared RAM (its view lists both work areas)
const void* DivPlatformPS2::getSampleMem(int index) {
  return core[0].getSampleMem(index);
}

size_t DivPlatformPS2::getSampleMemCapacity(int index) {
  return core[0].getSampleMemCapacity(index);
}

size_t DivPlatformPS2::getSampleMemUsage(int index) {
  return core[0].getSampleMemUsage(index);
}

bool DivPlatformPS2::isSampleLoaded(int index, int sample) {
  return core[0].isSampleLoaded(index,sample) && core[1].isSampleLoaded(index,sample);
}

bool DivPlatformPS2::hasSamplePtrHeader(int index) {
  return core[0].hasSamplePtrHeader(index);
}

const DivMemoryComposition* DivPlatformPS2::getMemCompo(int index) {
  return core[0].getMemCompo(index);
}

void DivPlatformPS2::renderSamples(int chipID) {
  for (int i=0; i<2; i++) core[i].renderSamples(chipID);
}

int DivPlatformPS2::init(DivEngine* p, int channels, int sugRate, const DivConfig& flags) {
  parent=p;
  makeCoreFlags(flags);
  ram=new unsigned short[RAM_SIZE/2];
  memset(ram,0,RAM_SIZE);
  core[0].shareRAM(ram,RAM_SIZE,NULL);
  core[1].shareRAM(ram,RAM_SIZE,&core[0]);
  layoutRam();
  for (int i=0; i<2; i++) core[i].init(p,24,sugRate,coreFlags);
  chipClock=core[0].chipClock;
  rate=core[0].rate;
  return 48;
}

void DivPlatformPS2::quit() {
  for (int i=0; i<2; i++) core[i].quit();
  delete[] ram;
  ram=NULL;
  for (int i=0; i<2; i++) for (int j=0; j<2; j++) {
    delete[] tmp[i][j];
    tmp[i][j]=NULL;
  }
  tmpLen=0;
}

DivPlatformPS2::DivPlatformPS2():
  DivDispatch(),
  tmpLen(0),
  ram(NULL) {
  for (int i=0; i<2; i++) for (int j=0; j<2; j++) tmp[i][j]=NULL;
}

DivPlatformPS2::~DivPlatformPS2() {
}
