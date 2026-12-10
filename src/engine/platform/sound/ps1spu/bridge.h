// Ours. C++14-safe front for the vendored (C++20) pcsx-redux SPU core.
// Furnace code includes only this header; bridge.cpp is the only TU that sees the core.
#ifndef _PS1SPU_BRIDGE_H
#define _PS1SPU_BRIDGE_H

#include <stddef.h>

// Each instance is a self-contained core, run synchronously on the calling thread (no mixer
// thread). One instance must not be called from two threads at once. Distinct instances may
// render interleaved on one thread: each keeps its own reverb state, FIR histories included
// (ReverbUnit in spu/reverb.h).
class PS1SPUBridge {
  struct Impl;
  Impl* p;

  public:
    // SPU sound RAM size in bytes.
    static const unsigned int RAM_SIZE=512*1024;
    // Output rate of the core, in Hz.
    static const unsigned int RATE=44100;

    // reset the core: stops the mixer, clears voices and timing, restarts at sample 0.
    // sound RAM is kept.
    void reset();
    // write/read an SPU register. reg is the hardware address (0x1F801C00-0x1F801DFF) or just
    // its low 12 bits. takes effect at the current output sample.
    void writeReg(unsigned int reg, unsigned short val);
    unsigned short readReg(unsigned int reg);
    // ADSR phase of voice ch read off the core (0 attack, 1 decay, 2 sustain, 3 release), or -1
    // when the voice is not playing.
    int voicePhase(int ch);
    // copy len bytes into sound RAM at addr, through the transfer address/DMA path (or
    // straight into the block given to useRAM, which the transfer address cannot reach past
    // 512 KB). addr must be a multiple of 8, len a multiple of 2.
    void writeRAM(unsigned int addr, const unsigned char* data, size_t len);
    // run on bytes of sound RAM at mem instead of the core's own 512 KB (bytes is rounded down
    // to whole 16-byte ADPCM blocks; mem kept alive by the caller, which may hand the same block
    // to several bridges). resets the core.
    void useRAM(unsigned short* mem, unsigned int bytes);
    // sound RAM size in bytes: RAM_SIZE unless useRAM gave another.
    unsigned int ramSize();
    // bits 16 and up, in 8-byte units, of the voice start address (voice ch) and reverb base
    // (mBASE) writes issued after this call; each write keeps the bits it was issued with.
    // 0 (the default) is a plain PS1.
    void setVoiceStartHigh(int ch, unsigned short hi);
    void setReverbBaseHigh(unsigned short hi);
    // one past the last byte of the reverb work area; the area runs from mBASE to here. the top
    // of sound RAM by default.
    void setReverbEnd(unsigned int bytes);
    // number of voices.
    static const int VOICES=24;
    // advance the core by frames output samples (44.1 kHz) and copy them out.
    // if voices is not NULL, also copy each voice's own output into voices[0..VOICES-1]
    // (frames samples each; a NULL entry is skipped): the voice after its volume, the mean of
    // its left and right sides, as the core's voice scope records it. 0 while the voice is off.
    void render(short* outL, short* outR, size_t frames, short* const* voices=NULL);

    // encode 16-bit PCM to SPU ADPCM. loopStart<0 means one-shot; otherwise samples
    // [loopStart,loopEnd) repeat (both rounded to 28-sample blocks).
    // returns the number of bytes written (always a multiple of 16), or 0 if outCap is too small.
    static size_t encodeADPCM(const short* in, size_t len, int loopStart, int loopEnd, unsigned char* out, size_t outCap);
    // upper bound of encodeADPCM's output size for len samples.
    static size_t encodedSize(size_t len);
    // decode len bytes (len/16 whole blocks) of SPU ADPCM to 28 samples per block, as one
    // continuous stream (filter history carries across blocks; loop flags are ignored).
    // returns the number of samples written.
    static size_t decodeADPCM(const unsigned char* in, size_t len, short* out);
    // run one voice's ADSR envelope through the core's own envelope code: key on at sample 0,
    // key off at sample keyOffAt (never if keyOffAt>=frames). writes frames levels 0..0x7FFF.
    static void envelope(unsigned short adsr1, unsigned short adsr2, size_t keyOffAt, unsigned short* out, size_t frames);
    // one phase of an envelope as envelopePhases counts it.
    struct EnvPhase {
      // samples in the phase, up to and including the one that ends it; limit if it never ends
      size_t len;
      // the phase was run at all (every phase before it ended within limit)
      bool reached;
      // it ended within limit: attack at full level, decay at the sustain level, sustain at its
      // end level (0 decreasing, full increasing), release at silence
      bool ends;
      // its level changed at least once while counted
      bool moves;
      // levels written to lvl[phase]: level j is the phase's sample j*stride
      size_t kept, stride;
      // the level of its last sample
      unsigned short last;
    };
    // the phases of one voice's ADSR envelope, run through the same core as envelope(): attack,
    // decay and sustain held from key on at sample 0, release keyed off at full level on the
    // sample after the attack reaches it (sample 0 if it never does). each phase is counted for
    // at most limit samples. lvl[phase] holds up to keep levels (keep even, at least 2) spread
    // over the whole phase: every sample while they fit, then every 2nd, 4th... (see stride).
    static void envelopePhases(unsigned short adsr1, unsigned short adsr2, size_t limit, size_t keep, unsigned short* const lvl[4], EnvPhase out[4]);
    // run one voice volume side through the core's VoiceVolume: write the fixed volume startRaw,
    // then sweepWord (the raw register values), and read the level (-0x8000..0x7FFF) at each of
    // n output samples; out[0] is the level at the write, out[i] after i samples.
    static void sweep(unsigned short startRaw, unsigned short sweepWord, size_t n, short* out);

    PS1SPUBridge();
    ~PS1SPUBridge();
};

#endif
