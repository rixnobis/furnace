// Ours. See bridge.h. This TU is C++20, like the vendored core.
//
// The core is driven synchronously: render() runs the mixer on the caller's thread, one
// instance at a time, with no mixer thread and no shared lock, through the core's embedding
// API (impl::openSynchronous / impl::mixSynchronous).
#include "bridge.h"

#include <string.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "core/psxemulator.h"
#include "spu/interface.h"
#include "spu/registers.h"
#include "spu/volume.h"
#include "supportpsx/adpcm.h"

namespace {

using PCSX::SPU::impl;

// The core's clock: 768 CPU cycles per 44.1 kHz sample.
constexpr uint64_t kCyclesPerSample = PCSX::Emulator::m_psxClockSpeed / 44100;
// Interleaved scratch for one render step.
constexpr size_t kMaxRenderChunk = 4096;

// impl::s_chan (the voice array) and the voice scope (impl::recordScope, recorded for the core's
// own debug window) are private to the core. Their member pointers are taken through explicit
// template instantiations, which are exempt from access checks. A change of a member's type
// upstream fails to compile here.
constexpr unsigned kScopeTaps = 4;  // impl::ScopeTaps
constexpr unsigned kScopeLeft = 2;  // impl::ScopeLeft
constexpr unsigned kScopeRight = 3;  // impl::ScopeRight
constexpr unsigned kScopeSamples = 8192;  // impl::kScopeSamples
static_assert(kMaxRenderChunk <= kScopeSamples, "a render step must fit in the scope ring");

template <typename Tag, typename Tag::type M>
struct Expose {
    friend typename Tag::type member(Tag) { return M; }
};
struct VoiceArray {
    using type = PCSX::SPU::SPUCHAN (impl::*)[impl::MAXCHAN + 1];
    friend type member(VoiceArray);
};
template struct Expose<VoiceArray, &impl::s_chan>;
struct ScopeRing {
    using type = std::atomic<int16_t> (impl::*)[kScopeTaps][impl::MAXCHAN][kScopeSamples];
    friend type member(ScopeRing);
};
struct ScopeRecording {
    using type = std::atomic<bool> impl::*;
    friend type member(ScopeRecording);
};
struct MixPos {
    using type = uint64_t impl::*;
    friend type member(MixPos);
};
template struct Expose<ScopeRing, &impl::m_scope>;
template struct Expose<ScopeRecording, &impl::m_scopeRecording>;
template struct Expose<MixPos, &impl::m_mixPos>;

}  // namespace

struct PS1SPUBridge::Impl {
    // this instance's CPU cycle counter, seen by the core through PCSX::g_emulator
    PCSX::Emulator emu;
    impl* spu = nullptr;
    // output samples handed to the caller so far
    uint64_t delivered = 0;
    // false once useRAM handed the core an outside block
    bool ownRam = true;
    int16_t scratch[kMaxRenderChunk * 2];

    // Points the core's (thread_local) g_emulator at this instance for the scope.
    struct Use {
        PCSX::Emulator* prev;
        explicit Use(Impl* p) : prev(PCSX::g_emulator) { PCSX::g_emulator = &p->emu; }
        ~Use() { PCSX::g_emulator = prev; }
        Use(const Use&) = delete;
        Use& operator=(const Use&) = delete;
    };

    // A write made "now" is stamped at the cycle of the last sample handed out, so the core
    // applies it at the next sample to be mixed.
    void setCycleForWrites() { emu.m_cpu->m_regs.cycle = delivered ? (delivered - 1) * kCyclesPerSample : 0; }

    void open() {
        delivered = 0;
        emu.m_cpu->m_regs.cycle = 0;
        spu->openSynchronous();
        // SPUCNT: enabled, unmuted. Main volume at max.
        setCycleForWrites();
        spu->writeRegister(H_SPUctrl, 0xc000);
        spu->writeRegister(0x0d80, 0x3fff);
        spu->writeRegister(0x0d82, 0x3fff);
    }

    void close() { spu->close(); }
};

PS1SPUBridge::PS1SPUBridge() : p(new Impl) {
    Impl::Use use(p);
    p->spu = new impl();
    p->spu->init();
    p->open();
}

PS1SPUBridge::~PS1SPUBridge() {
    {
        Impl::Use use(p);
        p->close();
        delete p->spu;
    }
    delete p;
}

void PS1SPUBridge::reset() {
    Impl::Use use(p);
    p->close();
    p->spu->init();
    p->open();
}

int PS1SPUBridge::voicePhase(int ch) {
    if (ch < 0 || ch >= (int)impl::MAXCHAN) return -1;
    Impl::Use use(p);
    const PCSX::SPU::SPUCHAN& v = (p->spu->*member(VoiceArray{}))[ch];
    if (!v.data.get<PCSX::SPU::Chan::On>().value) return -1;
    const int state = v.adsr.ex().get<PCSX::SPU::exState>().value;
    return (state >= 0 && state <= 3) ? state : -1;
}

void PS1SPUBridge::writeReg(unsigned int reg, unsigned short val) {
    Impl::Use use(p);
    p->setCycleForWrites();
    p->spu->writeRegister(reg & 0xfff, val);
}

unsigned short PS1SPUBridge::readReg(unsigned int reg) {
    Impl::Use use(p);
    p->setCycleForWrites();
    return p->spu->readRegister(reg & 0xfff);
}

void PS1SPUBridge::writeRAM(unsigned int addr, const unsigned char* data, size_t len) {
    if (p->ownRam == false) {
        // a block from useRAM: copy straight in (the transfer address stops at 512 KB)
        if (addr >= p->spu->ramSize()) return;
        len = std::min<size_t>(len, p->spu->ramSize() - addr) & ~(size_t)1;
        Impl::Use use(p);
        memcpy(p->spu->ramBase() + addr, data, len);
        return;
    }
    if (addr >= RAM_SIZE) return;
    len = std::min<size_t>(len, RAM_SIZE - addr) & ~(size_t)1;
    std::vector<uint16_t> words(len / 2);
    memcpy(words.data(), data, len);  // SPU RAM is little-endian, as is every host we build for
    Impl::Use use(p);
    p->setCycleForWrites();
    p->spu->writeRegister(H_SPUaddr, (uint16_t)(addr >> 3));
    p->spu->writeDMAMem(words.data(), (int)words.size());
}

void PS1SPUBridge::useRAM(unsigned short* mem, unsigned int bytes) {
    Impl::Use use(p);
    p->close();
    bytes &= ~15u;
    p->spu->useRam(mem, bytes);
    p->spu->setReverbEnd(bytes);
    p->ownRam = false;
    p->spu->init();
    p->open();
}

unsigned int PS1SPUBridge::ramSize() { return p->spu->ramSize(); }

void PS1SPUBridge::setVoiceStartHigh(int ch, unsigned short hi) {
    Impl::Use use(p);
    p->spu->setVoiceStartHigh(ch, hi);
}

void PS1SPUBridge::setReverbBaseHigh(unsigned short hi) {
    Impl::Use use(p);
    p->spu->setReverbBaseHigh(hi);
}

void PS1SPUBridge::setReverbEnd(unsigned int bytes) {
    Impl::Use use(p);
    p->spu->setReverbEnd(bytes);
}

void PS1SPUBridge::render(short* outL, short* outR, size_t total, short* const* voices) {
    Impl::Use use(p);
    impl& spu = *p->spu;
    // The mixer reads this at the start of each chunk it mixes.
    (spu.*member(ScopeRecording())).store(voices != nullptr, std::memory_order_relaxed);
    size_t done = 0;
    while (done < total) {
        const size_t n = std::min(kMaxRenderChunk, total - done);
        const uint64_t start = spu.*member(MixPos());
        spu.mixSynchronous(p->scratch, n);
        for (size_t i = 0; i < n; i++) {
            if (outL) outL[done + i] = p->scratch[i * 2];
            if (outR) outR[done + i] = p->scratch[i * 2 + 1];
        }
        if (voices) {
            // mixSynchronous mixed samples [start, start + n), which the ring holds at
            // (sample & (kScopeSamples - 1)).
            const auto& ring = spu.*member(ScopeRing());
            for (int ch = 0; ch < VOICES; ch++) {
                short* out = voices[ch];
                if (!out) continue;
                for (size_t i = 0; i < n; i++) {
                    const unsigned index = (unsigned)(start + i) & (kScopeSamples - 1);
                    const int32_t left = ring[kScopeLeft][ch][index].load(std::memory_order_relaxed);
                    const int32_t right = ring[kScopeRight][ch][index].load(std::memory_order_relaxed);
                    out[done + i] = (short)((left + right) / 2);
                }
            }
        }
        p->delivered += n;
        done += n;
    }
}

size_t PS1SPUBridge::encodedSize(size_t len) { return ((len + 27) / 28 + 1) * 16; }

static void setupEnvelope(PCSX::SPU::AdsrEnvelope& env, unsigned short adsr1, unsigned short adsr2) {
  using namespace PCSX::SPU;
  env.reset();
  // the same fields impl::decodeAdsrLow/High fill (members of impl, which owns a whole core;
  // its ADSRFlags masks are private, so the psx-spx bit layout is spelled out here)
  env.ex().get<exAttackModeExp>().value=(adsr1&0x8000)?1:0;
  env.ex().get<exAttackRate>().value=(adsr1&0x7f00)>>8;
  env.ex().get<exDecayRate>().value=(adsr1&0xf0)>>4;
  env.ex().get<exSustainLevel>().value=adsr1&0xf;
  env.ex().get<exSustainModeExp>().value=(adsr2&0x8000)?1:0;
  env.ex().get<exSustainIncrease>().value=(adsr2&0x4000)?0:1;
  env.ex().get<exSustainRate>().value=(adsr2&0x1fc0)>>6;
  env.ex().get<exReleaseModeExp>().value=(adsr2&0x20)?1:0;
  env.ex().get<exReleaseRate>().value=adsr2&0x1f;
  env.keyOn();
}

void PS1SPUBridge::envelope(unsigned short adsr1, unsigned short adsr2, size_t keyOffAt, unsigned short* out, size_t frames) {
  PCSX::SPU::AdsrEnvelope env;
  setupEnvelope(env,adsr1,adsr2);
  bool on=true;
  for (size_t i=0; i<frames; i++) {
    int v=on?env.step(i>=keyOffAt,on,i):0;
    out[i]=(unsigned short)std::max(0,std::min(0x7fff,v));
  }
}

void PS1SPUBridge::envelopePhases(unsigned short adsr1, unsigned short adsr2, size_t limit, size_t keep, unsigned short* const lvl[4], EnvPhase out[4]) {
  using namespace PCSX::SPU;
  for (int p=0; p<4; p++) out[p]=EnvPhase{0,false,false,false,0,1,0};
  auto clampLevel=[](int v)->unsigned short { return (unsigned short)std::max(0,std::min(0x7fff,v)); };
  auto record=[&](int p, unsigned short v, unsigned short& prev) {
    EnvPhase& o=out[p];
    if ((o.len&(o.stride-1))==0) {
      // (stride is a power of two) full: keep every other level and halve the rate, so the
      // levels always span the phase
      if (o.kept==keep) {
        for (size_t j=0; j<keep/2; j++) lvl[p][j]=lvl[p][2*j];
        o.kept=keep/2;
        o.stride*=2;
      }
      if ((o.len&(o.stride-1))==0) lvl[p][o.kept++]=v;
    }
    if (v!=prev) o.moves=true;
    prev=v;
    o.last=v;
    o.len++;
  };

  AdsrEnvelope env;
  setupEnvelope(env,adsr1,adsr2);
  bool on=true;
  uint64_t i=0;
  unsigned short level=0;
  // attack and decay: the samples the core spends in that state
  for (int p=0; p<2; p++) {
    out[p].reached=true;
    while (out[p].len<limit) {
      record(p,clampLevel(env.step(false,on,i++)),level);
      if (env.ex().get<exState>().value!=p) {
        out[p].ends=true;
        break;
      }
    }
    if (!out[p].ends) break;
  }
  // sustain: the core stays in it until key off, so it ends at its end level
  if (out[1].ends) {
    const unsigned short term=(adsr2&0x4000)?0:0x7fff;
    out[2].reached=true;
    out[2].last=level;
    out[2].ends=(level==term);
    while (!out[2].ends && out[2].len<limit) {
      record(2,clampLevel(env.step(false,on,i++)),level);
      out[2].ends=(level==term);
    }
  }

  // release from full level
  AdsrEnvelope rel;
  setupEnvelope(rel,adsr1,adsr2);
  rel.ex().get<exEnvelopeVol>().value=0x7fff;
  on=true;
  i=out[0].ends?out[0].len:0;
  level=0x7fff;
  out[3].reached=true;
  // an exponential release settles at 0 without stopping the voice, so silence is the end
  while (!out[3].ends && out[3].len<limit) {
    record(3,clampLevel(rel.step(true,on,i++)),level);
    out[3].ends=(!on || level==0);
  }
}

void PS1SPUBridge::sweep(unsigned short startRaw, unsigned short sweepWord, size_t n, short* out) {
  PCSX::SPU::VoiceVolume vol;
  vol.reset();
  vol.setLeft((int16_t)startRaw,0);
  vol.setLeft((int16_t)sweepWord,0);
  for (size_t i=0; i<n; i++) out[i]=(short)vol.currentLeft(i);
}

size_t PS1SPUBridge::decodeADPCM(const unsigned char* in, size_t len, short* out) {
    PCSX::ADPCM::Decoder dec;
    dec.reset();
    const size_t blocks = len / 16;
    for (size_t b = 0; b < blocks; b++) {
        dec.decodeSPUBlock(in + b * 16, out + b * 28);
    }
    return blocks * 28;
}

size_t PS1SPUBridge::encodeADPCM(const short* in, size_t len, int loopStart, int loopEnd, unsigned char* out,
                                 size_t outCap) {
    using BA = PCSX::ADPCM::Encoder::BlockAttribute;
    const bool loop = loopStart >= 0 && loopEnd > loopStart && (size_t)loopStart < len;
    size_t blocks;
    size_t loopBlock = 0;
    if (loop) {
        loopBlock = (size_t)loopStart / 28;
        blocks = std::min<size_t>(((size_t)loopEnd + 27) / 28, (len + 27) / 28);
        if (blocks <= loopBlock) blocks = loopBlock + 1;
    } else {
        blocks = (len + 27) / 28;
        if (blocks == 0) blocks = 1;
    }
    const size_t size = (blocks + (loop ? 0 : 1)) * 16;
    if (size > outCap) return 0;

    PCSX::ADPCM::Encoder enc;
    enc.reset();
    int16_t block[28];
    for (size_t b = 0; b < blocks; b++) {
        for (size_t i = 0; i < 28; i++) {
            const size_t pos = b * 28 + i;
            block[i] = pos < len ? in[pos] : 0;
        }
        BA attr;
        if (loop) {
            if (b == blocks - 1) {
                attr = BA::LoopEnd;
            } else if (b == loopBlock) {
                attr = BA::LoopStart;
            } else if (b > loopBlock) {
                attr = BA::LoopBody;
            } else {
                attr = BA::OneShot;
            }
        } else {
            attr = (b == blocks - 1) ? BA::OneShotEnd : BA::OneShot;
        }
        enc.processSPUBlock(block, out + b * 16, attr);
    }
    if (!loop) enc.finishSPU(out + blocks * 16);
    return size;
}
