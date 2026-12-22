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

#include "ps1.h"
#include "../engine.h"
#include "furIcons.h"
#include <math.h>

// the SPU pitch register is a 4.12 step at 44.1 kHz: 0x1000 plays a sample at 44100 Hz.
#define CHIP_FREQBASE 4096
// the hardware clips any step above 0x4000 to 0x4000 (176.4 kHz).
#define PS1_MAX_PITCH 0x4000

// SPU RAM 0x00000-0x00fff holds the CD and voice 1/3 capture buffers, written by the
// hardware all the time. samples go after them.
#define PS1_SAMPLE_BASE 0x1000

// voice registers: 0x1F801C00 + voice*16
#define PS1_VOL_L 0x0
#define PS1_VOL_R 0x2
#define PS1_PITCH 0x4
#define PS1_START 0x6
#define PS1_ADSR1 0x8
#define PS1_ADSR2 0xa
#define PS1_REPEAT 0xe
// global registers
#define PS1_KON_LO 0xd88
#define PS1_KON_HI 0xd8a
#define PS1_KOFF_LO 0xd8c
#define PS1_KOFF_HI 0xd8e
#define PS1_PMON_LO 0xd90
#define PS1_NON_LO 0xd94
#define PS1_EON_LO 0xd98
// fixed (direct) volume mode: bit 15 must stay clear (it selects sweep mode).
#define PS1_VOL_MAX 0x3fff
// reverb: output volume, work area start (mBASE, in 8-byte units), preset block 0xdc0-0xdfe
#define PS1_EVOL_L 0xd84
#define PS1_EVOL_R 0xd86
#define PS1_MBASE 0xda2
#define PS1_SPUCNT 0xdaa
#define PS1_REVERB_REGS 0xdc0
// SPUCNT: SPU enable, unmute, reverb master enable (bit 7), noise clock in bits 13-8
#define PS1_SPUCNT_ON 0xc000
#define PS1_SPUCNT_REVERB 0x0080

// the standard reverb presets from psx-spx ("SPU Reverb Examples"): work area size in bytes,
// then 1F801DC0h..1F801DFEh (dAPF1 ... vRIN).
struct PS1ReverbPreset {
  const char* name;
  unsigned int size;
  unsigned short regs[32];
};

static const PS1ReverbPreset ps1ReverbPresets[DivPlatformPS1::REVERB_PRESETS]={
  {"Off", 0, {
    0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,
    0x0000,0x0000,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,
    0x0000,0x0000,0x0001,0x0001,0x0001,0x0001,0x0001,0x0001,
    0x0000,0x0000,0x0001,0x0001,0x0001,0x0001,0x0000,0x0000}},
  {"Room", 0x26c0, {
    0x007d,0x005b,0x6d80,0x54b8,0xbed0,0x0000,0x0000,0xba80,
    0x5800,0x5300,0x04d6,0x0333,0x03f0,0x0227,0x0374,0x01ef,
    0x0334,0x01b5,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,
    0x0000,0x0000,0x01b4,0x0136,0x00b8,0x005c,0x8000,0x8000}},
  {"Studio Small", 0x1f40, {
    0x0033,0x0025,0x70f0,0x4fa8,0xbce0,0x4410,0xc0f0,0x9c00,
    0x5280,0x4ec0,0x03e4,0x031b,0x03a4,0x02af,0x0372,0x0266,
    0x031c,0x025d,0x025c,0x018e,0x022f,0x0135,0x01d2,0x00b7,
    0x018f,0x00b5,0x00b4,0x0080,0x004c,0x0026,0x8000,0x8000}},
  {"Studio Medium", 0x4840, {
    0x00b1,0x007f,0x70f0,0x4fa8,0xbce0,0x4510,0xbef0,0xb4c0,
    0x5280,0x4ec0,0x0904,0x076b,0x0824,0x065f,0x07a2,0x0616,
    0x076c,0x05ed,0x05ec,0x042e,0x050f,0x0305,0x0462,0x02b7,
    0x042f,0x0265,0x0264,0x01b2,0x0100,0x0080,0x8000,0x8000}},
  {"Studio Large", 0x6fe0, {
    0x00e3,0x00a9,0x6f60,0x4fa8,0xbce0,0x4510,0xbef0,0xa680,
    0x5680,0x52c0,0x0dfb,0x0b58,0x0d09,0x0a3c,0x0bd9,0x0973,
    0x0b59,0x08da,0x08d9,0x05e9,0x07ec,0x04b0,0x06ef,0x03d2,
    0x05ea,0x031d,0x031c,0x0238,0x0154,0x00aa,0x8000,0x8000}},
  {"Hall", 0xade0, {
    0x01a5,0x0139,0x6000,0x5000,0x4c00,0xb800,0xbc00,0xc000,
    0x6000,0x5c00,0x15ba,0x11bb,0x14c2,0x10bd,0x11bc,0x0dc1,
    0x11c0,0x0dc3,0x0dc0,0x09c1,0x0bc4,0x07c1,0x0a00,0x06cd,
    0x09c2,0x05c1,0x05c0,0x041a,0x0274,0x013a,0x8000,0x8000}},
  {"Half Echo", 0x3c00, {
    0x0017,0x0013,0x70f0,0x4fa8,0xbce0,0x4510,0xbef0,0x8500,
    0x5f80,0x54c0,0x0371,0x02af,0x02e5,0x01df,0x02b0,0x01d7,
    0x0358,0x026a,0x01d6,0x011e,0x012d,0x00b1,0x011f,0x0059,
    0x01a0,0x00e3,0x0058,0x0040,0x0028,0x0014,0x8000,0x8000}},
  {"Space Echo", 0xf6c0, {
    0x033d,0x0231,0x7e00,0x5000,0xb400,0xb000,0x4c00,0xb000,
    0x6000,0x5400,0x1ed6,0x1a31,0x1d14,0x183b,0x1bc2,0x16b2,
    0x1a32,0x15ef,0x15ee,0x1055,0x1334,0x0f2d,0x11f6,0x0c5d,
    0x1056,0x0ae1,0x0ae0,0x07a2,0x0464,0x0232,0x8000,0x8000}},
  {"Chaos Echo", 0x18040, {
    0x0001,0x0001,0x7fff,0x7fff,0x0000,0x0000,0x0000,0x8100,
    0x0000,0x0000,0x1fff,0x0fff,0x1005,0x0005,0x0000,0x0000,
    0x1005,0x0005,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,
    0x0000,0x0000,0x1004,0x1002,0x0004,0x0002,0x8000,0x8000}},
  {"Delay", 0x18040, {
    0x0001,0x0001,0x7fff,0x7fff,0x0000,0x0000,0x0000,0x0000,
    0x0000,0x0000,0x1fff,0x0fff,0x1005,0x0005,0x0000,0x0000,
    0x1005,0x0005,0x0000,0x0000,0x0000,0x0000,0x0000,0x0000,
    0x0000,0x0000,0x1004,0x1002,0x0004,0x0002,0x8000,0x8000}},
};

// psx-spx names of 1F801DC0h..1F801DFEh; the system flag of register i is "rvb_"+name.
static const char* ps1ReverbRegNames[32]={
  "dAPF1","dAPF2","vIIR","vCOMB1","vCOMB2","vCOMB3","vCOMB4","vWALL",
  "vAPF1","vAPF2","mLSAME","mRSAME","mLCOMB1","mRCOMB1","mLCOMB2","mRCOMB2",
  "dLSAME","dRSAME","mLDIFF","mRDIFF","mLCOMB3","mRCOMB3","mLCOMB4","mRCOMB4",
  "dLDIFF","dRDIFF","mLAPF1","mRAPF1","mLAPF2","mRAPF2","vLIN","vRIN"
};
// register indices
enum {
  RVB_dAPF1=0, RVB_dAPF2=1,
  RVB_mLSAME=10, RVB_mRSAME=11,
  RVB_mLDIFF=18, RVB_mRDIFF=19,
  RVB_mLAPF1=26, RVB_mRAPF1=27, RVB_mLAPF2=28, RVB_mRAPF2=29,
  RVB_vLIN=30
};

// the work area is zero-filled before reverb starts; it can span all of SPU RAM above the
// capture buffers.
static const unsigned char ps1ReverbZero[PS1SPUBridge::RAM_SIZE]={};

const char* DivPlatformPS1::reverbPresetName(int preset) {
  if (preset==REVERB_CUSTOM) return "Custom";
  if (preset<0 || preset>=REVERB_PRESETS) return "?";
  return ps1ReverbPresets[preset].name;
}

unsigned int DivPlatformPS1::reverbSize(int preset) {
  if (preset<0 || preset>=REVERB_PRESETS) return 0;
  return ps1ReverbPresets[preset].size;
}

const char* DivPlatformPS1::reverbRegName(int reg) {
  if (reg<0 || reg>=32) return "?";
  return ps1ReverbRegNames[reg];
}

// readable labels for the same registers, from what each one does in the reverb formula
// (psx-spx "SPU Reverb Formula"): the m* addresses are written, the d* addresses read.
static const char* ps1ReverbRegLabels[32]={
  "All-pass 1 delay","All-pass 2 delay","Reflection filter","Comb 1 volume",
  "Comb 2 volume","Comb 3 volume","Comb 4 volume","Reflection volume",
  "All-pass 1 volume","All-pass 2 volume","Same-side write L","Same-side write R",
  "Comb 1 tap L","Comb 1 tap R","Comb 2 tap L","Comb 2 tap R",
  "Same-side read L","Same-side read R","Cross-side write L","Cross-side write R",
  "Comb 3 tap L","Comb 3 tap R","Comb 4 tap L","Comb 4 tap R",
  "Cross-side read L","Cross-side read R","All-pass 1 L","All-pass 1 R",
  "All-pass 2 L","All-pass 2 R","Input volume L","Input volume R"
};

// psx-spx's descriptions (the register table in "SPU Reverb Registers")
static const char* ps1ReverbRegDocs[32]={
  "Reverb APF Offset 1","Reverb APF Offset 2","Reverb Reflection Volume 1","Reverb Comb Volume 1",
  "Reverb Comb Volume 2","Reverb Comb Volume 3","Reverb Comb Volume 4","Reverb Reflection Volume 2",
  "Reverb APF Volume 1","Reverb APF Volume 2","Reverb Same Side Reflection Address 1 Left","Reverb Same Side Reflection Address 1 Right",
  "Reverb Comb Address 1 Left","Reverb Comb Address 1 Right","Reverb Comb Address 2 Left","Reverb Comb Address 2 Right",
  "Reverb Same Side Reflection Address 2 Left","Reverb Same Side Reflection Address 2 Right","Reverb Different Side Reflect Address 1 Left","Reverb Different Side Reflect Address 1 Right",
  "Reverb Comb Address 3 Left","Reverb Comb Address 3 Right","Reverb Comb Address 4 Left","Reverb Comb Address 4 Right",
  "Reverb Different Side Reflect Address 2 Left","Reverb Different Side Reflect Address 2 Right","Reverb APF Address 1 Left","Reverb APF Address 1 Right",
  "Reverb APF Address 2 Left","Reverb APF Address 2 Right","Reverb Input Volume Left","Reverb Input Volume Right"
};

const char* DivPlatformPS1::reverbRegLabel(int reg) {
  if (reg<0 || reg>=32) return "?";
  return ps1ReverbRegLabels[reg];
}

const char* DivPlatformPS1::reverbRegDoc(int reg) {
  if (reg<0 || reg>=32) return "?";
  return ps1ReverbRegDocs[reg];
}

unsigned short DivPlatformPS1::reverbPresetReg(int preset, int reg) {
  if (preset<0 || preset>=REVERB_PRESETS || reg<0 || reg>=32) return 0;
  return ps1ReverbPresets[preset].regs[reg];
}

// dAPF1/2 (displacements) and the 20 m*/d* registers from mLSAME (10) to mRAPF2 (29);
// the rest (vIIR..vAPF2, vLIN/vRIN) are volumes.
bool DivPlatformPS1::reverbRegIsAddr(int reg) {
  return reg==RVB_dAPF1 || reg==RVB_dAPF2 || (reg>=RVB_mLSAME && reg<=RVB_mRAPF2);
}

// Work area the registers need, in bytes. Addresses are in 8-byte units relative to the
// current buffer address (psx-spx "SPU Reverb Registers"; reverb.cc wrapOffset: offset*4
// 16-bit cells). Cells touched (psx-spx "SPU Reverb Formula"): [m] and [d] for all 20 m*/d*
// registers, [mSAME-2]/[mDIFF-2] (one cell below), and [mAPF-dAPF]. Reads past the area wrap
// back to its start, so the area must cover every touched cell without two of them landing
// on the same one: from min(0,lowest cell) to the highest cell plus its 2 bytes, rounded up to
// the 8-byte unit of mBASE.
unsigned int DivPlatformPS1::reverbRequired(const unsigned short* regs) {
  long long lo=0, hi=0;
  for (int i=RVB_mLSAME; i<=RVB_mRAPF2; i++) {
    long long a=(long long)regs[i]*8;
    if (a>hi) hi=a;
  }
  for (int i: {RVB_mLSAME,RVB_mRSAME,RVB_mLDIFF,RVB_mRDIFF}) {
    long long a=(long long)regs[i]*8-2;
    if (a<lo) lo=a;
  }
  for (int i=0; i<4; i++) {
    long long a=((long long)regs[RVB_mLAPF1+i]-(long long)regs[(i<2)?RVB_dAPF1:RVB_dAPF2])*8;
    if (a<lo) lo=a;
    if (a>hi) hi=a;
  }
  long long need=hi+2-lo;
  return (unsigned int)((need+7)&~7LL);
}

// Loading rule:
// - "reverbPreset": 0..9 (psx-spx table, 0 = off) or REVERB_CUSTOM (10, reverb on).
// - "rvb_<name>" (the 32 registers, raw 16-bit values): when present they win; when absent
//   the value comes from the preset's table entry (Custom: from the Off entry). Files from
//   before these flags therefore load exactly as the preset did.
// - "rvb_mBASE" (1F801DA2h, work area start / 8): when present it is used; when absent the
//   base is the psx-spx one for a table preset ((80000h-size)/8) and the derived one
//   ((80000h-required)/8) for Custom. Either way it is then checked against the derived size:
//   lowered if base+required runs past the end of SPU RAM, raised if it is inside the capture
//   buffers. The area always runs from base to the end of SPU RAM (the hardware wraps there).
void DivPlatformPS1::reverbResolve(const DivConfig& flags, ReverbSetup& s) {
  int preset=flags.getInt("reverbPreset",0);
  if (preset<0 || preset>REVERB_CUSTOM) preset=0;
  s.preset=preset;
  const PS1ReverbPreset& t=ps1ReverbPresets[(preset==REVERB_CUSTOM)?0:preset];
  for (int i=0; i<32; i++) {
    s.regs[i]=(unsigned short)(flags.getInt(String("rvb_")+ps1ReverbRegNames[i],t.regs[i])&0xffff);
  }
  s.required=reverbRequired(s.regs);
  s.warn=0;
  if (preset==0) {
    s.base=PS1SPUBridge::RAM_SIZE;
    s.required=0;
    return;
  }
  const long long ram=PS1SPUBridge::RAM_SIZE;
  long long defBase=(preset==REVERB_CUSTOM)?(ram-(long long)s.required):(ram-(long long)t.size);
  if (defBase<0) defBase=0;
  long long base=(long long)(flags.getInt("rvb_mBASE",(int)(defBase>>3))&0xffff)*8;
  if (base+(long long)s.required>ram) {
    base=ram-(long long)s.required;
    s.warn|=REVERB_WARN_CLAMPED;
  }
  if (base<PS1_SAMPLE_BASE) {
    base=PS1_SAMPLE_BASE;
    s.warn|=REVERB_WARN_LOW;
    if (base+(long long)s.required>ram) s.warn|=REVERB_WARN_ALIAS;
  }
  s.base=(unsigned int)base;
}

// the work area sits at the top of SPU RAM; samples must stay below this.
// with shared RAM the area keeps its size (RAM_SIZE-rvbBase, as on a PS1) and ends at ramTop.
unsigned int DivPlatformPS1::reverbBase() {
  return (reverbPreset>0)?(ramTop-(PS1SPUBridge::RAM_SIZE-rvbBase)):ramTop;
}

// where samples must stop
unsigned int DivPlatformPS1::samplesEnd() {
  return sampleTop?MIN(sampleTop,reverbBase()):reverbBase();
}

unsigned int DivPlatformPS1::reverbAreaSize(const DivConfig& flags) {
  ReverbSetup rs;
  reverbResolve(flags,rs);
  return (rs.preset>0)?(PS1SPUBridge::RAM_SIZE-rs.base):0;
}

void DivPlatformPS1::shareRAM(unsigned short* mem, unsigned int bytes, DivPlatformPS1* owner) {
  sharedRam=mem;
  ramSize=bytes;
  ramTop=bytes;
  sampleTop=0;
  sampleOwner=owner;
}

void DivPlatformPS1::setRamLayout(unsigned int top, unsigned int samplesTop) {
  ramTop=MIN(top,ramSize);
  sampleTop=samplesTop;
}

void DivPlatformPS1::writeCtrl() {
  spuWrite(PS1_SPUCNT,PS1_SPUCNT_ON|((noiseFreq&0x3f)<<8)|(reverbPreset>0?PS1_SPUCNT_REVERB:0));
}

// program the reverb unit from the resolved register set: master enable and output off, zero
// the work area, mBASE, the 32 registers, output volume, then master enable on.
// "Off" leaves mBASE at 0 (the core's reverb-off state) and the volumes at 0.
void DivPlatformPS1::writeReverb() {
  const bool on=reverbPreset>0;
  spuWrite(PS1_SPUCNT,PS1_SPUCNT_ON|((noiseFreq&0x3f)<<8));
  spuWrite(PS1_EVOL_L,0);
  spuWrite(PS1_EVOL_R,0);
  if (on && !skipRegisterWrites) {
    spu->writeRAM(reverbBase(),ps1ReverbZero,ramTop-reverbBase());
  }
  // past 512 KB (shared RAM) the base and the area's end go through the core's extra bits
  spu->setReverbEnd(ramTop);
  spu->setReverbBaseHigh(on?((reverbBase()>>3)>>16):0);
  spuWrite(PS1_MBASE,on?((reverbBase()>>3)&0xffff):0);
  for (int i=0; i<32; i++) {
    spuWrite(PS1_REVERB_REGS+i*2,rvbRegs[i]);
  }
  if (on) {
    spuWrite(PS1_EVOL_L,(unsigned short)(short)(reverbVolL*256));
    spuWrite(PS1_EVOL_R,(unsigned short)(short)(reverbVolR*256));
  }
  writeCtrl();
}

void DivPlatformPS1::spuWrite(unsigned int addr, unsigned short val) {
  if (skipRegisterWrites) return;
  addr&=0xfff;
  if (addr>=0xc00 && addr<0xe00) regPool[(addr-0xc00)>>1]=val;
  spu->writeReg(addr,val);
  // register dump (SPUDUMP export): byte offset relative to 1F801C00h, as the SPUDUMP
  // register write packet and the nugget spdplayer (spuBase[offset/2]) expect.
  if (dumpWrites && addr>=0xc00 && addr<0xe00) addWrite(addr-0xc00,val);
}

// on enable, log the global state reset() programmed before the dump began, so that a
// stream recorded from here on reproduces it: the voice enable masks, the reverb unit
// (mBASE, its 32 registers, output volume) and SPUCNT. voice registers are left out: every
// key-on writes them.
void DivPlatformPS1::toggleRegisterDump(bool enable) {
  DivDispatch::toggleRegisterDump(enable);
  if (!enable) return;
  auto logReg=[this](unsigned int addr) {
    addWrite(addr-0xc00,regPool[(addr-0xc00)>>1]);
  };
  for (unsigned int r: {PS1_PMON_LO,PS1_NON_LO,PS1_EON_LO}) {
    logReg(r);
    logReg(r+2);
  }
  logReg(PS1_MBASE);
  for (int i=0; i<32; i++) logReg(PS1_REVERB_REGS+i*2);
  logReg(PS1_EVOL_L);
  logReg(PS1_EVOL_R);
  logReg(PS1_SPUCNT);
}

unsigned int DivPlatformPS1::getSampleBase() {
  return PS1_SAMPLE_BASE;
}

unsigned int DivPlatformPS1::getReverbBase() {
  return reverbBase();
}

void DivPlatformPS1::voiceWrite(int ch, unsigned int reg, unsigned short val) {
  spuWrite(0xc00+(ch<<4)+reg,val);
}

// update bit ch of a 24-bit voice mask register pair (lo: voices 0-15, lo+2: voices 16-23).
void DivPlatformPS1::writeMask(unsigned int regLo, unsigned int& mask, int ch, bool on, bool force) {
  unsigned int newMask=on?(mask|(1U<<ch)):(mask&~(1U<<ch));
  if (newMask==mask && !force) return;
  mask=newMask;
  if (ch<16) {
    spuWrite(regLo,mask&0xffff);
  } else {
    spuWrite(regLo+2,(mask>>16)&0xff);
  }
}

// the channel's noise/reverb/pitch-mod state -> its NON/EON/PMON bits (only changed bits
// are written). voice 0 cannot be pitch-modulated (there is no voice before it).
void DivPlatformPS1::writeSpecial(int ch) {
  writeMask(PS1_PMON_LO,pmonMask,ch,chan[ch].pitchMod && ch>0);
  writeMask(PS1_NON_LO,nonMask,ch,chan[ch].noise);
  writeMask(PS1_EON_LO,eonMask,ch,chan[ch].reverb);
}

void DivPlatformPS1::acquire(short** buf, size_t len) {
  for (int i=0; i<24; i++) {
    oscBuf[i]->begin(len);
  }
  if (oscData.size()<len*24) oscData.resize(len*24);
  short* voices[24];
  for (int i=0; i<24; i++) {
    voices[i]=&oscData[i*len];
  }
  spu->render(buf[0],buf[1],len,voices);
  for (int i=0; i<24; i++) {
    for (size_t h=0; h<len; h++) {
      oscBuf[i]->putSample(h,voices[i][h]);
    }
    oscBuf[i]->end(len);
  }
}

// Sweep macro value (bit 8 exponential, bit 7 decrease, bits 0-6 rate) -> sweep register word
static unsigned short sweepMacroWord(int val) {
  return 0x8000|((val&0x100)?0x4000:0)|((val&0x80)?0x2000:0)|(val&0x7f);
}

void DivPlatformPS1::tick(bool sysTick) {
  for (int i=0; i<24; i++) {
    chan[i].std.next();
    if (chan[i].std.vol.had) {
      chan[i].outVol=VOL_SCALE_LINEAR(chan[i].vol&127,MIN(127,chan[i].std.vol.val),127);
      chan[i].volumeChanged=true;
    }
    if (NEW_ARP_STRAT) {
      chan[i].handleArp();
    } else if (chan[i].std.arp.had && !chan[i].rawFreq) {
      if (!chan[i].inPorta) {
        chan[i].baseFreq=chan[i].calcBaseFreq(parent->calcArp(chan[i].note,chan[i].std.arp.val));
      }
      chan[i].freqChanged=true;
    }
    if (chan[i].std.pitch.had) {
      if (chan[i].std.pitch.mode) {
        chan[i].pitch2+=chan[i].std.pitch.val;
        CLAMP_VAR(chan[i].pitch2,-32768,32767);
      } else {
        chan[i].pitch2=chan[i].std.pitch.val;
      }
      chan[i].freqChanged=true;
    }
    // Special macro: the per-voice noise/reverb/pitch-mod enables, live (the hardware reads
    // NON/EON/PMON every sample, so a voice can switch between noise and its sample mid-note).
    if (chan[i].std.ex1.had) {
      chan[i].noise=chan[i].std.ex1.val&PS1_SPECIAL_NOISE;
      chan[i].reverb=chan[i].std.ex1.val&PS1_SPECIAL_REVERB;
      chan[i].pitchMod=chan[i].std.ex1.val&PS1_SPECIAL_PMOD;
      chan[i].specialChanged=true;
    }
    // 11xx/12xx/13xx since the last tick, over the macro
    if (chan[i].fxSet) {
      if (chan[i].fxSet&PS1_SPECIAL_NOISE) chan[i].noise=chan[i].fxSpecial&PS1_SPECIAL_NOISE;
      if (chan[i].fxSet&PS1_SPECIAL_REVERB) chan[i].reverb=chan[i].fxSpecial&PS1_SPECIAL_REVERB;
      if (chan[i].fxSet&PS1_SPECIAL_PMOD) chan[i].pitchMod=chan[i].fxSpecial&PS1_SPECIAL_PMOD;
      chan[i].fxSet=0;
      chan[i].specialChanged=true;
    }
    // Noise Freq macro: the noise clock is global (SPUCNT bits 13-8), so the last voice to
    // write it in a tick wins, the same as 1Dxx.
    if (chan[i].std.duty.had) {
      unsigned char nf=chan[i].std.duty.val&0x3f;
      if (nf!=noiseFreq) {
        noiseFreq=nf;
        writeCtrl();
      }
    }
    // Sweep L/R macros (ex2/ex3): 0 = no change, otherwise bit 9 set, bit 8 exponential,
    // bit 7 decrease, bits 0-6 rate; a sweep from the current level.
    if (chan[i].std.ex2.had && chan[i].std.ex2.val>=512) chan[i].sweepPending[0]=sweepMacroWord(chan[i].std.ex2.val);
    if (chan[i].std.ex3.had && chan[i].std.ex3.val>=512) chan[i].sweepPending[1]=sweepMacroWord(chan[i].std.ex3.val);
    if (chan[i].volumeChanged) {
      // fixed volume levels (the value written is never negative: bit 15 would start a sweep).
      // a side with a sweep at key-on gets its start level through the same scaling instead
      // of the channel level, relative to the channel volume, then the sweep word.
      for (int side=0; side<2; side++) {
        int lvl=chan[i].outVol;
        bool sweep=chan[i].keyOn && chan[i].keyOnSweep[side] && !isMuted[i];
        if (sweep) lvl=(chan[i].outVol*chan[i].sweepStart[side])/127;
        int v=isMuted[i]?0:(lvl*PS1_VOL_MAX)/127;
        if (v<0) v=0;
        if (v>PS1_VOL_MAX) v=PS1_VOL_MAX;
        unsigned short w=(unsigned short)((v*(side?chan[i].panR:chan[i].panL))/255);
        voiceWrite(i,side?PS1_VOL_R:PS1_VOL_L,w);
        // the core needs the sweep write after the start level every time (no write elision here)
        if (sweep) voiceWrite(i,side?PS1_VOL_R:PS1_VOL_L,chan[i].keyOnSweep[side]);
      }
      chan[i].volumeChanged=false;
    }
    for (int side=0; side<2; side++) {
      // a sweep requested while muted stays pending and starts on unmute
      if (chan[i].sweepPending[side] && !isMuted[i]) {
        voiceWrite(i,side?PS1_VOL_R:PS1_VOL_L,chan[i].sweepPending[side]);
        chan[i].sweepPending[side]=0;
      }
    }
    if (chan[i].freqChanged || chan[i].keyOn || chan[i].keyOff) {
      chan[i].freq=chan[i].calcFreq();
      if (chan[i].freq<0) chan[i].freq=0;
      if (chan[i].freq>PS1_MAX_PITCH) chan[i].freq=PS1_MAX_PITCH;
      voiceWrite(i,PS1_PITCH,chan[i].freq);
      if (chan[i].keyOn) {
        int s=chan[i].sample;
        if (s>=0 && s<parent->song.sampleLen && sampleLoaded[s]) {
          spu->setVoiceStartHigh(i,(sampleOff[s]>>3)>>16);
          voiceWrite(i,PS1_START,(sampleOff[s]>>3)&0xffff);
          voiceWrite(i,PS1_ADSR1,chan[i].adsr1);
          voiceWrite(i,PS1_ADSR2,chan[i].adsr2);
          writeSpecial(i);
          chan[i].specialChanged=false;
          spuWrite((i<16)?PS1_KON_LO:PS1_KON_HI,1<<(i&15));
        }
      }
      if (chan[i].keyOff) {
        spuWrite((i<16)?PS1_KOFF_LO:PS1_KOFF_HI,1<<(i&15));
      }
      chan[i].keyOn=false;
      chan[i].keyOff=false;
      chan[i].freqChanged=false;
    }
    // a change without a key-on this tick (a key-on writes them above, in the same order
    // as before the Special macro existed)
    if (chan[i].specialChanged) {
      writeSpecial(i);
      chan[i].specialChanged=false;
    }
  }
}

int DivPlatformPS1::dispatch(DivCommand c) {
  switch (c.cmd) {
    case DIV_CMD_NOTE_ON: {
      DivInstrument* ins=parent->getIns(chan[c.chan].ins,DIV_INS_PS1);
      // the envelope comes from a PS1 instrument; any other type (e.g. Amiga) gets the defaults.
      DivInstrumentPS1 env;
      if (ins->type==DIV_INS_PS1) env=ins->ps1;
      chan[c.chan].adsr1=env.getHwADSR1();
      chan[c.chan].adsr2=env.getHwADSR2();
      chan[c.chan].useEnv=env.useEnv;
      chan[c.chan].keyOnSweep[0]=env.sweepL?env.getSweepWord(0):0;
      chan[c.chan].keyOnSweep[1]=env.sweepR?env.getSweepWord(1):0;
      chan[c.chan].sweepStart[0]=env.sweepStartL;
      chan[c.chan].sweepStart[1]=env.sweepStartR;
      chan[c.chan].sweepPending[0]=chan[c.chan].sweepPending[1]=0;
      // noise/reverb/pitch mod start from the channel's 11xx/12xx/13xx state (off until an
      // effect sets one); the Special macro (ex1) overrides them from its first tick, which runs
      // before the key-on below.
      chan[c.chan].noise=chan[c.chan].fxSpecial&PS1_SPECIAL_NOISE;
      chan[c.chan].reverb=chan[c.chan].fxSpecial&PS1_SPECIAL_REVERB;
      chan[c.chan].pitchMod=chan[c.chan].fxSpecial&PS1_SPECIAL_PMOD;
      if (c.value!=DIV_NOTE_NULL) {
        chan[c.chan].sample=ins->amiga.getSample(c.value);
        chan[c.chan].pitchTable=samplePitchTable.get(chan[c.chan].sample);
        chan[c.chan].sampleNote=c.value;
        c.value=ins->amiga.getFreq(c.value);
        chan[c.chan].sampleNoteDelta=c.value-chan[c.chan].sampleNote;
        chan[c.chan].baseFreq=chan[c.chan].calcBaseFreq(c.value);
        chan[c.chan].freqChanged=true;
        chan[c.chan].note=c.value;
      }
      if (chan[c.chan].sample<0 || chan[c.chan].sample>=parent->song.sampleLen) {
        chan[c.chan].sample=-1;
      }
      chan[c.chan].active=true;
      chan[c.chan].keyOn=true;
      chan[c.chan].macroInit(ins);
      if (!parent->song.compatFlags.brokenOutVol && !chan[c.chan].std.vol.will) {
        chan[c.chan].outVol=chan[c.chan].vol;
      }
      chan[c.chan].volumeChanged=true;
      break;
    }
    case DIV_CMD_NOTE_OFF:
    case DIV_CMD_NOTE_OFF_ENV:
    case DIV_CMD_ENV_RELEASE:
      chan[c.chan].active=false;
      if (releaseLog!=NULL && c.cmd!=DIV_CMD_NOTE_OFF) {
        releaseLog->push_back(ReleaseEvent{c.chan,(int)parent->getOrder(),parent->getRow(),chan[c.chan].useEnv});
      }
      // envelope off: a macro release leaves the voice keyed on and lets the volume macro fade
      // it; only a hard note off keys it off
      if (c.cmd==DIV_CMD_NOTE_OFF || chan[c.chan].useEnv) chan[c.chan].keyOff=true;
      if (c.cmd==DIV_CMD_NOTE_OFF) {
        chan[c.chan].macroInit(NULL);
      } else {
        chan[c.chan].std.release();
      }
      break;
    case DIV_CMD_INSTRUMENT:
      if (chan[c.chan].ins!=c.value || c.value2==1) {
        chan[c.chan].ins=c.value;
      }
      break;
    case DIV_CMD_VOLUME: {
      // a volume write ends a running sweep even when the level is unchanged
      bool sweeping=(regPool[(c.chan<<3)+(PS1_VOL_L>>1)]|regPool[(c.chan<<3)+(PS1_VOL_R>>1)])&0x8000;
      if (chan[c.chan].vol!=c.value || sweeping) {
        chan[c.chan].vol=c.value;
        if (!chan[c.chan].std.vol.has) {
          chan[c.chan].outVol=c.value;
          chan[c.chan].volumeChanged=true;
        } else if (sweeping) {
          // between Volume macro steps: rewrite the macro-scaled level now
          chan[c.chan].outVol=VOL_SCALE_LINEAR(chan[c.chan].vol&127,MIN(127,chan[c.chan].std.vol.val),127);
          chan[c.chan].volumeChanged=true;
        }
      }
      break;
    }
    case DIV_CMD_GET_VOLUME:
      if (chan[c.chan].std.vol.has) {
        return chan[c.chan].vol;
      }
      return chan[c.chan].outVol;
      break;
    case DIV_CMD_PANNING:
      chan[c.chan].panL=c.value;
      chan[c.chan].panR=c.value2;
      chan[c.chan].volumeChanged=true;
      break;
    case DIV_CMD_PS1_SWEEP_L:
    case DIV_CMD_PS1_SWEEP_R:
    case DIV_CMD_PS1_SWEEP_L_EXP:
    case DIV_CMD_PS1_SWEEP_R_EXP: {
      // from the side's current level; xx bit 7 = decrease, bits 0-6 = rate
      bool exp=(c.cmd==DIV_CMD_PS1_SWEEP_L_EXP || c.cmd==DIV_CMD_PS1_SWEEP_R_EXP);
      bool right=(c.cmd==DIV_CMD_PS1_SWEEP_R || c.cmd==DIV_CMD_PS1_SWEEP_R_EXP);
      chan[c.chan].sweepPending[right?1:0]=0x8000|(exp?0x4000:0)|((c.value&0x80)?0x2000:0)|(c.value&0x7f);
      break;
    }
    case DIV_CMD_PITCH:
      chan[c.chan].pitch=c.value;
      chan[c.chan].freqChanged=true;
      break;
    case DIV_CMD_NOTE_PORTA: {
      int destFreq=chan[c.chan].calcBaseFreq(chan[c.chan].mapNote(c.value2));
      bool return2=false;
      if (destFreq>chan[c.chan].baseFreq) {
        chan[c.chan].baseFreq+=c.value;
        if (chan[c.chan].baseFreq>=destFreq) {
          chan[c.chan].baseFreq=destFreq;
          return2=true;
        }
      } else {
        chan[c.chan].baseFreq-=c.value;
        if (chan[c.chan].baseFreq<=destFreq) {
          chan[c.chan].baseFreq=destFreq;
          return2=true;
        }
      }
      chan[c.chan].freqChanged=true;
      if (return2) {
        chan[c.chan].inPorta=false;
        return 2;
      }
      break;
    }
    case DIV_CMD_LEGATO:
      chan[c.chan].baseFreq=chan[c.chan].calcBaseFreq(chan[c.chan].mapNote(c.value)+((HACKY_LEGATO_MESS)?(chan[c.chan].std.arp.val):(0)));
      chan[c.chan].freqChanged=true;
      // the played note, as in DIV_CMD_NOTE_ON: the arpeggio macro starts from it
      chan[c.chan].note=chan[c.chan].mapNote(c.value);
      break;
    case DIV_CMD_PRE_PORTA:
      if (chan[c.chan].active && c.value2) {
        if (parent->song.compatFlags.resetMacroOnPorta) chan[c.chan].macroInit(parent->getIns(chan[c.chan].ins,DIV_INS_PS1));
      }
      chan[c.chan].inPorta=c.value;
      break;
    case DIV_CMD_GET_VOLMAX:
      return 127;
      break;
    case DIV_CMD_STD_NOISE_MODE:
    case DIV_CMD_SNES_ECHO:
    case DIV_CMD_SNES_PITCH_MOD: {
      // 11xx noise, 12xx reverb, 13xx pitch mod: 00 off, anything else on. live from the next
      // tick, and the channel keeps it for later notes.
      unsigned char bit=(c.cmd==DIV_CMD_STD_NOISE_MODE)?PS1_SPECIAL_NOISE:(c.cmd==DIV_CMD_SNES_ECHO)?PS1_SPECIAL_REVERB:PS1_SPECIAL_PMOD;
      if (c.value) {
        chan[c.chan].fxSpecial|=bit;
      } else {
        chan[c.chan].fxSpecial&=~bit;
      }
      chan[c.chan].fxSet|=bit;
      break;
    }
    case DIV_CMD_STD_NOISE_FREQ:
      // the noise clock is global: SPUCNT bits 13-8 (shift 13-10, step 9-8).
      noiseFreq=c.value&0x3f;
      writeCtrl();
      break;
    case DIV_CMD_MACRO_OFF:
      chan[c.chan].std.mask(c.value,true);
      break;
    case DIV_CMD_MACRO_ON:
      chan[c.chan].std.mask(c.value,false);
      break;
    case DIV_CMD_MACRO_RESTART:
      chan[c.chan].std.restart(c.value);
      break;
    default:
      // everything else is not implemented yet.
      break;
  }
  return 1;
}

void DivPlatformPS1::muteChannel(int ch, bool mute) {
  isMuted[ch]=mute;
  chan[ch].volumeChanged=true;
}

void DivPlatformPS1::forceIns() {
  for (int i=0; i<24; i++) {
    chan[i].insChanged=true;
    chan[i].volumeChanged=true;
    chan[i].freqChanged=true;
  }
  // after a seek (register writes were skipped) the cached NON/EON/PMON masks and noise clock
  // may hold what the replay set but never wrote: rebuild the masks from the channels and
  // write them, and SPUCNT, unconditionally.
  pmonMask=nonMask=eonMask=0;
  for (int i=0; i<24; i++) {
    if (chan[i].pitchMod && i>0) pmonMask|=1U<<i;
    if (chan[i].noise) nonMask|=1U<<i;
    if (chan[i].reverb) eonMask|=1U<<i;
  }
  writeMask(PS1_PMON_LO,pmonMask,0,pmonMask&1,true);
  writeMask(PS1_PMON_LO,pmonMask,16,(pmonMask>>16)&1,true);
  writeMask(PS1_NON_LO,nonMask,0,nonMask&1,true);
  writeMask(PS1_NON_LO,nonMask,16,(nonMask>>16)&1,true);
  writeMask(PS1_EON_LO,eonMask,0,eonMask&1,true);
  writeMask(PS1_EON_LO,eonMask,16,(eonMask>>16)&1,true);
  writeCtrl();
}

SharedChannel* DivPlatformPS1::getChanState(int ch) {
  return &chan[ch];
}

DivMacroInt* DivPlatformPS1::getChanMacroInt(int ch) {
  return &chan[ch].std;
}

DivDispatchOscBuffer* DivPlatformPS1::getOscBuffer(int ch) {
  return oscBuf[ch];
}

unsigned char* DivPlatformPS1::getRegisterPool() {
  return (unsigned char*)regPool;
}

int DivPlatformPS1::getRegisterPoolSize() {
  return 256;
}

int DivPlatformPS1::getRegisterPoolDepth() {
  return 16;
}

void DivPlatformPS1::reset() {
  memset(regPool,0,sizeof(regPool));
  spu->reset();
  pmonMask=0;
  nonMask=0;
  eonMask=0;
  for (unsigned int r: {PS1_PMON_LO,PS1_NON_LO,PS1_EON_LO}) {
    spuWrite(r,0);
    spuWrite(r+2,0);
  }
  noiseFreq=PS1_NOISE_DEFAULT;
  writeReverb();
  for (int i=0; i<24; i++) {
    chan[i]=DivPlatformPS1::Channel(parent->song.compatFlags.linearPitch);
    chan[i].pitchTable=samplePitchTable.get(-1);
    chan[i].std.setEngine(parent);
  }
}

int DivPlatformPS1::getOutputCount() {
  return 2;
}

void DivPlatformPS1::notifyInsChange(int ins) {
  for (int i=0; i<24; i++) {
    if (chan[i].ins==ins) {
      chan[i].insChanged=true;
    }
  }
}

// SPU pitch modulation: voice N is modulated by voice N-1's output. voice 0 has no
// modulator (PMON bit 0 is never set, see writeMask above).
// slot 0: ADSR phase (or direct for an instrument without envelope), 1: volume sweep shape,
// 2: noise, 3: reverb/pitch mod. an unused slot is an empty string of type 0, which the
// pattern view draws as nothing and still keeps the slot's place.
DivChannelModeHints DivPlatformPS1::getModeHints(int ch) {
  DivChannelModeHints ret;
  ret.count=4;
  for (int i=0; i<4; i++) {
    ret.hint[i]="";
    ret.type[i]=0;
  }
  if (ch<0 || ch>=24) return ret;

  ret.hint[0]="-";
  const int phase=spu->voicePhase(ch);
  if (phase>=0) {
    if (!chan[ch].useEnv) {
      ret.hint[0]=ICON_FUR_VOL_DIRECT;
      ret.type[0]=20;
    } else {
      switch (phase) {
        case 0:
          ret.hint[0]=ICON_FUR_ADSR_A;
          ret.type[0]=12;
          break;
        case 1:
          ret.hint[0]=ICON_FUR_ADSR_D;
          ret.type[0]=13;
          break;
        case 2:
          ret.hint[0]=ICON_FUR_ADSR_S;
          ret.type[0]=14;
          break;
        default:
          ret.hint[0]=ICON_FUR_ADSR_R;
          ret.type[0]=15;
          break;
      }
    }
  }

  // bit 15 of a volume register selects sweep mode, bit 14 exponential, bit 13 decrease
  unsigned short sw=0;
  if (regPool[ch*8+(PS1_VOL_L>>1)]&0x8000) {
    sw=regPool[ch*8+(PS1_VOL_L>>1)];
  } else if (regPool[ch*8+(PS1_VOL_R>>1)]&0x8000) {
    sw=regPool[ch*8+(PS1_VOL_R>>1)];
  }
  if (sw&0x8000) {
    switch ((sw>>13)&3) {
      case 0:
        ret.hint[1]=ICON_FUR_INC_LINEAR;
        ret.type[1]=18;
        break;
      case 1:
        ret.hint[1]=ICON_FUR_DEC_LINEAR;
        ret.type[1]=16;
        break;
      case 2:
        ret.hint[1]=ICON_FUR_INC_BENT;
        ret.type[1]=19;
        break;
      default:
        ret.hint[1]=ICON_FUR_DEC_EXP;
        ret.type[1]=17;
        break;
    }
  }

  // types 4 and 5 are the chip-specific (primary/secondary) colours
  if (chan[ch].noise) {
    ret.hint[2]="N";
    ret.type[2]=4;
  }
  const bool pm=chan[ch].pitchMod && ch>0;
  if (chan[ch].reverb || pm) {
    ret.hint[3]=(chan[ch].reverb && pm)?"RM":(pm?"M":"R");
    ret.type[3]=5;
  }
  return ret;
}

void DivPlatformPS1::getPaired(int ch, std::vector<DivChannelPair>& ret) {
  if (ch>0 && ch<24 && chan[ch].pitchMod) {
    ret.push_back(DivChannelPair(_("mod"),ch-1));
  }
}

void DivPlatformPS1::notifyInsDeletion(void* ins) {
  for (int i=0; i<24; i++) {
    chan[i].std.notifyInsDeletion((DivInstrument*)ins);
  }
}

void DivPlatformPS1::notifyPitchTable(int sample) {
  samplePitchTable.update<Channel>(chan,24,parent->song.tuning,rate,CHIP_FREQBASE,PS1_MAX_PITCH,false,parent->song.compatFlags.linearPitch,sample);
}

unsigned int DivPlatformPS1::getMaxFreq(int ch) {
  return PS1_MAX_PITCH;
}

void DivPlatformPS1::setFlags(const DivConfig& flags) {
  // chipClock is the system clock (33.8688 MHz); the SPU makes one sample per 768 of them,
  // 44.1 kHz on a stock console, where pitch 0x1000 is 44100 Hz. a custom clock is another
  // crystal: the core still steps once per output sample, so envelopes and reverb scale with
  // it, and the pitch table follows the output rate so notes stay in tune.
  chipClock=PS1SPUBridge::RATE*768;
  CHECK_CUSTOM_CLOCK;
  rate=chipClock/768;
  for (int i=0; i<24; i++) {
    oscBuf[i]->setRate(rate);
  }
  ReverbSetup rs;
  reverbResolve(flags,rs);
  reverbPreset=rs.preset;
  memcpy(rvbRegs,rs.regs,sizeof(rvbRegs));
  rvbBase=rs.base;
  rvbRequired=rs.required;
  rvbWarn=rs.warn;
  if (rvbWarn) {
    logW("PS1 reverb: work area base adjusted to %05x (needs %d bytes; warnings %d)",rvbBase,rvbRequired,rvbWarn);
  }
  reverbVolL=MAX(-128,MIN(127,flags.getInt("reverbVolL",48)));
  reverbVolR=MAX(-128,MIN(127,flags.getInt("reverbVolR",48)));
  // a changed work area size also needs renderSamples (the GUI asks for it).
  writeReverb();
  notifyPitchTable();
}

void DivPlatformPS1::poke(unsigned int addr, unsigned short val) {
  spuWrite(addr,val);
}

void DivPlatformPS1::poke(std::vector<DivRegWrite>& wlist) {
  for (DivRegWrite& i: wlist) spuWrite(i.addr,i.val);
}

const void* DivPlatformPS1::getSampleMem(int index) {
  return index==0?sampleMem:NULL;
}

size_t DivPlatformPS1::getSampleMemCapacity(int index) {
  return index==0?samplesEnd():0;
}

size_t DivPlatformPS1::getSampleMemUsage(int index) {
  return index==0?sampleMemLen:0;
}

// not a pointer header: the loop is in the uploaded blocks' flags, so a loop edit must
// re-render the samples (this is what the sample editor asks before doing so).
bool DivPlatformPS1::hasSamplePtrHeader(int index) {
  return true;
}

bool DivPlatformPS1::isSampleLoaded(int index, int sample) {
  if (index!=0) return false;
  if (sample<0 || sample>32767) return false;
  return sampleLoaded[sample];
}

const DivMemoryComposition* DivPlatformPS1::getMemCompo(int index) {
  if (index!=0) return NULL;
  return &memCompo;
}

void DivPlatformPS1::uploadSamples() {
  if (sampleMemLen>PS1_SAMPLE_BASE) {
    spu->writeRAM(PS1_SAMPLE_BASE,sampleMem+PS1_SAMPLE_BASE,sampleMemLen-PS1_SAMPLE_BASE);
  }
}

void DivPlatformPS1::renderSamples(int sysID) {
  if (sampleOwner!=NULL) {
    // the owner placed and uploaded them into the RAM this core shares
    memcpy(sampleOff,sampleOwner->sampleOff,32768*sizeof(unsigned int));
    memcpy(sampleLoaded,sampleOwner->sampleLoaded,32768*sizeof(bool));
    sampleMemLen=sampleOwner->sampleMemLen;
    rvbSamplesDropped=sampleOwner->rvbSamplesDropped;
    memCompo=sampleOwner->memCompo;
    return;
  }
  memset(sampleMem,0,ramSize);
  memset(sampleOff,0,32768*sizeof(unsigned int));
  memset(sampleLoaded,0,32768*sizeof(bool));

  memCompo=DivMemoryComposition();
  memCompo.name="SPU RAM";
  memCompo.entries.push_back(DivMemoryEntry(DIV_MEMORY_RESERVED,"Capture buffers",-1,0,PS1_SAMPLE_BASE));

  // the reverb work area takes the top of SPU RAM, from its (derived or edited) base (with
  // shared RAM, the other cores' areas sit below it).
  const size_t memTop=samplesEnd();
  rvbSamplesDropped=0;
  size_t memPos=PS1_SAMPLE_BASE;
  for (int i=0; i<parent->song.sampleLen && i<32768; i++) {
    DivSample* s=parent->song.sample[i];
    if (s->data16==NULL || s->samples==0) continue;
    if (!s->renderOn[0][sysID]) continue;
    // an SPU ADPCM sample is uploaded as stored (its loop flags included); a 16-bit one is encoded.
    const bool native=(s->depth==DIV_SAMPLE_DEPTH_SPU_ADPCM);
    if (native && (s->dataSPU==NULL || s->lengthSPU<16)) continue;
    size_t need=native?(size_t)(s->lengthSPU&~15U):PS1SPUBridge::encodedSize(s->samples);
    if (memPos+need>memTop) {
      if (memTop<ramTop) {
        logW("out of PS1 SPU memory for sample %d! (the reverb work area takes %d bytes)",i,(int)(ramTop-memTop));
      } else {
        logW("out of PS1 SPU memory for sample %d!",i);
      }
      // this one and every later sample meant for this chip stay unloaded.
      for (int j=i; j<parent->song.sampleLen && j<32768; j++) {
        DivSample* sj=parent->song.sample[j];
        if (sj->data16!=NULL && sj->samples!=0 && sj->renderOn[0][sysID]) rvbSamplesDropped++;
      }
      break;
    }
    size_t len=0;
    if (native) {
      memcpy(sampleMem+memPos,s->dataSPU,need);
      len=need;
    } else {
      int loopStart=s->isLoopable()?s->loopStart:-1;
      len=PS1SPUBridge::encodeADPCM(s->data16,s->samples,loopStart,s->loopEnd,sampleMem+memPos,memTop-memPos);
    }
    if (len==0) continue;
    sampleOff[i]=memPos;
    sampleLoaded[i]=true;
    memCompo.entries.push_back(DivMemoryEntry(DIV_MEMORY_SAMPLE,"Sample",i,memPos,memPos+len));
    memPos+=len;
  }
  sampleMemLen=memPos;
  if (memTop<reverbBase()) {
    memCompo.entries.push_back(DivMemoryEntry(DIV_MEMORY_ECHO,"Reverb work area (other core)",-1,memTop,reverbBase()));
  }
  if (reverbBase()<ramTop) {
    memCompo.entries.push_back(DivMemoryEntry(DIV_MEMORY_ECHO,"Reverb work area",-1,reverbBase(),ramTop));
  }
  memCompo.used=sampleMemLen+(ramTop-memTop);
  memCompo.capacity=ramSize;
  uploadSamples();
}

int DivPlatformPS1::init(DivEngine* p, int channels, int sugRate, const DivConfig& flags) {
  parent=p;
  samplePitchTable.init(parent);
  dumpWrites=false;
  skipRegisterWrites=false;
  for (int i=0; i<24; i++) {
    isMuted[i]=false;
    oscBuf[i]=new DivDispatchOscBuffer;
  }
  sampleMem=new unsigned char[ramSize];
  memset(sampleMem,0,ramSize);
  sampleMemLen=0;
  spu=new PS1SPUBridge;
  if (sharedRam!=NULL) spu->useRAM(sharedRam,ramSize);
  setFlags(flags);
  reset();
  return 24;
}

void DivPlatformPS1::quit() {
  delete spu;
  spu=NULL;
  delete[] sampleMem;
  sampleMem=NULL;
  for (int i=0; i<24; i++) {
    delete oscBuf[i];
  }
}

DivPlatformPS1::DivPlatformPS1():
  DivDispatch(),
  spu(NULL),
  sampleMem(NULL),
  sampleMemLen(0),
  pmonMask(0),
  nonMask(0),
  eonMask(0),
  reverbPreset(0),
  reverbVolL(48),
  reverbVolR(48),
  rvbBase(PS1SPUBridge::RAM_SIZE),
  rvbRequired(0),
  rvbWarn(0),
  rvbSamplesDropped(0),
  noiseFreq(PS1_NOISE_DEFAULT),
  sharedRam(NULL),
  ramSize(PS1SPUBridge::RAM_SIZE),
  ramTop(PS1SPUBridge::RAM_SIZE),
  sampleTop(0),
  sampleOwner(NULL) {
  sampleOff=new unsigned int[32768];
  sampleLoaded=new bool[32768];
  memset(sampleOff,0,32768*sizeof(unsigned int));
  memset(sampleLoaded,0,32768*sizeof(bool));
  memset(regPool,0,sizeof(regPool));
  for (int i=0; i<32; i++) rvbRegs[i]=ps1ReverbPresets[0].regs[i];
}

DivPlatformPS1::~DivPlatformPS1() {
  delete[] sampleOff;
  delete[] sampleLoaded;
  samplePitchTable.destroy<Channel>(chan,24);
}
