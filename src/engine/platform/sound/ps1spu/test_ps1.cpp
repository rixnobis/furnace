// Ours. Headless positive/negative control for DivPlatformPS1.
// Instantiates the platform directly with a bare DivEngine (never init()ed) as parent,
// holding one 44100 Hz 1 kHz sine sample and one Amiga-type instrument.
// usage: ps1spu_test <on|off|two|time|fmt|adsr|pan|reverb|noise|pmod|special|sweep|hints|rvbregs|spu|upload|osc> <out.wav>
//   on/off: one instance, note on / no note, 0.5 s
//   two:    instances A (note on) and B (no note) rendered alternately, tick by tick, 0.5 s
//   time:   one instance, note on, 10 s, prints the wall time of the render loop
//   fmt:    DIV_INS_PS1 instrument serialize/deserialize round trip (+ negative control)
//   adsr:   fast vs slow attack, then release after note off
//   pan:    full left vs full right
//   reverb: 10 ms burst with reverb off/presets: tail RMS after the dry end, tail length
//   noise:  NON on/off: spectral flatness/centroid, centroid vs noise clock (1Dxx)
//   pmod:   voice 0 5 Hz sine modulating voice 1 1 kHz (PMON): frequency range
//   sweep [out.wav]: voice volume sweep: the core's VoiceVolume through the bridge, the platform
//           (instrument sweep L vs flat R, effect 20xx, a volume write stops it); writes the sweep
//           render to out.wav and the no-sweep control to out.wav.flat.wav
//   rvbregs <song.fur> [out.fur]: reverb register flags: derived work area per preset,
//           .fur round trip of custom registers, overflow warnings
//   spu [tmpdir] [other.vag]: SPU ADPCM sample depth: on-disk id 0xE1 and foreign guard,
//           conversion, loop flags, VAG round trip, PS1 loop hint, upload as stored
//   upload <song.fur> <bank.vab>: uploaded SPU RAM bytes of each sample vs the VAB bodies
//   osc:    per-voice oscilloscope: through the bridge, a keyed voice at full volume traces,
//           a keyed voice at volume 0 stays flat until its volume is raised, a voice never
//           keyed stays flat, and the mix is the same with or without the voice output;
//           through the platform, the playing channel's osc buffer traces, an idle one is flat
#include <set>
#include <array>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include "../../../engine.h"
#include "../../ps1.h"
#include "../../ps2.h"
#include "../../../../ta-log.h"
#include "../../../../fileutils.h"
#include "../../../daw.h"
#include "furIcons.h"

// normally defined in main.cpp, which this harness replaces.
void reportError(String what) {
  logE("%s",what);
}

static void writeWav(const char* path, const std::vector<short>& l, const std::vector<short>& r, int rate) {
  FILE* f=fopen(path,"wb");
  if (!f) return;
  unsigned int n=l.size();
  unsigned int dataLen=n*4;
  unsigned int u32;
  unsigned short u16;
  fwrite("RIFF",1,4,f); u32=36+dataLen; fwrite(&u32,4,1,f);
  fwrite("WAVEfmt ",1,8,f); u32=16; fwrite(&u32,4,1,f);
  u16=1; fwrite(&u16,2,1,f); u16=2; fwrite(&u16,2,1,f);
  u32=rate; fwrite(&u32,4,1,f); u32=rate*4; fwrite(&u32,4,1,f);
  u16=4; fwrite(&u16,2,1,f); u16=16; fwrite(&u16,2,1,f);
  fwrite("data",1,4,f); fwrite(&dataLen,4,1,f);
  for (unsigned int i=0; i<n; i++) { fwrite(&l[i],2,1,f); fwrite(&r[i],2,1,f); }
  fclose(f);
}

// measurements on the left channel (right is identical: same volume both sides)
static void report(const char* tag, const std::vector<short>& outL, const std::vector<short>& outR, int rate, const char* wavPath) {
  const size_t total=outL.size();
  double sumSq=0; int peak=0;
  for (size_t i=0; i<total; i++) {
    sumSq+=(double)outL[i]*outL[i];
    if (abs(outL[i])>peak) peak=abs(outL[i]);
  }
  double rms=sqrt(sumSq/total);
  // zero crossings (rising) after the first 1024 samples
  size_t start=1024, crossings=0, firstX=0, lastX=0;
  for (size_t i=start+1; i<total; i++) {
    if (outL[i-1]<0 && outL[i]>=0) {
      if (crossings==0) firstX=i;
      lastX=i;
      crossings++;
    }
  }
  double zcHz=(crossings>1)?(double)(crossings-1)*rate/(double)(lastX-firstX):0.0;
  // Goertzel scan 20..5000 Hz, 1 Hz steps, for the dominant frequency
  double bestHz=0, bestP=0;
  for (int hz=20; hz<=5000; hz++) {
    double w=2.0*M_PI*hz/rate, c=2.0*cos(w), s1=0, s2=0;
    for (size_t i=start; i<total; i++) { double s0=outL[i]+c*s1-s2; s2=s1; s1=s0; }
    double p=s1*s1+s2*s2-c*s1*s2;
    if (p>bestP) { bestP=p; bestHz=hz; }
  }
  bool lrSame=memcmp(outL.data(),outR.data(),total*sizeof(short))==0;
  printf("%sframes=%u RMS=%.1f peak=%d zeroCrossHz=%.2f goertzelPeakHz=%.0f L==R:%d wav=%s\n",
    tag,(unsigned)total,rms,peak,zcHz,bestP>0?bestHz:0.0,lrSame,wavPath);
}

static void hexdump(const char* tag, const unsigned char* b, size_t off, size_t len) {
  printf("%s @%u:",tag,(unsigned)off);
  for (size_t i=0; i<len; i++) printf(" %02x",b[off+i]);
  printf("\n");
}

static bool samePS1(const DivInstrument& a, const DivInstrument& b) {
  const DivInstrumentPS1& x=a.ps1;
  const DivInstrumentPS1& y=b.ps1;
  bool ok=true;
#define CHK(f) if (x.f!=y.f) { printf("  MISMATCH %s: %d != %d\n",#f,(int)x.f,(int)y.f); ok=false; }
  CHK(ar) CHK(arExp) CHK(dr) CHK(sl) CHK(sr) CHK(srDec) CHK(srExp) CHK(rr) CHK(rrExp)
  CHK(useEnv)
  CHK(sweepL) CHK(sweepR) CHK(sweepExpL) CHK(sweepExpR) CHK(sweepDecL) CHK(sweepDecR) CHK(sweepNegL) CHK(sweepNegR)
  CHK(sweepRateL) CHK(sweepRateR) CHK(sweepStartL) CHK(sweepStartR)
#undef CHK
  const DivInstrumentMacro& ma=a.std.ex1Macro;
  const DivInstrumentMacro& mb=b.std.ex1Macro;
  if (ma.len!=mb.len || (ma.len && ma.val[0]!=mb.val[0])) { printf("  MISMATCH Special macro: len %d/%d\n",ma.len,mb.len); ok=false; }
  if (a.type!=b.type) { printf("  MISMATCH type: %d != %d\n",(int)a.type,(int)b.type); ok=false; }
  if (a.name!=b.name) { printf("  MISMATCH name\n"); ok=false; }
  return ok;
}

// envelopePhases against plain envelope() runs: every phase length is re-counted from the level
// stream over a run longer than the limit, so a phase cut at the limit is told apart from one
// that ends there. prints the counts for furmilion's 4A0F/0008 (attack ~19 s against the graph's
// 6 s window) and the cost of the slowest envelope.
static int envLenOne(unsigned short a1, unsigned short a2, size_t limit, size_t keep, bool verbose) {
  PS1SPUBridge::EnvPhase ph[4];
  std::vector<unsigned short> b[4];
  unsigned short* lv[4];
  for (int p=0; p<4; p++) { b[p].resize(keep); lv[p]=b[p].data(); }
  PS1SPUBridge::envelopePhases(a1,a2,limit,keep,lv,ph);

  // held, never keyed off, long enough for three phases past their limits
  std::vector<unsigned short> h(3*limit+2);
  PS1SPUBridge::envelope(a1,a2,(size_t)-1,h.data(),h.size());
  int fails=0;
  auto check=[&](const char* what, int p, bool reached, bool ends, size_t len, const unsigned short* from) {
    bool ok=ph[p].reached==reached && (!reached || (ph[p].ends==ends && ph[p].len==len));
    // the kept levels are every stride-th sample of the phase, and span it
    if (ok && reached && len>0) {
      const PS1SPUBridge::EnvPhase& o=ph[p];
      ok=o.kept==(len+o.stride-1)/o.stride && o.kept<=keep && o.last==from[len-1];
      for (size_t j=0; ok && j<o.kept; j++) ok=lv[p][j]==from[j*o.stride];
    }
    if (!ok) {
      fails++;
      printf("FAIL %.4X %.4X %s: got reached=%d ends=%d len=%zu, want reached=%d ends=%d len=%zu\n",a1,a2,what,
        ph[p].reached,ph[p].ends,ph[p].len,reached,ends,len);
    }
  };
  // attack: up to the first full level
  size_t i=0;
  while (i<limit && h[i]!=0x7fff) i++;
  bool aEnds=i<limit;
  size_t aLen=aEnds?i+1:limit;
  check("attack",0,true,aEnds,aLen,h.data());
  // decay: up to the first step that lands at or under the sustain level (a step always moves it)
  size_t dLen=0;
  bool dEnds=false;
  if (aEnds) {
    size_t j=aLen;
    while (j<aLen+limit) {
      if (h[j]!=h[j-1] && (h[j]>>11)<=(a1&15)) { dEnds=true; break; }
      j++;
    }
    dLen=dEnds?j-aLen+1:limit;
    check("decay",1,true,dEnds,dLen,h.data()+aLen);
  } else {
    check("decay",1,false,false,0,NULL);
  }
  // sustain: up to its end level
  if (dEnds) {
    unsigned short term=(a2&0x4000)?0:0x7fff;
    size_t k=aLen+dLen;
    size_t s0=k;
    while (k<s0+limit && h[k-1]!=term) k++;
    bool sEnds=(h[k-1]==term);
    check("sustain",2,true,sEnds,k-s0,h.data()+s0);
  } else {
    check("sustain",2,false,false,0,NULL);
  }
  // release: keyed off on the sample after the attack peak, from full level, up to silence
  size_t ko=aEnds?aLen:0;
  std::vector<unsigned short> r(ko+limit+1);
  if (aEnds) {
    PS1SPUBridge::envelope(a1,a2,ko,r.data(),r.size());
    size_t m=ko;
    while (m<ko+limit && r[m]!=0) m++;
    bool rEnds=m<ko+limit;
    check("release",3,true,rEnds,rEnds?m-ko+1:limit,r.data()+ko);
  }
  if (verbose) {
    const char* nm[4]={"attack","decay","sustain","release"};
    for (int p=0; p<4; p++) {
      printf("%.4X %.4X %-7s reached=%d ends=%d moves=%d len=%zu (%.3f s)\n",a1,a2,nm[p],ph[p].reached,ph[p].ends,ph[p].moves,ph[p].len,(double)ph[p].len/PS1SPUBridge::RATE);
    }
  }
  return fails;
}

static int envLenArm() {
  const size_t rate=PS1SPUBridge::RATE;
  int fails=0;
  // furmilion's instrument: the attack must run past a 6 s window, and the count over 60 s
  // must equal the count over 120 s
  fails+=envLenOne(0x4A0F,0x0008,rate*60,rate*60,true);
  fails+=envLenOne(0x4A0F,0x0008,rate*6,rate*6,true);
  // and spread over the whole phase in a few levels
  fails+=envLenOne(0x4A0F,0x0008,rate*60,512,false);
  fails+=envLenOne(0x4A0F,0x0008,rate*60,2,false);
  {
    PS1SPUBridge::EnvPhase a[4], b[4];
    std::vector<unsigned short> x(rate*6);
    unsigned short* lv[4]={x.data(),x.data(),x.data(),x.data()};
    PS1SPUBridge::envelopePhases(0x4A0F,0x0008,rate*60,rate*6,lv,a);
    PS1SPUBridge::envelopePhases(0x4A0F,0x0008,rate*120,rate*6,lv,b);
    if (!(a[0].ends && b[0].ends && a[0].len==b[0].len && a[0].len>rate*6)) {
      printf("FAIL 4A0F attack: %zu over 60 s, %zu over 120 s\n",a[0].len,b[0].len);
      fails++;
    }
  }
  // fixed corners: frozen rates, exponential modes, sustain level 15, a release that holds
  const unsigned short pairs[][2]={
    {0x000F,0x0000},{0x7F0F,0x1FDF},{0x00F0,0x5FC0},{0x8000,0x8000},{0x0F80,0x40FF},
    {0x3010,0xC03F},{0x0000,0x001F},{0x1F55,0x4A28},{0xFF00,0x0000},{0x0AF5,0xE5A7}};
  for (auto& pr: pairs) {
    fails+=envLenOne(pr[0],pr[1],rate*10,rate*10,false);
    fails+=envLenOne(pr[0],pr[1],rate*10,1000,false);
  }
  // and a spread of register pairs
  unsigned int seed=0x2784;
  for (int t=0; t<120; t++) {
    seed=seed*1103515245u+12345u; unsigned short a1=(unsigned short)(seed>>8);
    seed=seed*1103515245u+12345u; unsigned short a2=(unsigned short)(seed>>8);
    fails+=envLenOne(a1,a2,rate*5,rate*5,false);
    fails+=envLenOne(a1,a2,rate*5,256,false);
  }
  // cost of the slowest envelope (every rate frozen just short of never stepping)
  {
    PS1SPUBridge::EnvPhase ph[4];
    std::vector<unsigned short> x(rate*6);
    unsigned short* lv[4]={x.data(),x.data(),x.data(),x.data()};
    for (int secs: {6,60,600}) {
      struct timespec t0, t1;
      clock_gettime(CLOCK_MONOTONIC,&t0);
      PS1SPUBridge::envelopePhases(0x7E00,0x1F9E,rate*secs,rate*6,lv,ph);
      clock_gettime(CLOCK_MONOTONIC,&t1);
      printf("cost: limit %d s, slowest envelope: %.1f ms (attack len %zu ends=%d)\n",secs,
        (t1.tv_sec-t0.tv_sec)*1000.0+(t1.tv_nsec-t0.tv_nsec)/1e6,ph[0].len,ph[0].ends);
    }
  }
  printf("envlen: %d failures\n",fails);
  return fails?1:0;
}

static int fmtArm() {
  bool sweepFmtOK=false;
  DivInstrument a;
  a.type=DIV_INS_PS1;
  a.name="psx";
  a.ps1.ar=60; a.ps1.arExp=true; a.ps1.dr=9; a.ps1.sl=5;
  a.ps1.sr=77; a.ps1.srDec=true; a.ps1.srExp=true; a.ps1.rr=21; a.ps1.rrExp=true;
  a.std.ex1Macro.len=1; a.std.ex1Macro.val[0]=PS1_SPECIAL_REVERB|PS1_SPECIAL_PMOD; a.ps1.useEnv=false;
  a.ps1.sweepL=true; a.ps1.sweepExpL=true; a.ps1.sweepDecL=false; a.ps1.sweepNegL=true; a.ps1.sweepRateL=0x2a; a.ps1.sweepStartL=33;
  // the right side is off but configured: its settings must survive the round trip
  a.ps1.sweepR=false; a.ps1.sweepExpR=false; a.ps1.sweepDecR=true; a.ps1.sweepNegR=false; a.ps1.sweepRateR=0x55; a.ps1.sweepStartR=100;
  printf("in-memory DIV_INS_PS1=%d ADSR1=%04x ADSR2=%04x\n",(int)DIV_INS_PS1,a.ps1.getADSR1(),a.ps1.getADSR2());

  SafeWriter w;
  w.init();
  a.putInsData2(&w,false);
  unsigned char* buf=w.getFinalBuf();
  size_t len=w.size();
  printf("serialized INS2 block: %u bytes\n",(unsigned)len);
  // INS2 | len(4) | version(2) | type(2) | features...
  hexdump("type field",buf,10,2);
  unsigned short fileType=buf[10]|(buf[11]<<8);
  bool typeOK=fileType==DIV_INS_FILE_PS1;
  printf("on-disk type=0x%04x (expect 0x7e00): %s\n",fileType,typeOK?"OK":"FAIL");
  size_t psOff=0, pos=12;
  while (pos+4<=len) {
    if (buf[pos]=='E' && buf[pos+1]=='N') break;
    unsigned short fl=buf[pos+2]|(buf[pos+3]<<8);
    if (buf[pos]=='p' && buf[pos+1]=='s') { psOff=pos; hexdump("\"ps\" feature",buf,pos,4+fl); }
    pos+=4+fl;
  }
  if (psOff==0) { printf("FAIL: no ps feature\n"); return 1; }

  DivInstrument b;
  {
    SafeReader r(buf,len);
    b.readInsData(r,DIV_ENGINE_VERSION,NULL);
  }
  bool rtOK=samePS1(a,b);
  printf("round trip: %s\n",rtOK?"all fields equal":"FAIL");

  // negative control: flip a bit in the ADSR1 payload (sustain level).
  std::vector<unsigned char> bad(buf,buf+len);
  bad[psOff+5]^=0x01;
  printf("negative control: flip byte @%u %02x->%02x\n",(unsigned)(psOff+5),buf[psOff+5],bad[psOff+5]);
  DivInstrument c;
  {
    SafeReader r(bad.data(),len);
    c.readInsData(r,DIV_ENGINE_VERSION,NULL);
  }
  bool caught=!samePS1(a,c);
  printf("negative control: %s\n",caught?"mismatch caught":"FAIL (not caught)");

  // a v1 payload never meant envelope off: flags bit 3 is ignored there
  std::vector<unsigned char> v1(buf,buf+len);
  v1[psOff+4]=1;
  DivInstrument e;
  {
    SafeReader r(v1.data(),len);
    e.readInsData(r,DIV_ENGINE_VERSION,NULL);
  }
  bool v1OK=e.ps1.useEnv && b.ps1.useEnv==false;
  printf("v1 payload with bit 3 set reads envelope on: %s\n",v1OK?"OK":"FAIL");

  // future version: payload v3 with extra trailing bytes must still read v2 fields
  std::vector<unsigned char> fut;
  fut.insert(fut.end(),buf,buf+psOff+2);
  unsigned short fl=buf[psOff+2]|(buf[psOff+3]<<8);
  unsigned short nfl=fl+3;
  fut.push_back(nfl&0xff); fut.push_back(nfl>>8);
  fut.insert(fut.end(),buf+psOff+4,buf+psOff+4+fl);
  fut[psOff+4]=PS1_INS_FORMAT_VERSION+1; // a future version
  fut.push_back(0xaa); fut.push_back(0xbb); fut.push_back(0xcc);
  fut.insert(fut.end(),buf+psOff+4+fl,buf+len);
  unsigned int blk=fut.size()-8; // INS2 block length field
  memcpy(&fut[4],&blk,4);
  DivInstrument d;
  {
    SafeReader r(fut.data(),fut.size());
    d.readInsData(r,DIV_ENGINE_VERSION,NULL);
  }
  bool futOK=samePS1(a,d);
  printf("future ps v%d (+3 unknown bytes): %s\n",PS1_INS_FORMAT_VERSION+1,futOK?"known fields equal, rest skipped":"FAIL");

  // version 4: sweep words at payload +10..+13 (L, R) and start levels at +14, +15. flip one byte of
  // the L word (rate bit 0): the round trip must notice
  {
    bool pos=buf[psOff+4]==4 && (buf[psOff+10]|(buf[psOff+11]<<8))==a.ps1.getSweepWord(0) &&
      (buf[psOff+12]|(buf[psOff+13]<<8))==(a.ps1.getSweepWord(1)&0x7fff) && buf[psOff+14]==33 && buf[psOff+15]==100;
    printf("v4 sweep payload: words %04x %04x starts %d %d: %s\n",buf[psOff+10]|(buf[psOff+11]<<8),buf[psOff+12]|(buf[psOff+13]<<8),buf[psOff+14],buf[psOff+15],pos?"OK":"FAIL");
    std::vector<unsigned char> sb(buf,buf+len);
    sb[psOff+10]^=0x01;
    DivInstrument sc;
    SafeReader sr(sb.data(),len);
    sc.readInsData(sr,DIV_ENGINE_VERSION,NULL);
    bool sCaught=!samePS1(a,sc);
    printf("sweep negative control: flip byte @%u: %s\n",(unsigned)(psOff+10),sCaught?"mismatch caught":"FAIL (not caught)");
    // a v3 payload (no sweep bytes, version byte 3) loads with the sweeps off and the defaults
    std::vector<unsigned char> v3(buf,buf+psOff+2);
    unsigned short fl3=(buf[psOff+2]|(buf[psOff+3]<<8))-6;
    v3.push_back(fl3&0xff); v3.push_back(fl3>>8);
    v3.insert(v3.end(),buf+psOff+4,buf+psOff+4+fl3);
    v3[psOff+4]=3;
    v3.insert(v3.end(),buf+psOff+4+fl3+6,buf+len);
    unsigned int blk3=v3.size()-8;
    memcpy(&v3[4],&blk3,4);
    DivInstrument v3i;
    SafeReader r3(v3.data(),v3.size());
    v3i.readInsData(r3,DIV_ENGINE_VERSION,NULL);
    DivInstrumentPS1 def;
    bool v3OK=!v3i.ps1.sweepL && !v3i.ps1.sweepR && v3i.ps1.sweepRateL==def.sweepRateL && v3i.ps1.sweepRateR==def.sweepRateR &&
      v3i.ps1.sweepStartL==0 && v3i.ps1.sweepStartR==0 && v3i.ps1.getADSR1()==a.ps1.getADSR1() && v3i.ps1.getADSR2()==a.ps1.getADSR2();
    printf("v3 payload loads with sweeps off, ADSR kept: %s\n",v3OK?"OK":"FAIL");
    sweepFmtOK=pos && sCaught && v3OK;
  }

  // helper mapping
  bool mapOK=insTypeFromFile(DIV_INS_FILE_PS1)==DIV_INS_PS1 &&
    insTypeToFile(DIV_INS_AMIGA)==DIV_INS_AMIGA && insTypeFromFile(DIV_INS_KLATTSCH)==DIV_INS_KLATTSCH &&
    insTypeFromFile((unsigned short)DIV_INS_PS1)!=DIV_INS_PS1 &&
    insTypeToFile(insTypeFromFile((unsigned short)DIV_INS_PS1))==(unsigned short)DIV_INS_PS1;
  printf("type helpers (upstream pass-through, foreign %d kept distinct and written back): %s\n",(int)DIV_INS_PS1,mapOK?"OK":"FAIL");

  // migration: before ps version 3 the flag byte (payload offset 5) carried bit 0 reverb,
  // bit 1 noise, bit 2 pitch mod; they load as a one-value Special macro (noise 1, reverb 2,
  // pitch mod 4). the instrument here has no macros, so the "MA" feature is absent.
  bool migOK=true;
  {
    DivInstrument m;
    m.type=DIV_INS_PS1;
    SafeWriter mw;
    mw.init();
    m.putInsData2(&mw,false);
    std::vector<unsigned char> mb(mw.getFinalBuf(),mw.getFinalBuf()+mw.size());
    mw.finish();
    size_t po=0;
    for (size_t q=12; q+4<=mb.size();) {
      if (mb[q]=='E' && mb[q+1]=='N') break;
      unsigned short ql=mb[q+2]|(mb[q+3]<<8);
      if (mb[q]=='p' && mb[q+1]=='s') po=q;
      q+=4+ql;
    }
    printf("migration: written flag byte %02x (expect 00), version %d\n",po?mb[po+9]:0xff,po?mb[po+4]:-1);
    if (!po || mb[po+9]!=0 || mb[po+4]!=PS1_INS_FORMAT_VERSION) migOK=false;
    struct { int ver, flags, wantLen, wantVal; } cases[]={
      {1,0x01,1,PS1_SPECIAL_REVERB},
      {1,0x02,1,PS1_SPECIAL_NOISE},
      {1,0x04,1,PS1_SPECIAL_PMOD},
      {2,0x07,1,PS1_SPECIAL_REVERB|PS1_SPECIAL_NOISE|PS1_SPECIAL_PMOD},
      {2,0x08,0,0}, // bit 3 (envelope off) is not a Special bit
      {1,0x00,0,0}, // negative: no flags, no macro
      {3,0x07,0,0}, // negative: version 3 ignores bits 0-2
    };
    for (auto& t: cases) {
      std::vector<unsigned char> v=mb;
      v[po+4]=t.ver;
      v[po+9]=t.flags;
      DivInstrument r;
      SafeReader rd(v.data(),v.size());
      r.readInsData(rd,DIV_ENGINE_VERSION,NULL);
      bool okc=r.std.ex1Macro.len==t.wantLen && (t.wantLen==0 || r.std.ex1Macro.val[0]==t.wantVal);
      printf("  ps v%d flags %02x -> Special len %d val %d (want len %d val %d): %s\n",t.ver,t.flags,r.std.ex1Macro.len,r.std.ex1Macro.len?r.std.ex1Macro.val[0]:0,t.wantLen,t.wantVal,okc?"OK":"FAIL");
      if (!okc) migOK=false;
    }
  }
  // an ex1 macro left over from another instrument type (PS1 playback never read it before
  // version 3): an old file replaces it with the flags' one-value macro (or nothing); a version 3
  // file keeps it as its Special macro.
  {
    DivInstrument m;
    m.type=DIV_INS_PS1;
    m.std.ex1Macro.len=2; m.std.ex1Macro.val[0]=5; m.std.ex1Macro.val[1]=3;
    m.std.dutyMacro.len=1; m.std.dutyMacro.val[0]=7;
    SafeWriter mw;
    mw.init();
    m.putInsData2(&mw,false);
    std::vector<unsigned char> mb(mw.getFinalBuf(),mw.getFinalBuf()+mw.size());
    mw.finish();
    size_t po=0;
    for (size_t q=12; q+4<=mb.size();) {
      if (mb[q]=='E' && mb[q+1]=='N') break;
      unsigned short ql=mb[q+2]|(mb[q+3]<<8);
      if (mb[q]=='p' && mb[q+1]=='s') po=q;
      q+=4+ql;
    }
    struct { int ver, flags, wantLen, wantVal; } cases[]={
      {2,0x01,1,PS1_SPECIAL_REVERB},
      {1,0x00,0,0},
      {3,0x00,2,5},
    };
    for (auto& t: cases) {
      std::vector<unsigned char> v=mb;
      if (!po) { migOK=false; break; }
      v[po+4]=t.ver;
      v[po+9]=t.flags;
      DivInstrument r;
      SafeReader rd(v.data(),v.size());
      r.readInsData(rd,DIV_ENGINE_VERSION,NULL);
      bool okc=r.std.ex1Macro.len==t.wantLen && (t.wantLen==0 || r.std.ex1Macro.val[0]==t.wantVal);
      printf("  leftover ex1 [5,3], ps v%d flags %02x -> Special len %d val %d (want len %d val %d): %s\n",t.ver,t.flags,r.std.ex1Macro.len,r.std.ex1Macro.len?r.std.ex1Macro.val[0]:0,t.wantLen,t.wantVal,okc?"OK":"FAIL");
      if (!okc) migOK=false;
      int wantDuty=(t.ver>=3)?1:0;
      bool okd=r.std.dutyMacro.len==wantDuty;
      printf("  leftover duty [7], ps v%d -> Noise Freq len %d (want %d): %s\n",t.ver,r.std.dutyMacro.len,wantDuty,okd?"OK":"FAIL");
      if (!okd) migOK=false;
    }
  }
  printf("migration: %s\n",migOK?"OK":"FAIL");
  w.finish();
  return (typeOK && rtOK && caught && v1OK && futOK && mapOK && migOK && sweepFmtOK)?0:1;
}

static double rmsOf(const std::vector<short>& v, size_t from, size_t n) {
  double s=0;
  if (from>=v.size()) return 0;
  if (from+n>v.size()) n=v.size()-from;
  for (size_t i=from; i<from+n; i++) s+=(double)v[i]*v[i];
  return n?sqrt(s/n):0;
}

// render total samples tick by tick; at sample offOffset (rounded up to a tick) send note off.
// returns the sample index at which the note off tick happened.
static size_t renderNote(DivEngine& e, DivPlatformPS1& ps1, int panL, int panR, size_t total, size_t offAt, std::vector<short>& L, std::vector<short>& R) {
  const size_t tickLen=44100/60;
  L.assign(total,0); R.assign(total,0);
  ps1.init(&e,24,44100,DivConfig());
  ps1.renderSamples(0);
  ps1.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,0));
  if (panL>=0) ps1.dispatch(DivCommand(DIV_CMD_PANNING,0,panL,panR));
  ps1.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
  size_t pos=0, offPos=0;
  bool offSent=false;
  while (pos<total) {
    if (!offSent && pos>=offAt) {
      ps1.dispatch(DivCommand(DIV_CMD_NOTE_OFF,0));
      offSent=true;
      offPos=pos;
    }
    ps1.tick(true);
    size_t n=std::min(tickLen,total-pos);
    short* bufs[2]={&L[pos],&R[pos]};
    ps1.acquire(bufs,n);
    pos+=n;
  }
  ps1.quit();
  return offPos;
}

// ---- volume sweep arm ----

static int addSample(DivEngine& e, DivSample* s);
static int addPS1Ins(DivEngine& e, int sample, bool reverb, bool noise, bool pitchMod);
static DivSample* newSample(int len, int rate);

static bool monotonic(const std::vector<short>& v, bool up) {
  for (size_t i=1; i<v.size(); i++) if (up?(v[i]<v[i-1]):(v[i]>v[i-1])) return false;
  return true;
}

static bool constant(const std::vector<short>& v) {
  for (size_t i=1; i<v.size(); i++) if (v[i]!=v[0]) return false;
  return true;
}

// sweep rate 0x30: shift 12 step 0, one step of 7 every 2 samples (a full swing in 0.21 s)
#define SWEEP_FAST 0x30

static int sweepArm(DivEngine& e, const char* wavPath) {
  const int rate=44100;
  const size_t tickLen=rate/60;
  bool ok=true;
  auto verdict=[&](const char* what, bool pass) {
    printf("  %s: %s\n",what,pass?"OK":"FAIL");
    if (!pass) ok=false;
  };

  // (1) bridge: the core's VoiceVolume
  {
    const size_t n=44100;
    std::vector<short> inc(n), dec(n), exd(n), ctl(n);
    PS1SPUBridge::sweep(0,0x8000|SWEEP_FAST,n,inc.data());
    PS1SPUBridge::sweep(0x3fff,0xa000|SWEEP_FAST,n,dec.data());
    PS1SPUBridge::sweep(0x3fff,0xe000|SWEEP_FAST,n,exd.data());
    PS1SPUBridge::sweep(0x2000,0x2000,n,ctl.data());
    printf("bridge: linear increase from 0: %d -> %d; linear decrease from full: %d -> %d; exponential decrease: %d -> %d; fixed control: %d..%d\n",
      inc[0],inc[n-1],dec[0],dec[n-1],exd[0],exd[n-1],ctl[0],ctl[n-1]);
    verdict("increase starts at 0, reaches 0x7fff, monotonic",inc[0]==0 && inc[n-1]==0x7fff && monotonic(inc,true));
    verdict("decrease starts full, reaches 0, monotonic",dec[0]>=0x7ffe && dec[n-1]==0 && monotonic(dec,false));
    int firstHalf=exd[0]-exd[n/2], secondHalf=exd[n/2]-exd[n-1];
    printf("  exponential decrease drops %d in the first half, %d in the second\n",firstHalf,secondHalf);
    verdict("exponential decrease is convex",firstHalf>secondHalf && secondHalf>0 && monotonic(exd,false));
    verdict("fixed volume control stays constant at 0x4000",constant(ctl) && ctl[0]==0x4000);
  }

  // (2) platform: instrument with sweep L on (increase from 0), sweep R off
  DivSample* smp=newSample(rate,rate);
  for (int i=0; i<rate; i++) smp->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  int ss=addSample(e,smp);
  int insSweep=addPS1Ins(e,ss,false,false,false);
  e.song.ins[insSweep]->ps1.sweepL=true;
  e.song.ins[insSweep]->ps1.sweepRateL=SWEEP_FAST;
  int insFlat=addPS1Ins(e,ss,false,false,false);
  int insHalf=addPS1Ins(e,ss,false,false,false);
  e.song.ins[insHalf]->ps1.sweepL=true;
  e.song.ins[insHalf]->ps1.sweepStartL=64;
  e.song.ins[insHalf]->ps1.sweepRateL=0x7c; // shift 31: effectively frozen at the start level

  struct Step {
    int tick;
    DivCommand cmd;
  };
  int muteOn=-1, muteOff=-1;
  auto render=[&](int ins, const std::vector<Step>& steps, size_t total, std::vector<short>& L, std::vector<short>& R) {
    L.assign(total,0); R.assign(total,0);
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,ins));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    size_t pos=0;
    int tick=0;
    while (pos<total) {
      for (const Step& st: steps) if (st.tick==tick) p.dispatch(st.cmd);
      if (tick==muteOn) p.muteChannel(0,true);
      if (tick==muteOff) p.muteChannel(0,false);
      p.tick(true);
      size_t n=std::min(tickLen,total-pos);
      short* bufs[2]={&L[pos],&R[pos]};
      p.acquire(bufs,n);
      pos+=n;
      tick++;
    }
    p.quit();
  };
  const int ticks=30;
  const size_t total=tickLen*ticks;
  std::vector<short> L, R, fL, fR;
  render(insSweep,{},total,L,R);
  render(insFlat,{},total,fL,fR);
  if (wavPath) {
    writeWav(wavPath,L,R,rate);
    String flatPath=String(wavPath)+".flat.wav";
    writeWav(flatPath.c_str(),fL,fR,rate);
  }
  auto tickRms=[&](const std::vector<short>& v, int t) { return rmsOf(v,t*tickLen,tickLen); };
  printf("platform: sweep L increase from 0 (R off), RMS per tick L:");
  for (int t=0; t<ticks; t+=3) printf(" %.0f",tickRms(L,t));
  printf("\n  R:");
  for (int t=0; t<ticks; t+=3) printf(" %.0f",tickRms(R,t));
  printf("\n  flat control L:");
  for (int t=0; t<ticks; t+=3) printf(" %.0f",tickRms(fL,t));
  printf("\n");
  bool rises=tickRms(L,0)<tickRms(L,6) && tickRms(L,6)<tickRms(L,12) && tickRms(L,12)<tickRms(L,18) && tickRms(L,2)<0.5*tickRms(L,29);
  verdict("sweep L rises from near silence to the full level",rises);
  bool flatR=true;
  for (int t=1; t<ticks; t++) if (fabs(tickRms(R,t)-tickRms(R,1))>0.03*tickRms(R,1)) flatR=false;
  verdict("sweep R off stays flat",flatR && tickRms(R,1)>1000);
  bool ctrl=true;
  for (int t=1; t<ticks; t++) if (fabs(tickRms(fL,t)-tickRms(fL,1))>0.03*tickRms(fL,1)) ctrl=false;
  verdict("control (no sweep) L stays flat at the level R holds",ctrl && fabs(tickRms(fL,1)-tickRms(R,1))<0.03*tickRms(R,1));
  verdict("sweep L ends at the control level",fabs(tickRms(L,29)-tickRms(fL,29))<0.05*tickRms(fL,29));

  // start level: 64/127 of the channel level, then frozen
  render(insHalf,{},total,L,R);
  double ratio=tickRms(L,5)/tickRms(R,5);
  printf("start level 64 with a frozen sweep: L/R RMS ratio %.3f (want %.3f)\n",ratio,64.0/127.0);
  verdict("start level is scaled like the channel volume",fabs(ratio-64.0/127.0)<0.03 && fabs(tickRms(L,25)-tickRms(L,5))<0.03*tickRms(L,5));

  // effect 20xx on a playing note: from the current (full) level, decreasing; a volume write stops it
  render(insFlat,{{10,DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST)},{20,DivCommand(DIV_CMD_VOLUME,0,100)}},total,L,R);
  printf("effect 20xx at tick 10 (decrease), volume write at tick 20, RMS per tick L:");
  for (int t=8; t<28; t+=2) printf(" %.0f",tickRms(L,t));
  printf("\n  R:");
  for (int t=8; t<28; t+=2) printf(" %.0f",tickRms(R,t));
  printf("\n");
  verdict("level before the effect is the full level",fabs(tickRms(L,9)-tickRms(fL,9))<0.03*tickRms(fL,9));
  verdict("effect starts moving the level from the current one",tickRms(L,11)<0.97*tickRms(L,9) && tickRms(L,13)<tickRms(L,11) && tickRms(L,15)<tickRms(L,13));
  bool stopped=tickRms(L,22)>0 && fabs(tickRms(L,24)-tickRms(L,22))<0.03*tickRms(L,22) && fabs(tickRms(L,28)-tickRms(L,22))<0.03*tickRms(L,22);
  verdict("volume column write at tick 20 stops the sweep (L flat again, back up to 100/127)",stopped && tickRms(L,22)>tickRms(L,19));
  verdict("effect leaves R alone until the volume write",fabs(tickRms(R,17)-tickRms(R,9))<0.03*tickRms(R,9));

  // a volume write equal to the current volume (127) still ends the sweep
  render(insFlat,{{10,DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST)},{20,DivCommand(DIV_CMD_VOLUME,0,127)}},total,L,R);
  verdict("volume write of the unchanged level at tick 20 stops the sweep (L back to full)",fabs(tickRms(L,22)-tickRms(fL,22))<0.03*tickRms(fL,22) && fabs(tickRms(L,28)-tickRms(L,22))<0.03*tickRms(L,22));
  // the same with a slow looping Volume macro (speed 16, no linger): between its steps it stays
  // active (has) without a new value (had)
  {
    int insMac=addPS1Ins(e,ss,false,false,false);
    DivInstrumentMacro& vm=e.song.ins[insMac]->std.volMacro;
    vm.len=2; vm.val[0]=127; vm.val[1]=127; vm.loop=0; vm.speed=16;
    // macro steps land on ticks 0, 16, 32: the sweep starts after the tick 16 step, the volume
    // write comes at tick 20, and ticks 22-28 are read before the step at 32
    // without linger (a song compatibility flag) the macro reports no value between steps
    bool linger=e.song.compatFlags.volMacroLinger;
    e.song.compatFlags.volMacroLinger=false;
    render(insMac,{{17,DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST)},{20,DivCommand(DIV_CMD_VOLUME,0,127)}},total,L,R);
    e.song.compatFlags.volMacroLinger=linger;
    verdict("with a Volume macro between steps, the volume write still stops the sweep",fabs(tickRms(L,22)-tickRms(fL,22))<0.03*tickRms(fL,22) && fabs(tickRms(L,28)-tickRms(L,22))<0.03*tickRms(L,22));
    // a different level written between macro steps lands at once, scaled by the macro
    e.song.compatFlags.volMacroLinger=false;
    render(insMac,{{17,DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST)},{20,DivCommand(DIV_CMD_VOLUME,0,64)}},total,L,R);
    e.song.compatFlags.volMacroLinger=linger;
    double r64=tickRms(L,22)/tickRms(fL,22);
    printf("volume 64 between macro steps: L/flat %.3f (want %.3f)\n",r64,64.0/127.0);
    verdict("with a Volume macro between steps, a volume write of 64 stops the sweep at 64",fabs(r64-64.0/127.0)<0.03 && fabs(tickRms(L,28)-tickRms(L,22))<0.03*tickRms(L,22));
  }

  // a sweep requested while the channel is muted starts when it is unmuted
  muteOn=5; muteOff=14;
  render(insFlat,{{10,DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST)}},total,L,R);
  muteOn=muteOff=-1;
  verdict("muted channel is silent",tickRms(L,12)<0.01*tickRms(fL,12));
  verdict("sweep queued during the mute runs after unmute (L falls, R stays full)",tickRms(L,16)>0 && tickRms(L,22)<0.9*tickRms(L,16) && fabs(tickRms(R,22)-tickRms(fR,22))<0.03*tickRms(fR,22));

  // the right side, exponential, 22xx/23xx: moves R, not L
  render(insFlat,{{10,DivCommand(DIV_CMD_PS1_SWEEP_R_EXP,0,0x80|SWEEP_FAST)}},total,L,R);
  verdict("23xx moves R and leaves L flat",tickRms(R,25)<0.9*tickRms(R,9) && fabs(tickRms(L,25)-tickRms(L,9))<0.03*tickRms(L,9));
  printf("sweep: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

// ---- reverb / noise / pitch modulation arms ----

struct NoteOn {
  int ch, ins, note;
};

// fresh instance with the given system flags; optional 1Dxx (noise clock) before the notes;
// all notes keyed on the first tick; total samples rendered tick by tick.
static void renderSeq(DivEngine& e, const DivConfig& flags, const std::vector<NoteOn>& ons, int noiseFreq, size_t total, std::vector<short>& L, std::vector<short>& R) {
  const size_t tickLen=44100/60;
  L.assign(total,0); R.assign(total,0);
  DivPlatformPS1 p;
  p.init(&e,24,44100,flags);
  p.renderSamples(0);
  if (noiseFreq>=0) p.dispatch(DivCommand(DIV_CMD_STD_NOISE_FREQ,0,noiseFreq));
  for (const NoteOn& n: ons) {
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,n.ch,n.ins));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,n.ch,n.note));
  }
  size_t pos=0;
  while (pos<total) {
    p.tick(true);
    size_t n=std::min(tickLen,total-pos);
    short* bufs[2]={&L[pos],&R[pos]};
    p.acquire(bufs,n);
    pos+=n;
  }
  p.quit();
}

static int addSample(DivEngine& e, DivSample* s) {
  e.song.sample.push_back(s);
  e.song.sampleLen=e.song.sample.size();
  return e.song.sampleLen-1;
}

static int addPS1Ins(DivEngine& e, int sample, bool reverb, bool noise, bool pitchMod) {
  DivInstrument* ins=new DivInstrument;
  ins->type=DIV_INS_PS1;
  ins->amiga.initSample=sample;
  int bits=(noise?PS1_SPECIAL_NOISE:0)|(reverb?PS1_SPECIAL_REVERB:0)|(pitchMod?PS1_SPECIAL_PMOD:0);
  if (bits) {
    ins->std.ex1Macro.len=1;
    ins->std.ex1Macro.val[0]=bits;
  }
  e.song.ins.push_back(ins);
  e.song.insLen=e.song.ins.size();
  return e.song.insLen-1;
}

static DivSample* newSample(int len, int rate) {
  DivSample* s=new DivSample;
  s->depth=DIV_SAMPLE_DEPTH_16BIT;
  s->centerRate=rate;
  s->init(len);
  return s;
}

static size_t lastNonZero(const std::vector<short>& L, const std::vector<short>& R) {
  size_t last=0;
  for (size_t i=0; i<L.size(); i++) if (L[i]!=0 || R[i]!=0) last=i;
  return last;
}

static int reverbArm(DivEngine& e) {
  const int rate=44100;
  // 10 ms decaying noise burst, one-shot: the dry note is over after 10 ms.
  DivSample* b=newSample(441,rate);
  unsigned int lcg=1;
  for (int i=0; i<441; i++) {
    lcg=lcg*1103515245+12345;
    b->data16[i]=(short)((((int)((lcg>>16)&0x7fff))-16384)*(441-i)/441);
  }
  int sb=addSample(e,b);
  int insRev=addPS1Ins(e,sb,true,false,false);
  int insDry=addPS1Ins(e,sb,false,false,false);
  const size_t total=rate*8;
  std::vector<short> L, R;
  bool ok=true;

  // dry end: the last nonzero sample with reverb off.
  DivConfig off;
  renderSeq(e,off,{{0,insRev,108}},-1,total,L,R);
  size_t dryEnd=lastNonZero(L,R);
  double offTail=rmsOf(L,dryEnd+rate/5,rate*3/10)+rmsOf(R,dryEnd+rate/5,rate*3/10);
  printf("reverb off (preset 0, ins reverb flag on): dry ends at %.1f ms; RMS(L)+RMS(R) 200-500 ms after = %.3f\n",1000.0*dryEnd/rate,offTail);
  if (offTail!=0) ok=false;

  for (int preset: {1,5,7,2}) {
    DivConfig f;
    f.set("reverbPreset",preset);
    renderSeq(e,f,{{0,insRev,108}},-1,total,L,R);
    double w[3];
    for (int k=0; k<3; k++) w[k]=rmsOf(L,dryEnd+rate/5+k*rate/10,rate/10);
    double tail=rmsOf(L,dryEnd+rate/5,rate*3/10);
    // tail length: first 50 ms window (after the dry end) whose RMS is under 1/1000 (-60 dB)
    // of the loudest 50 ms window, and the last nonzero output sample.
    double peakW=0;
    size_t peakPos=dryEnd;
    for (size_t pos=dryEnd; pos+rate/20<=total; pos+=rate/20) {
      double r=rmsOf(L,pos,rate/20);
      if (r>peakW) { peakW=r; peakPos=pos; }
    }
    size_t t60=0;
    for (size_t pos=peakPos; pos+rate/20<=total; pos+=rate/20) {
      if (rmsOf(L,pos,rate/20)<peakW/1000) { t60=pos; break; }
    }
    size_t last=lastNonZero(L,R);
    printf("reverb %-13s (size %05x): tail RMS 200-500 ms=%.1f [200-300 %.1f, 300-400 %.1f, 400-500 %.1f]; -60 dB at %s%.0f ms; last nonzero %.0f ms%s\n",
      DivPlatformPS1::reverbPresetName(preset),DivPlatformPS1::reverbSize(preset),tail,w[0],w[1],w[2],
      t60?"":">",1000.0*((t60?t60:total)-dryEnd)/rate,1000.0*(last-dryEnd)/rate,(last>=total-1)?" (still sounding at end)":"");
    if (!(tail>0 && w[0]>w[1] && w[1]>w[2])) ok=false;
  }
  // negative control: preset on, instrument reverb flag off.
  {
    DivConfig f;
    f.set("reverbPreset",5);
    renderSeq(e,f,{{0,insDry,108}},-1,total,L,R);
    double t=rmsOf(L,dryEnd+rate/5,rate*3/10)+rmsOf(R,dryEnd+rate/5,rate*3/10);
    printf("reverb Hall, ins reverb flag off: RMS 200-500 ms after = %.3f\n",t);
    if (t!=0) ok=false;
  }
  printf("reverb arm: %s\n",ok?"OK":"FAIL");
  return ok?0:1;
}

// in-place radix-2 FFT
static void fft(std::vector<double>& re, std::vector<double>& im) {
  const size_t n=re.size();
  for (size_t i=1, j=0; i<n; i++) {
    size_t bit=n>>1;
    for (; j&bit; bit>>=1) j^=bit;
    j^=bit;
    if (i<j) { std::swap(re[i],re[j]); std::swap(im[i],im[j]); }
  }
  for (size_t len=2; len<=n; len<<=1) {
    double a=-2.0*M_PI/len;
    for (size_t i=0; i<n; i+=len) {
      for (size_t k=0; k<len/2; k++) {
        double wr=cos(a*k), wi=sin(a*k);
        double xr=re[i+k+len/2]*wr-im[i+k+len/2]*wi;
        double xi=re[i+k+len/2]*wi+im[i+k+len/2]*wr;
        re[i+k+len/2]=re[i+k]-xr; im[i+k+len/2]=im[i+k]-xi;
        re[i+k]+=xr; im[i+k]+=xi;
      }
    }
  }
}

// averaged Hann-windowed power spectrum (4096 bins) of [from,from+frames*4096)
static void spectrum(const std::vector<short>& x, size_t from, int frames, double& flatness, double& centroid, double& peakHz, double& peakShare) {
  const size_t n=4096;
  std::vector<double> P(n/2,0.0);
  for (int f=0; f<frames; f++) {
    std::vector<double> re(n), im(n,0.0);
    for (size_t i=0; i<n; i++) re[i]=x[from+f*n+i]*(0.5-0.5*cos(2.0*M_PI*i/(n-1)));
    fft(re,im);
    for (size_t k=0; k<n/2; k++) P[k]+=re[k]*re[k]+im[k]*im[k];
  }
  double logSum=0, sum=0, fSum=0, best=0;
  size_t bestK=1;
  for (size_t k=1; k<n/2; k++) {
    double p=P[k]+1e-9;
    logSum+=log(p); sum+=p; fSum+=p*k*44100.0/n;
    if (p>best) { best=p; bestK=k; }
  }
  const double m=n/2-1;
  flatness=exp(logSum/m)/(sum/m);
  centroid=fSum/sum;
  peakHz=bestK*44100.0/n;
  double near=0;
  for (size_t k=(bestK>3?bestK-3:1); k<=bestK+3 && k<n/2; k++) near+=P[k];
  peakShare=near/sum;
}

static int noiseArm(DivEngine& e) {
  const int rate=44100;
  DivSample* s=newSample(rate,rate);
  for (int i=0; i<rate; i++) s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  int ss=addSample(e,s);
  int insNoise=addPS1Ins(e,ss,false,true,false);
  int insTone=addPS1Ins(e,ss,false,false,false);
  std::vector<short> L, R;
  double fl, ce, pk, sh;
  bool ok=true;
  renderSeq(e,DivConfig(),{{0,insTone,108}},-1,rate/2,L,R);
  spectrum(L,rate/10,4,fl,ce,pk,sh);
  printf("noise flag off: flatness=%.4f centroid=%.0f Hz peak=%.0f Hz (share of energy within +-3 bins: %.3f)\n",fl,ce,pk,sh);
  if (!(sh>0.9 && fabs(pk-1000)<20)) ok=false;
  double lastCe=0;
  for (int nf: {-1,0x08,0x18,0x28,0x38,0x3f}) {
    renderSeq(e,DivConfig(),{{0,insNoise,108}},nf,rate/2,L,R);
    spectrum(L,rate/10,4,fl,ce,pk,sh);
    printf("noise flag on, clock %s%02x: flatness=%.4f centroid=%.0f Hz peak share=%.3f RMS=%.1f\n",nf<0?"default ":"",nf<0?0x20:nf,fl,ce,sh,rmsOf(L,rate/10,rate/4));
    if (nf>=0) {
      if (ce<=lastCe) ok=false;
      lastCe=ce;
    }
    // broadband from the default (mid) clock up; the lowest clocks step the LFSR only a few
    // times in the window, so their energy sits near DC.
    if ((nf<0 || nf>=0x20) && sh>0.5) ok=false;
  }
  printf("noise arm: %s\n",ok?"OK":"FAIL");
  return ok?0:1;
}

// instantaneous frequency of the left channel from rising zero crossings (linearly
// interpolated), averaged over 10 ms windows; min/max over [from,to).
static void freqRange(const std::vector<short>& x, size_t from, size_t to, double& fMin, double& fMax) {
  const int rate=44100;
  std::vector<double> xs;
  for (size_t i=from+1; i<to; i++) {
    if (x[i-1]<0 && x[i]>=0) xs.push_back((i-1)+(double)(-x[i-1])/(double)(x[i]-x[i-1]));
  }
  fMin=1e9; fMax=0;
  const double win=rate/100.0;
  size_t j=0;
  for (double t=from; t+win<=to; t+=win) {
    while (j<xs.size() && xs[j]<t) j++;
    size_t k=j;
    while (k+1<xs.size() && xs[k+1]<t+win) k++;
    if (k<=j) continue;
    double f=(double)(k-j)*rate/(xs[k]-xs[j]);
    fMin=std::min(fMin,f); fMax=std::max(fMax,f);
  }
}

static int pmodArm(DivEngine& e) {
  const int rate=44100;
  DivSample* c=newSample(rate,rate);
  for (int i=0; i<rate; i++) c->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  int sc=addSample(e,c);
  // modulator: 5 Hz sine, one second looped (5 whole cycles)
  DivSample* m=newSample(rate,rate);
  for (int i=0; i<rate; i++) m->data16[i]=(short)round(16000.0*sin(2.0*M_PI*5.0*i/rate));
  m->loop=true; m->loopStart=0; m->loopEnd=rate; m->loopMode=DIV_SAMPLE_LOOP_FORWARD;
  int sm=addSample(e,m);
  int insMod=addPS1Ins(e,sm,false,false,false);
  int insCarPM=addPS1Ins(e,sc,false,false,true);
  int insCar=addPS1Ins(e,sc,false,false,false);
  std::vector<short> L, R;
  double lo, hi, lo0, hi0, loV0, hiV0;
  renderSeq(e,DivConfig(),{{0,insMod,108},{1,insCar,108}},-1,rate*3/4,L,R);
  freqRange(L,rate/10,rate*7/10,lo0,hi0);
  printf("pitch mod off (voice 0 5 Hz sine, voice 1 1 kHz): voice-1 frequency over 10 ms windows min=%.1f max=%.1f Hz\n",lo0,hi0);
  renderSeq(e,DivConfig(),{{0,insMod,108},{1,insCarPM,108}},-1,rate*3/4,L,R);
  freqRange(L,rate/10,rate*7/10,lo,hi);
  printf("pitch mod on  (voice 1 PMON): min=%.1f max=%.1f Hz\n",lo,hi);
  // voice 0 cannot be modulated: the flag on voice 0 alone must change nothing.
  renderSeq(e,DivConfig(),{{0,insCarPM,108}},-1,rate*3/4,L,R);
  freqRange(L,rate/10,rate*7/10,loV0,hiV0);
  printf("pitch mod flag on voice 0 (ignored): min=%.1f max=%.1f Hz\n",loV0,hiV0);
  // without modulation the spread is the estimator's own (+-1 crossing per 10 ms window).
  bool ok=(hi0-lo0)<20 && (hi-lo)>200 && (hiV0-loV0)<20;
  printf("pitch mod arm: %s\n",ok?"OK":"FAIL");
  return ok?0:1;
}

// ---- Special / Noise Freq macro arm ----

static void setMacro(DivInstrumentMacro& m, const std::vector<int>& v) {
  m.len=v.size();
  for (size_t i=0; i<v.size(); i++) m.val[i]=v[i];
}

// voice-mask bit and noise clock as last written, from the platform's register pool
static int maskBit(DivPlatformPS1& p, unsigned int regLo, int ch) {
  const unsigned short* r=(const unsigned short*)p.getRegisterPool();
  unsigned int m=r[(regLo-0xc00)>>1]|((unsigned int)r[(regLo+2-0xc00)>>1]<<16);
  return (m>>ch)&1;
}
static int noiseClock(DivPlatformPS1& p) {
  const unsigned short* r=(const unsigned short*)p.getRegisterPool();
  return (r[(0xdaa-0xc00)>>1]>>8)&0x3f;
}

static int specialArm(DivEngine& e, const char* wavPath) {
  const int rate=44100;
  const size_t tickLen=rate/60;
  bool ok=true;
  DivSample* s=newSample(rate,rate);
  for (int i=0; i<rate; i++) s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  int ss=addSample(e,s);

  // (1) noise -> tone snare: 8 ticks of noise, then the sample. negative control: the same
  // instrument with no Special macro is the sample from the start.
  int insSnare=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insSnare]->std.ex1Macro,{1,1,1,1,1,1,1,1,0});
  int insTone=addPS1Ins(e,ss,false,false,false);
  std::vector<short> L, R;
  double fl, ce, pk, sh;
  // a bright noise clock: at the default (0x20) the LFSR steps slowly enough that most of the
  // energy of 93 ms lands in the lowest bins and reads as one peak.
  renderSeq(e,DivConfig(),{{0,insSnare,108}},0x3c,rate/2,L,R);
  if (wavPath) writeWav(wavPath,L,R,rate);
  spectrum(L,0,1,fl,ce,pk,sh);
  printf("snare (Special 1x8 then 0): 0-93 ms flatness=%.4f centroid=%.0f Hz peak=%.0f Hz share=%.3f\n",fl,ce,pk,sh);
  bool noiseHead=sh<0.5;
  spectrum(L,9*tickLen,3,fl,ce,pk,sh);
  printf("snare: from tick 9, 279 ms: peak=%.0f Hz share=%.3f\n",pk,sh);
  bool toneTail=sh>0.9 && fabs(pk-1000)<20;
  renderSeq(e,DivConfig(),{{0,insTone,108}},0x3c,rate/2,L,R);
  spectrum(L,0,1,fl,ce,pk,sh);
  printf("no Special macro (control): 0-93 ms peak=%.0f Hz share=%.3f\n",pk,sh);
  bool ctrlTone=sh>0.9 && fabs(pk-1000)<20;
  printf("  noise head %s, tone tail %s, control tone %s\n",noiseHead?"OK":"FAIL",toneTail?"OK":"FAIL",ctrlTone?"OK":"FAIL");
  if (!(noiseHead && toneTail && ctrlTone)) ok=false;

  // (2) pitch mod switched on mid-note: voice 1 carrier, voice 0 a 5 Hz modulator. 30 ticks
  // without, then PMON on.
  DivSample* m=newSample(rate,rate);
  for (int i=0; i<rate; i++) m->data16[i]=(short)round(16000.0*sin(2.0*M_PI*5.0*i/rate));
  m->loop=true; m->loopStart=0; m->loopEnd=rate; m->loopMode=DIV_SAMPLE_LOOP_FORWARD;
  int sm=addSample(e,m);
  int insMod=addPS1Ins(e,sm,false,false,false);
  int insCar=addPS1Ins(e,ss,false,false,false);
  {
    std::vector<int> v(31,0);
    v[30]=PS1_SPECIAL_PMOD;
    setMacro(e.song.ins[insCar]->std.ex1Macro,v);
  }
  renderSeq(e,DivConfig(),{{0,insMod,108},{1,insCar,108}},-1,rate*3/2,L,R);
  double lo0, hi0, lo1, hi1;
  freqRange(L,2*tickLen,28*tickLen,lo0,hi0);
  freqRange(L,32*tickLen,rate*7/5,lo1,hi1);
  printf("pitch mod on at tick 30: ticks 2-28 voice-1 frequency %.1f..%.1f Hz, after tick 32 %.1f..%.1f Hz\n",lo0,hi0,lo1,hi1);
  if (!((hi0-lo0)<20 && (hi1-lo1)>200)) ok=false;

  // (3) register level: Special 1,2,4,0 on voice 3 sets NON, EON, PMON in turn, live; the same
  // macro on voice 0 never sets PMON (voice 0 cannot be modulated).
  int insSeq=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insSeq]->std.ex1Macro,{PS1_SPECIAL_NOISE,PS1_SPECIAL_REVERB,PS1_SPECIAL_PMOD,0});
  // (4) Noise Freq: voice 0 writes 08 then 38, voice 1 writes 18 once. voices are ticked
  // 0..23, so tick 1 ends with voice 1's 18 and tick 2 with voice 0's 38.
  int insNf0=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insNf0]->std.dutyMacro,{0x08,0x38});
  int insNf1=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insNf1]->std.dutyMacro,{0x18});
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    short bl[tickLen], br[tickLen];
    short* bufs[2]={bl,br};
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insSeq));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insSeq));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    const int want[4][3]={{1,0,0},{0,1,0},{0,0,1},{0,0,0}};
    for (int t=0; t<4; t++) {
      p.tick(true);
      p.acquire(bufs,tickLen);
      int n=maskBit(p,0xd94,3), rv=maskBit(p,0xd98,3), pm=maskBit(p,0xd90,3), pm0=maskBit(p,0xd90,0);
      // the pattern view's "mod" bracket (getPaired) follows PMON: voice 3 -> 2, never voice 0
      std::vector<DivChannelPair> pr3, pr0;
      p.getPaired(3,pr3);
      p.getPaired(0,pr0);
      int pair3=pr3.empty()?-1:pr3[0].pairs[0];
      bool okt=n==want[t][0] && rv==want[t][1] && pm==want[t][2] && pm0==0 && pair3==(want[t][2]?2:-1) && pr0.empty();
      printf("Special tick %d: voice 3 NON=%d EON=%d PMON=%d pair=%d, voice 0 PMON=%d pairs=%d: %s\n",t+1,n,rv,pm,pair3,pm0,(int)pr0.size(),okt?"OK":"FAIL");
      if (!okt) ok=false;
    }
    p.quit();
  }
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    short bl[tickLen], br[tickLen];
    short* bufs[2]={bl,br};
    int before=noiseClock(p);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insNf0));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,1,insNf1));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,1,108));
    int got[3];
    for (int t=0; t<3; t++) {
      p.tick(true);
      p.acquire(bufs,tickLen);
      got[t]=noiseClock(p);
    }
    printf("Noise Freq: before %02x, ticks 1-3: %02x %02x %02x (want 18 38 38)\n",before,got[0],got[1],got[2]);
    if (!(before==PS1_NOISE_DEFAULT && got[0]==0x18 && got[1]==0x38 && got[2]==0x38)) ok=false;
    p.quit();
  }
  {
    // negative control: no Noise Freq macro leaves the clock at its reset value
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    short bl[tickLen], br[tickLen];
    short* bufs[2]={bl,br};
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insTone));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    for (int t=0; t<3; t++) { p.tick(true); p.acquire(bufs,tickLen); }
    printf("no Noise Freq macro (control): clock %02x (want %02x)\n",noiseClock(p),PS1_NOISE_DEFAULT);
    if (noiseClock(p)!=PS1_NOISE_DEFAULT) ok=false;
    p.quit();
  }
  // an LFO-mode Special macro (square, bottom 0, top 4, speed 0, phase 512) emits 4 on every
  // tick: the exports must read what it emits, not its parameters in val[]
  {
    DivInstrument li;
    li.type=DIV_INS_PS1;
    DivInstrumentMacro& m=li.std.ex1Macro;
    m.open=2<<1; m.len=16;
    m.val[0]=0; m.val[1]=4; m.val[11]=0; m.val[12]=2; m.val[13]=512;
    int a=ps1SpecialAny(&li), f=ps1SpecialFirst(&li);
    bool st=ps1SpecialStatic(&li);
    printf("LFO square Special: any %d first %d static %d (want 4 4 1)\n",a,f,st?1:0);
    bool lok=(a==4 && f==4 && st);
    printf("LFO-mode Special macro exports what it emits: %s\n",lok?"OK":"FAIL");
    if (!lok) ok=false;
  }
  printf("special arm: %s\n",ok?"OK":"FAIL");
  return ok?0:1;
}

// ---- 11xx/12xx/13xx toggle effects arm ----

static int fxToggleArm(DivEngine& e) {
  const int rate=44100;
  const size_t tickLen=rate/60;
  bool ok=true;
  DivSample* s=newSample(rate,rate);
  for (int i=0; i<rate; i++) s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  int ss=addSample(e,s);
  int insPlain=addPS1Ins(e,ss,false,false,false);
  int insRvb=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insRvb]->std.ex1Macro,{PS1_SPECIAL_REVERB});
  int insSeq=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insSeq]->std.ex1Macro,{PS1_SPECIAL_NOISE,PS1_SPECIAL_REVERB});
  short bl[tickLen], br[tickLen];
  short* bufs[2]={bl,br};
  auto step=[&](DivPlatformPS1& p) { p.tick(true); p.acquire(bufs,tickLen); };
  auto check=[&](DivPlatformPS1& p, int ch, int n, int rv, int pm, const char* what) {
    int gn=maskBit(p,0xd94,ch), grv=maskBit(p,0xd98,ch), gpm=maskBit(p,0xd90,ch);
    bool o=gn==n && grv==rv && gpm==pm;
    printf("%s: voice %d NON=%d EON=%d PMON=%d (want %d %d %d): %s\n",what,ch,gn,grv,gpm,n,rv,pm,o?"OK":"FAIL");
    if (!o) ok=false;
  };
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insPlain));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    step(p);
    check(p,3,0,0,0,"plain note, no effect (control)");
    p.dispatch(DivCommand(DIV_CMD_STD_NOISE_MODE,3,1));
    step(p);
    check(p,3,1,0,0,"11 01 mid-note");
    p.dispatch(DivCommand(DIV_CMD_SNES_ECHO,3,0x40));
    step(p);
    check(p,3,1,1,0,"12 40 mid-note");
    p.dispatch(DivCommand(DIV_CMD_SNES_PITCH_MOD,3,1));
    step(p);
    check(p,3,1,1,1,"13 01 mid-note");
    p.dispatch(DivCommand(DIV_CMD_STD_NOISE_MODE,3,0));
    step(p);
    check(p,3,0,1,1,"11 00 mid-note");
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,96));
    step(p);
    check(p,3,0,1,1,"next note keeps 12/13");
    // voice 0 cannot be pitch-modulated, effect or not
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insPlain));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    p.dispatch(DivCommand(DIV_CMD_SNES_PITCH_MOD,0,1));
    step(p);
    check(p,0,0,0,0,"13 01 on voice 0");
    // a reset forgets the effect state
    p.reset();
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insPlain));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    step(p);
    check(p,3,0,0,0,"after reset");
    p.quit();
  }
  {
    // the Special macro overrides the channel state from its first tick...
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insRvb));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    step(p);
    check(p,3,0,1,0,"Special macro {reverb}, no effect (control)");
    // ...but an effect on the note's own row wins over that first step
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    p.dispatch(DivCommand(DIV_CMD_SNES_ECHO,3,0));
    step(p);
    check(p,3,0,0,0,"Special macro {reverb} + 12 00 on the note row");
    step(p);
    check(p,3,0,0,0,"  one tick later (macro has no new step)");
    // and the macro's later steps win over an earlier effect
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insSeq));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    p.dispatch(DivCommand(DIV_CMD_STD_NOISE_MODE,3,0));
    step(p);
    check(p,3,0,0,0,"Special macro {noise,reverb} + 11 00, tick 1");
    step(p);
    check(p,3,0,1,0,"  tick 2 (macro step 2)");
    p.quit();
  }
  {
    // a seek: the replay runs with register writes skipped, then forceIns. the effects set
    // during it (and 1Dxx) must reach the registers when playback resumes.
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.setSkipRegisterWrites(true);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insPlain));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    p.dispatch(DivCommand(DIV_CMD_STD_NOISE_MODE,3,1));
    p.dispatch(DivCommand(DIV_CMD_SNES_ECHO,3,1));
    p.dispatch(DivCommand(DIV_CMD_SNES_PITCH_MOD,3,1));
    p.dispatch(DivCommand(DIV_CMD_STD_NOISE_FREQ,3,0x2a));
    step(p);
    p.setSkipRegisterWrites(false);
    p.forceIns();
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,96));
    step(p);
    check(p,3,1,1,1,"after a seek that set 11/12/13");
    bool nc=noiseClock(p)==0x2a;
    printf("  noise clock after the seek %02x (want 2a): %s\n",noiseClock(p),nc?"OK":"FAIL");
    if (!nc) ok=false;
    p.quit();
  }
  printf("fxtoggle arm: %s\n",ok?"OK":"FAIL");
  return ok?0:1;
}

static bool fileBytes(const char* path, std::vector<unsigned char>& out);

// 11xx-13xx through the playback engine on a real song: 11 01 on channel 0's first note row must
// set NON, and 12 00 must clear EON, which keynote's instruments turn on with their Special macro
// (so it is cleared on that row and back with the next note). the same song without the effect is
// the control.
static int fxSongRun(const char* songPath, int fx, int fxVal, unsigned int regLo, int& seen, int& note) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return -1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return -1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return -1; }
  if (e.song.system[0]!=DIV_SYSTEM_PS1) { printf("chip 0 is not PS1\n"); return -1; }
  DivPattern* pat=e.curSubSong->pat[0].getPattern(e.curSubSong->orders.ord[0][0],true);
  note=-1;
  for (int r=0; r<e.curSubSong->patLen; r++) if (pat->newData[r][DIV_PAT_NOTE]>=0 && pat->newData[r][DIV_PAT_NOTE]<180) { note=r; break; }
  if (note<0) { printf("no note on channel 0 in order 0\n"); return -1; }
  if (fx>=0) {
    pat->newData[note][DIV_PAT_FX(0)]=fx;
    pat->newData[note][DIV_PAT_FXVAL(0)]=fxVal;
  }
  e.play();
  float bl[512], br[512];
  float* outs[2]={bl,br};
  seen=0;
  for (int i=0; i<400; i++) {
    e.nextBuf(NULL,outs,0,2,512);
    const unsigned short* r=(const unsigned short*)e.getDispatch(0)->getRegisterPool();
    if (r[(regLo-0xc00)>>1]&1) seen++;
  }
  return 0;
}

static int fxSongArm(const char* songPath) {
  bool ok=true;
  const struct { int fx, val; unsigned int reg; const char* name; } t[2]={{0x11,1,0xd94,"NON"},{0x12,0,0xd98,"EON"}};
  for (int k=0; k<2; k++) {
    int on=0, off=0, rowOn=-1, rowOff=-1;
    if (fxSongRun(songPath,t[k].fx,t[k].val,t[k].reg,on,rowOn)<0) { ok=false; break; }
    if (fxSongRun(songPath,-1,0,t[k].reg,off,rowOff)<0) { ok=false; break; }
    bool o=t[k].val?(on>0 && off==0):(on<off && on>0);
    printf("%02X%02X on channel 0 row %d: %s bit 0 set in %d of 400 buffers; without it (control) %d: %s\n",t[k].fx,t[k].val,rowOn,t[k].name,on,off,o?"OK":"FAIL");
    if (!o) ok=false;
  }
  finishLogFile();
  printf("fxsong arm: %s\n",ok?"OK":"FAIL");
  fflush(stdout);
  _exit(ok?0:1);
}

// readable reverb register labels: 32 distinct non-empty labels and psx-spx descriptions, and
// out-of-range indices answer "?"
static int rvbNamesArm() {
  bool ok=true;
  std::set<String> seen;
  for (int i=0; i<32; i++) {
    const char* l=DivPlatformPS1::reverbRegLabel(i);
    const char* d=DivPlatformPS1::reverbRegDoc(i);
    printf("%08X %-7s %-20s %s\n",0x1f801dc0+i*2,DivPlatformPS1::reverbRegName(i),l,d);
    if (!l[0] || !d[0] || !strcmp(l,"?") || !strcmp(d,"?") || seen.count(l)) ok=false;
    seen.insert(l);
  }
  if (strcmp(DivPlatformPS1::reverbRegLabel(32),"?") || strcmp(DivPlatformPS1::reverbRegLabel(-1),"?") || strcmp(DivPlatformPS1::reverbRegDoc(32),"?")) ok=false;
  printf("rvbnames: %d distinct labels: %s\n",(int)seen.size(),ok?"OK":"FAIL");
  return ok?0:1;
}

// ---- channel mode hints arm ----

static const char* hintName(const char* h) {
  if (h==NULL) return "(null)";
  if (!strcmp(h,ICON_FUR_ADSR_A)) return "A";
  if (!strcmp(h,ICON_FUR_ADSR_D)) return "D";
  if (!strcmp(h,ICON_FUR_ADSR_S)) return "S";
  if (!strcmp(h,ICON_FUR_ADSR_R)) return "R(adsr)";
  if (!strcmp(h,ICON_FUR_VOL_DIRECT)) return "DIRECT";
  if (!strcmp(h,ICON_FUR_DEC_LINEAR)) return "DEC_LINEAR";
  if (!strcmp(h,ICON_FUR_DEC_EXP)) return "DEC_EXP";
  if (!strcmp(h,ICON_FUR_INC_LINEAR)) return "INC_LINEAR";
  if (!strcmp(h,ICON_FUR_INC_BENT)) return "INC_BENT";
  if (!h[0]) return "\"\"";
  return h;
}

static int hintsArm(DivEngine& e) {
  const int rate=44100;
  const size_t tickLen=rate/60;
  bool ok=true;
  auto check=[&](const char* what, bool pass) {
    printf("  %s: %s\n",what,pass?"OK":"FAIL");
    if (!pass) ok=false;
  };
  short bl[tickLen], br[tickLen];
  short* bufs[2]={bl,br};
  auto step=[&](DivPlatformPS1& p) { p.tick(true); p.acquire(bufs,tickLen); };
  auto is=[](const DivChannelModeHints& h, int slot, const char* want, int type) {
    return h.hint[slot]!=NULL && !strcmp(h.hint[slot],want) && h.type[slot]==type;
  };

  // a looping tone so the voice runs until it is keyed off
  DivSample* s=newSample(rate,rate);
  for (int i=0; i<rate; i++) s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  s->loop=true; s->loopStart=0; s->loopEnd=rate; s->loopMode=DIV_SAMPLE_LOOP_FORWARD;
  int ss=addSample(e,s);

  // (1) ADSR phase: slow attack, short decay to a mid sustain level, medium release
  int insEnv=addPS1Ins(e,ss,false,false,false);
  e.song.ins[insEnv]->ps1.ar=0x30;
  e.song.ins[insEnv]->ps1.dr=11;
  e.song.ins[insEnv]->ps1.sl=4;
  e.song.ins[insEnv]->ps1.rr=14;
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    DivChannelModeHints h=p.getModeHints(0);
    check("count is 4",h.count==4);
    check("voice never keyed shows - (type 0)",is(h,0,"-",0));
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insEnv));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    int phases[400];
    bool firstOK=false;
    int nA=0, nD=0, nS=0, firstD=-1, firstS=-1;
    printf("  per-tick hint[0]:");
    const int T=240;
    for (int t=0; t<T; t++) {
      step(p);
      h=p.getModeHints(0);
      const char* n=hintName(h.hint[0]);
      if (t==0) firstOK=is(h,0,ICON_FUR_ADSR_A,12);
      printf(" %s",n);
      phases[t]=!strcmp(n,"A")?0:!strcmp(n,"D")?1:!strcmp(n,"S")?2:3;
      if (phases[t]==0) nA++;
      if (phases[t]==1) { nD++; if (firstD<0) firstD=t; }
      if (phases[t]==2) { nS++; if (firstS<0) firstS=t; }
    }
    printf("\n");
    check("hint[0] is ICON_FUR_ADSR_A type 12 on the first tick",firstOK && phases[0]==0);
    printf("  attack ticks %d, decay ticks %d, sustain ticks %d\n",nA,nD,nS);
    check("attack lasts several ticks",nA>=3);
    check("then decay, then sustain, in order",nD>0 && nS>0 && firstD>=nA && firstS>firstD);
    h=p.getModeHints(0);
    check("sustain is ICON_FUR_ADSR_S type 14",is(h,0,ICON_FUR_ADSR_S,14));
    check("other slots empty with type 0",is(h,1,"",0) && is(h,2,"",0) && is(h,3,"",0));
    p.dispatch(DivCommand(DIV_CMD_NOTE_OFF,0));
    step(p);
    h=p.getModeHints(0);
    check("release after note off is ICON_FUR_ADSR_R type 15",is(h,0,ICON_FUR_ADSR_R,15));
    int relTicks=0;
    printf("  release:");
    while (relTicks<1500) {
      h=p.getModeHints(0);
      if (!is(h,0,ICON_FUR_ADSR_R,15)) break;
      step(p);
      relTicks++;
    }
    printf(" %d ticks\n",relTicks);
    h=p.getModeHints(0);
    check("after the release finished: - type 0",is(h,0,"-",0) && relTicks>1 && relTicks<1500);
    check("voice 1 never keyed still shows -",is(p.getModeHints(1),0,"-",0));
    p.quit();
  }

  // (2) envelope off
  int insDirect=addPS1Ins(e,ss,false,false,false);
  e.song.ins[insDirect]->ps1.useEnv=false;
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insDirect));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    for (int t=0; t<5; t++) step(p);
    DivChannelModeHints h=p.getModeHints(0);
    check("envelope off, playing: ICON_FUR_VOL_DIRECT type 20",is(h,0,ICON_FUR_VOL_DIRECT,20));
    p.dispatch(DivCommand(DIV_CMD_NOTE_OFF,0));
    for (int t=0; t<30; t++) step(p);
    h=p.getModeHints(0);
    check("envelope off, after note off and release: -",is(h,0,"-",0));
    p.quit();
  }

  // (3) volume sweep
  int insSweep=addPS1Ins(e,ss,false,false,false);
  e.song.ins[insSweep]->ps1.sweepL=true;
  e.song.ins[insSweep]->ps1.sweepRateL=SWEEP_FAST;
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insSweep));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    for (int t=0; t<4; t++) step(p);
    DivChannelModeHints h=p.getModeHints(0);
    check("sweep L linear increase: hint[1] ICON_FUR_INC_LINEAR type 18",is(h,1,ICON_FUR_INC_LINEAR,18));
    check("voice 1 without sweep: hint[1] empty",is(p.getModeHints(1),1,"",0));
    p.dispatch(DivCommand(DIV_CMD_VOLUME,0,100));
    for (int t=0; t<3; t++) step(p);
    h=p.getModeHints(0);
    check("after a plain volume write the sweep hint is gone",is(h,1,"",0));
    p.dispatch(DivCommand(DIV_CMD_PS1_SWEEP_L_EXP,0,0x80|SWEEP_FAST));
    for (int t=0; t<3; t++) step(p);
    h=p.getModeHints(0);
    check("effect exponential decrease: ICON_FUR_DEC_EXP type 17",is(h,1,ICON_FUR_DEC_EXP,17));
    p.dispatch(DivCommand(DIV_CMD_VOLUME,0,90));
    for (int t=0; t<3; t++) step(p);
    check("plain volume write clears it again",is(p.getModeHints(0),1,"",0));
    // right side only: shown when the left does not sweep
    p.dispatch(DivCommand(DIV_CMD_PS1_SWEEP_R,0,SWEEP_FAST));
    for (int t=0; t<3; t++) step(p);
    check("sweep R linear increase alone: INC_LINEAR",is(p.getModeHints(0),1,ICON_FUR_INC_LINEAR,18));
    p.dispatch(DivCommand(DIV_CMD_PS1_SWEEP_L,0,0x80|SWEEP_FAST));
    for (int t=0; t<3; t++) step(p);
    check("both sweeping: the left side's shape (DEC_LINEAR)",is(p.getModeHints(0),1,ICON_FUR_DEC_LINEAR,16));
    p.quit();
  }

  // (4) Special macro: noise 1, reverb 2, pitch mod 4, both 6, none 0; voice 3 and voice 0
  int insSp=addPS1Ins(e,ss,false,false,false);
  setMacro(e.song.ins[insSp]->std.ex1Macro,{PS1_SPECIAL_NOISE,PS1_SPECIAL_REVERB,PS1_SPECIAL_PMOD,PS1_SPECIAL_REVERB|PS1_SPECIAL_PMOD,PS1_SPECIAL_NOISE|PS1_SPECIAL_REVERB|PS1_SPECIAL_PMOD,0});
  {
    DivPlatformPS1 p;
    p.init(&e,24,rate,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,3,insSp));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,3,108));
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,insSp));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    const char* want2[6]={"N","","","","N",""};
    const char* want3[6]={"","R","M","RM","RM",""};
    const char* want3v0[6]={"","R","","R","R",""};
    for (int t=0; t<6; t++) {
      step(p);
      DivChannelModeHints h=p.getModeHints(3), h0=p.getModeHints(0);
      bool o=!strcmp(h.hint[2],want2[t]) && !strcmp(h.hint[3],want3[t]) && h.type[2]==(want2[t][0]?4:0) && h.type[3]==(want3[t][0]?5:0)
        && !strcmp(h0.hint[3],want3v0[t]) && !strcmp(h0.hint[2],want2[t]);
      printf("  Special tick %d: voice 3 hint[2]=%s hint[3]=%s, voice 0 hint[3]=%s",t+1,hintName(h.hint[2]),hintName(h.hint[3]),hintName(h0.hint[3]));
      printf(" (want %s %s, voice 0 %s): %s\n",want2[t][0]?want2[t]:"\"\"",want3[t][0]?want3[t]:"\"\"",want3v0[t][0]?want3v0[t]:"\"\"",o?"OK":"FAIL");
      if (!o) ok=false;
    }
    p.quit();
  }
  printf("hints: %s\n",ok?"PASS":"FAIL");
  fflush(stdout);
  // like the other arms: an init()ed engine's quit() can hang without audio/MIDI devices.
  _exit(ok?0:1);
}

// ---- reverb register flags arm ----

static void setRegs(DivConfig& f, const unsigned short* regs) {
  for (int i=0; i<32; i++) f.set(String("rvb_")+DivPlatformPS1::reverbRegName(i),(int)regs[i]);
}

// tail RMS (L, 200-500 ms after the dry end) of the 10 ms burst through the given flags;
// optionally the instance's warnings and dropped-sample count after renderSamples.
static double burstTail(DivEngine& e, const DivConfig& f, int ins, size_t dryEnd, std::vector<short>& L, std::vector<short>& R, int* warn=NULL, int* dropped=NULL) {
  const int rate=44100;
  const size_t tickLen=rate/60, total=rate*3;
  L.assign(total,0); R.assign(total,0);
  DivPlatformPS1 p;
  p.init(&e,24,rate,f);
  p.renderSamples(0);
  if (warn) *warn=p.reverbWarnings();
  if (dropped) *dropped=p.reverbSamplesDropped();
  p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,ins));
  p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
  for (size_t pos=0; pos<total; pos+=tickLen) {
    p.tick(true);
    size_t n=std::min(tickLen,total-pos);
    short* bufs[2]={&L[pos],&R[pos]};
    p.acquire(bufs,n);
  }
  p.quit();
  return rmsOf(L,dryEnd+rate/5,rate*3/10);
}

// usage: ps1spu_test rvbregs <song.fur> <out-custom.fur>
static int rvbRegsArm(const char* songPath, const char* outPath) {
  bool ok=true;
  // 1. derived work area size per preset vs psx-spx's listed size
  printf("derived work area (bytes) vs psx-spx table:\n");
  for (int p=1; p<DivPlatformPS1::REVERB_PRESETS; p++) {
    unsigned short r[32];
    int maxReg=10;
    for (int i=0; i<32; i++) r[i]=DivPlatformPS1::reverbPresetReg(p,i);
    for (int i=10; i<30; i++) if (r[i]>r[maxReg]) maxReg=i;
    unsigned int need=DivPlatformPS1::reverbRequired(r), tab=DivPlatformPS1::reverbSize(p);
    printf("  %-13s derived %05X  table %05X  table-derived %+6d  (largest address %s=%04X -> %05X)\n",
      DivPlatformPS1::reverbPresetName(p),need,tab,(int)tab-(int)need,DivPlatformPS1::reverbRegName(maxReg),r[maxReg],r[maxReg]*8);
    if (need>tab) ok=false;
  }

  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  // burst sample/instrument for the tail measurements (separate song state is fine: the
  // platform instances below read e.song only for samples/instruments).
  auto loadFile=[&](const unsigned char* data, size_t len, const char* name) {
    unsigned char* b=new unsigned char[len];
    memcpy(b,data,len);
    return e.load(b,len,name);
  };
  FILE* f=fopen(songPath,"rb");
  if (!f) { printf("cannot open %s\n",songPath); return 1; }
  fseek(f,0,SEEK_END);
  size_t len=ftell(f);
  fseek(f,0,SEEK_SET);
  std::vector<unsigned char> file(len);
  if (fread(file.data(),1,len,f)!=len) return 1;
  fclose(f);
  if (!loadFile(file.data(),len,songPath)) { printf("load failed\n"); return 1; }
  printf("loaded %s: flags have rvb_ keys: %s, reverbPreset=%d\n",songPath,
    e.song.systemFlags[0].has("rvb_vIIR")?"yes":"no",e.song.systemFlags[0].getInt("reverbPreset",-1));

  // 2. round trip: Hall with vIIR and mLSAME changed, saved through saveFur and reloaded.
  unsigned short hall[32], cust[32];
  for (int i=0; i<32; i++) hall[i]=cust[i]=DivPlatformPS1::reverbPresetReg(5,i);
  cust[2]=0x3000;  // vIIR 6000h -> 3000h
  cust[10]=0x1000; // mLSAME 15BAh -> 1000h
  DivConfig custom=e.song.systemFlags[0];
  custom.set("reverbPreset",DivPlatformPS1::REVERB_CUSTOM);
  setRegs(custom,cust);
  custom.set("rvb_mBASE",(int)((PS1SPUBridge::RAM_SIZE-DivPlatformPS1::reverbRequired(cust))>>3));
  e.song.systemFlags[0]=custom;
  SafeWriter* w=e.saveFur();
  if (w==NULL) { printf("saveFur failed\n"); return 1; }
  std::vector<unsigned char> saved(w->getFinalBuf(),w->getFinalBuf()+w->size());
  w->finish();
  delete w;
  if (outPath) {
    FILE* o=fopen(outPath,"wb");
    if (o) { fwrite(saved.data(),1,saved.size(),o); fclose(o); }
  }
  if (!loadFile(saved.data(),saved.size(),"custom.fur")) { printf("reload failed\n"); return 1; }
  // a copy: createNew below resets e.song.
  const DivConfig back=e.song.systemFlags[0];
  int same=0;
  for (int i=0; i<32; i++) {
    String k=String("rvb_")+DivPlatformPS1::reverbRegName(i);
    if (back.has(k) && back.getInt(k,-1)==(int)cust[i]) same++;
  }
  bool baseSame=back.getInt("rvb_mBASE",-1)==custom.getInt("rvb_mBASE",-2);
  bool presetSame=back.getInt("reverbPreset",-1)==DivPlatformPS1::REVERB_CUSTOM;
  DivPlatformPS1::ReverbSetup rsC;
  DivPlatformPS1::reverbResolve(back,rsC);
  printf("round trip (%u-byte .fur): %d/32 register flags equal, mBASE %s (%04X), reverbPreset %s (%d); resolved base %05X needs %u bytes, warn %d\n",
    (unsigned)saved.size(),same,baseSame?"equal":"DIFFERS",back.getInt("rvb_mBASE",-1),presetSame?"equal":"DIFFERS",back.getInt("reverbPreset",-1),rsC.base,rsC.required,rsC.warn);
  if (same!=32 || !baseSame || !presetSame || rsC.warn) ok=false;

  // tail renders: Hall (preset only) vs the reloaded custom flags, same burst.
  e.createNew("id0=225\n","Sony PlayStation",false);
  const int rate=44100;
  DivSample* b=newSample(441,rate);
  unsigned int lcg=1;
  for (int i=0; i<441; i++) {
    lcg=lcg*1103515245+12345;
    b->data16[i]=(short)((((int)((lcg>>16)&0x7fff))-16384)*(441-i)/441);
  }
  int sb=addSample(e,b);
  int ins=addPS1Ins(e,sb,true,false,false);
  std::vector<short> L, R, L2, R2;
  DivConfig fOff;
  burstTail(e,fOff,ins,0,L,R);
  size_t dryEnd=lastNonZero(L,R);
  DivConfig fHall;
  fHall.set("reverbPreset",5);
  double tHall=burstTail(e,fHall,ins,dryEnd,L,R);
  double tCust=burstTail(e,back,ins,dryEnd,L2,R2);
  printf("tail RMS 200-500 ms: Hall %.2f, custom (vIIR 3000h, mLSAME 1000h, reloaded) %.2f\n",tHall,tCust);
  if (tHall==tCust || L==L2) ok=false;
  // Hall written out as explicit register flags + table base: must equal the preset-only render.
  DivConfig fHallX;
  fHallX.set("reverbPreset",5);
  setRegs(fHallX,hall);
  fHallX.set("rvb_mBASE",(int)((PS1SPUBridge::RAM_SIZE-DivPlatformPS1::reverbSize(5))>>3));
  burstTail(e,fHallX,ins,dryEnd,L2,R2);
  bool eqX=(L==L2 && R==R2);
  printf("Hall as explicit register flags + table base vs preset only: %s\n",eqX?"bit-identical":"DIFFERENT");
  if (!eqX) ok=false;
  // informational: Hall at the derived (smaller) base instead of the table one.
  fHallX.set("rvb_mBASE",(int)((PS1SPUBridge::RAM_SIZE-DivPlatformPS1::reverbRequired(hall))>>3));
  burstTail(e,fHallX,ins,dryEnd,L2,R2);
  printf("Hall at derived base %05X vs table base %05X: %s\n",PS1SPUBridge::RAM_SIZE-DivPlatformPS1::reverbRequired(hall),
    PS1SPUBridge::RAM_SIZE-DivPlatformPS1::reverbSize(5),(L==L2 && R==R2)?"bit-identical":"different");

  // 3. overflow: a 300000-frame sample (about 171 KB of ADPCM) plus mLSAME=F000h (needs
  // about 480 KB): the area cannot sit above the samples.
  DivSample* big=newSample(300000,rate);
  for (int i=0; i<300000; i++) big->data16[i]=(short)(8000*sin(2*M_PI*440.0*i/rate));
  addSample(e,big);
  unsigned short over[32];
  memcpy(over,hall,sizeof(over));
  over[10]=0xF000;
  struct { const char* what; int base; } cases[]={
    {"mLSAME=F000h, base derived",-1},
    {"Hall regs, mBASE=FFF0h (past the end)",-2},
    {"Hall regs, mBASE=0010h (inside capture buffers)",0x10},
    {"mLSAME=FFFFh (more than all of SPU RAM)",-3},
  };
  for (auto& c: cases) {
    DivConfig fo;
    fo.set("reverbPreset",DivPlatformPS1::REVERB_CUSTOM);
    if (c.base==-3) {
      unsigned short huge[32];
      memcpy(huge,hall,sizeof(huge));
      huge[10]=0xffff;
      setRegs(fo,huge);
    } else {
      setRegs(fo,(c.base==-1)?over:hall);
    }
    if (c.base==-2) fo.set("rvb_mBASE",0xfff0);
    else if (c.base>=0) fo.set("rvb_mBASE",c.base);
    DivPlatformPS1::ReverbSetup rs;
    DivPlatformPS1::reverbResolve(fo,rs);
    int warn=0, dropped=0;
    double t=burstTail(e,fo,ins,dryEnd,L2,R2,&warn,&dropped);
    printf("overflow %-48s: needs %06X, base %05X, warn %d%s%s%s, samples dropped %d, tail RMS %.2f\n",c.what,rs.required,rs.base,warn,
      (warn&DivPlatformPS1::REVERB_WARN_CLAMPED)?" CLAMPED":"",(warn&DivPlatformPS1::REVERB_WARN_LOW)?" LOW":"",(warn&DivPlatformPS1::REVERB_WARN_ALIAS)?" ALIAS":"",dropped,t);
    if (warn==0 && dropped==0) ok=false;
  }
  printf("rvbregs arm: %s\n",ok?"OK":"FAIL");
  fflush(stdout);
  _exit(ok?0:1);
}

// ---- SPU ADPCM sample depth ----

static bool fileBytes(const char* path, std::vector<unsigned char>& out) {
  FILE* f=fopen(path,"rb");
  if (!f) return false;
  fseek(f,0,SEEK_END);
  long len=ftell(f);
  fseek(f,0,SEEK_SET);
  out.resize(len);
  bool ok=fread(out.data(),1,len,f)==(size_t)len;
  fclose(f);
  return ok;
}

static bool sameSPU(DivSample* a, DivSample* b) {
  return a->depth==DIV_SAMPLE_DEPTH_SPU_ADPCM && b->depth==DIV_SAMPLE_DEPTH_SPU_ADPCM &&
    a->lengthSPU==b->lengthSPU && a->samples==b->samples && memcmp(a->dataSPU,b->dataSPU,a->lengthSPU)==0;
}

// spu [tmpdir] [other.vag]: depth id mapping, conversion, .fur sample block round trip with
// the foreign-depth guard, loop flag sync, VAG round trip (and an external VAG), the PS1 loop
// hint, and the platform uploading an SPU ADPCM sample as stored.
static int spuArm(const char* tmpDir, const char* extVag) {
  bool ok=true;
  auto check=[&](const char* what, bool c) {
    printf("  %-72s %s\n",what,c?"OK":"FAIL");
    if (!c) ok=false;
  };
  printf("depth ids: in-memory SPU_ADPCM=%d, on disk 0x%02X\n",(int)DIV_SAMPLE_DEPTH_SPU_ADPCM,sampleDepthToFile(DIV_SAMPLE_DEPTH_SPU_ADPCM));
  check("SPU_ADPCM <-> 0xE1",sampleDepthToFile(DIV_SAMPLE_DEPTH_SPU_ADPCM)==0xe1 && sampleDepthFromFile(0xe1)==DIV_SAMPLE_DEPTH_SPU_ADPCM);
  check("upstream depths pass through (0..16)",[]() {
    for (int i=0; i<=16; i++) if (sampleDepthToFile((DivSampleDepth)i)!=i || sampleDepthFromFile(i)!=(DivSampleDepth)i) return false;
    return true;
  }());
  check("raw 17 (future upstream) is not SPU ADPCM, written back as 17",
    sampleDepthFromFile(17)!=DIV_SAMPLE_DEPTH_SPU_ADPCM && sampleDepthToFile(sampleDepthFromFile(17))==17);

  // conversion from 16-bit: same bytes as the platform's own encoding
  const int len=1500, ls=280, le=1400;
  DivSample* s=newSample(len,44100);
  s->name="spu sine";
  for (int i=0; i<len; i++) s->data16[i]=(short)round(12000.0*sin(2.0*M_PI*441.0*i/44100.0));
  s->loop=true; s->loopStart=ls; s->loopEnd=le;
  std::vector<unsigned char> ref(PS1SPUBridge::encodedSize(len));
  size_t refLen=PS1SPUBridge::encodeADPCM(s->data16,len,ls,le,ref.data(),ref.size());
  s->convert(DIV_SAMPLE_DEPTH_SPU_ADPCM,(1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  printf("16-bit %d samples, loop %d..%d -> SPU ADPCM %u bytes, %u samples, loop %d..%d\n",len,ls,le,s->lengthSPU,s->samples,s->loopStart,s->loopEnd);
  check("converted bytes == PS1SPUBridge::encodeADPCM",s->lengthSPU==refLen && memcmp(s->dataSPU,ref.data(),refLen)==0);
  bool fl; int fs, fe;
  s->getSPULoop(fl,fs,fe);
  check("block flags describe loop 280..1400 (blocks 10..49)",fl && fs==280 && fe==1400);

  // .fur sample block (SMP2) round trip
  SafeWriter w;
  w.init();
  s->putSampleData(&w);
  std::vector<unsigned char> blk(w.getFinalBuf(),w.getFinalBuf()+w.size());
  w.finish();
  size_t depthOff=8+s->name.size()+1+12;
  printf("SMP2 block %u bytes, depth byte @%u = 0x%02X\n",(unsigned)blk.size(),(unsigned)depthOff,blk[depthOff]);
  check("on-disk depth byte is 0xE1",blk[depthOff]==0xe1);
  DivSample t;
  {
    SafeReader r(blk.data(),blk.size());
    t.readSampleData(r,DIV_ENGINE_VERSION);
  }
  check("read back: SPU ADPCM, bytes/loop identical",sameSPU(s,&t) && t.loop && t.loopStart==ls && t.loopEnd==le);
  std::vector<unsigned char> foreign=blk;
  foreign[depthOff]=17;
  DivSample u;
  {
    SafeReader r(foreign.data(),foreign.size());
    u.readSampleData(r,DIV_ENGINE_VERSION);
  }
  SafeWriter w2;
  w2.init();
  u.putSampleData(&w2);
  unsigned char back=w2.getFinalBuf()[depthOff];
  w2.finish();
  printf("raw depth 17 loads as in-memory %d, written back as %d\n",(int)u.depth,(int)back);
  check("raw 17 does not load as SPU ADPCM; written back as 17",u.depth!=DIV_SAMPLE_DEPTH_SPU_ADPCM && back==17);

  // loop flag sync: untouched when consistent, rewritten on a loop edit
  std::vector<unsigned char> before(s->dataSPU,s->dataSPU+s->lengthSPU);
  s->render((1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  check("render with consistent loop leaves the bytes untouched",memcmp(before.data(),s->dataSPU,s->lengthSPU)==0);
  s->loopStart=560;
  s->render((1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  s->getSPULoop(fl,fs,fe);
  int diff=0;
  for (unsigned int i=0; i<s->lengthSPU; i++) if (before[i]!=s->dataSPU[i]) diff++;
  printf("loop start 280 -> 560: %d bytes changed (flag bytes only: %s), flags now loop %d..%d\n",diff,
    [&]() { for (unsigned int i=0; i<s->lengthSPU; i++) if ((i&15)!=1 && before[i]!=s->dataSPU[i]) return "no"; return "yes"; }(),fs,fe);
  check("loop edit rewrites flags only, to 560..1400",fl && fs==560 && fe==1400 && diff>0);
  s->loop=false;
  s->render((1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  s->getSPULoop(fl,fs,fe);
  check("loop off: one-shot, end flag on the last block",!fl && fe==(int)s->samples);
  s->loop=true; s->loopStart=ls; s->loopEnd=le;
  s->render((1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  check("loop back to 280..1400 restores the original bytes",memcmp(before.data(),s->dataSPU,s->lengthSPU)==0);

  // VAG round trip
  String vagPath=String(tmpDir)+"/spu_roundtrip.vag";
  String vagPath2=String(tmpDir)+"/spu_roundtrip2.vag";
  check("saveVAG",s->saveVAG(vagPath.c_str()));
  std::vector<unsigned char> vag, vag2;
  fileBytes(vagPath.c_str(),vag);
  printf("VAG: %u bytes, header:",(unsigned)vag.size());
  for (int i=0; i<48; i++) printf("%s%02x",(i%16)?" ":"\n    ",vag[i]);
  printf("\n");
  DivSample v;
  String err;
  check("loadVAG",v.loadVAG(vag.data(),vag.size(),err));
  check("VAG import: bytes identical, rate, name, loop",sameSPU(s,&v) && v.centerRate==s->centerRate && v.name==s->name && v.loop && v.loopStart==ls && v.loopEnd==le);
  v.saveVAG(vagPath2.c_str());
  fileBytes(vagPath2.c_str(),vag2);
  check("export of the imported sample: file identical",vag==vag2);
  if (extVag!=NULL) {
    std::vector<unsigned char> ext;
    DivSample x;
    if (!fileBytes(extVag,ext) || !x.loadVAG(ext.data(),ext.size(),err)) {
      printf("external VAG %s: FAIL (%s)\n",extVag,err.c_str());
      ok=false;
    } else {
      x.getSPULoop(fl,fs,fe);
      printf("external VAG %s: %u data bytes, rate %d, name \"%s\", loop %s %d..%d\n",extVag,x.lengthSPU,x.centerRate,x.name.c_str(),x.loop?"on":"off",x.loopStart,x.loopEnd);
      check("external VAG data bytes kept as they are",x.lengthSPU<=ext.size()-48 && memcmp(x.dataSPU,ext.data()+48,x.lengthSPU)==0);
    }
  }

  // PS1 loop hint for a 16-bit sample, loop 30..100 (the sample editor's warning text)
  DivSample* h=newSample(1000,44100);
  h->loop=true; h->loopStart=30; h->loopEnd=100;
  printf("loop hint, 16-bit sample loop 30..100 on a PS1 song:\n");
  if (h->loopStart%28) printf("  \"%s\"\n",fmt::sprintf("PS1: loop start must be a multiple of 28 (try with %d)",h->spuAlignHint(h->loopStart)).c_str());
  if (h->loopEnd%28) printf("  \"%s\"\n",fmt::sprintf("PS1: loop end must be a multiple of 28 (try with %d)",h->spuAlignHint(h->loopEnd)).c_str());
  check("hint suggests 28 and 112",h->spuAlignHint(30)==28 && h->spuAlignHint(100)==112);
  delete h;

  // platform: SPU ADPCM sample uploaded as stored, next to a 16-bit one encoded as before
  DivEngine e;
  DivSample* p16=newSample(len,44100);
  for (int i=0; i<len; i++) p16->data16[i]=(short)round(12000.0*sin(2.0*M_PI*441.0*i/44100.0));
  p16->loop=true; p16->loopStart=ls; p16->loopEnd=le;
  // make the stored blocks deliberately differ from what encoding the decoded PCM would give:
  // the platform must not re-encode them.
  s->dataSPU[16*3+2]^=0x11;
  s->render((1U<<DIV_SAMPLE_DEPTH_16BIT)|(1U<<DIV_SAMPLE_DEPTH_SPU_ADPCM));
  addSample(e,p16);
  addSample(e,s);
  DivPlatformPS1 ps1;
  ps1.init(&e,24,44100,DivConfig());
  ps1.renderSamples(0);
  const DivMemoryComposition* mc=ps1.getMemCompo(0);
  const unsigned char* mem=(const unsigned char*)ps1.getSampleMem(0);
  bool up16=false, upSPU=false;
  for (const DivMemoryEntry& m: mc->entries) {
    if (m.type!=DIV_MEMORY_SAMPLE) continue;
    if (m.asset==0) up16=(m.end-m.begin==refLen && memcmp(mem+m.begin,ref.data(),refLen)==0);
    if (m.asset==1) upSPU=(m.end-m.begin==s->lengthSPU && memcmp(mem+m.begin,s->dataSPU,s->lengthSPU)==0);
  }
  ps1.quit();
  check("PS1 upload: 16-bit sample encoded as before",up16);
  check("PS1 upload: SPU ADPCM sample bytes as stored (modified block kept)",upSPU);
  printf("spu: %s\n",ok?"all OK":"FAIL");
  return ok?0:1;
}

// upload <song.fur> <bank.vab>: load the song, render its samples into SPU RAM, and compare
// every uploaded sample with the VAB's ADPCM bodies.
// xmplayer (format version 2) export: run the exporter on a song and walk out.xmp the way the
// player reads it. Checks the header, every pattern decoding to exactly rows x channels cells,
// each sample record's ADSR and flags against its instrument, the tick rate, and the reverb block
// against the platform's registers. A truncated copy of the song must fail the walk.
static bool xmpWalk(const std::vector<unsigned char>& x, int& cells, int& levels, String& why) {
  auto u16=[&](size_t o)->unsigned { return x[o]|(x[o+1]<<8); };
  auto u32=[&](size_t o)->unsigned { return u16(o)|(u16(o+2)<<16); };
  cells=levels=0;
  if (x.size()<72 || memcmp(x.data(),"PSXM",4)!=0 || u16(4)!=2 || u16(6)!=72) { why="header"; return false; }
  // offset first, then the count against what is left, so a huge offset cannot wrap the sum
  auto fits=[&](size_t off, size_t count, size_t each)->bool { return off<=x.size() && count<=(x.size()-off)/each; };
  unsigned chans=x[8], numPat=u16(16), patOff=u32(32);
  if (!fits(patOff,numPat,8)) { why="pattern table"; return false; }
  if (!fits(u32(28),u16(12),1)) { why="order table"; return false; }
  if (!fits(u32(36),u16(18),208)) { why="instrument table"; return false; }
  if (!fits(u32(40),u16(20),32)) { why="sample table"; return false; }
  if (u32(68) && !fits(u32(68),1,72)) { why="reverb block"; return false; }
  for (unsigned p=0; p<numPat; p++) {
    size_t o=u32(patOff+p*8), len=u16(patOff+p*8+6);
    unsigned rows=u16(patOff+p*8+4);
    if (!fits(o,len,1)) { why="pattern data"; return false; }
    size_t end=o+len;
    for (unsigned n=0; n<rows*chans; n++) {
      if (o>=end) { why=fmt::sprintf("pattern %d ends after %d of %d cells",p,n,rows*chans); return false; }
      unsigned char b=x[o++];
      if (!(b&0x80)) { why="unpacked cell"; return false; }
      o+=(b&1)+((b>>1)&1)+((b>>2)&1)+((b>>3)&1)+((b>>4)&1);
      if (b&32) {
        if (o+3>end) { why="extended effect past the pattern"; return false; }
        if (x[o]==1) levels++;
        o+=3;
      }
      cells++;
    }
    if (o!=end) { why=fmt::sprintf("pattern %d has %d bytes past its cells",p,(int)(end-o)); return false; }
  }
  return true;
}

static int xmpArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  DivROMExport* ex=e.buildROM(DIV_ROM_XMP_PS1);
  if (ex==NULL || !ex->go(&e)) { printf("export did not start\n"); return 1; }
  ex->wait();
  if (ex->hasFailed()) { printf("export failed\n"); return 1; }
  std::vector<unsigned char> x;
  size_t smpSize=0;
  for (DivROMExportOutput& o: ex->getResult()) {
    if (o.name=="out.xmp") x.assign(o.data->getFinalBuf(),o.data->getFinalBuf()+o.data->size());
    if (o.name=="out.smp") smpSize=o.data->size();
  }
  int fails=0, cells=0, levels=0;
  String why;
  auto u16=[&](size_t o)->unsigned { return x[o]|(x[o+1]<<8); };
  auto u32=[&](size_t o)->unsigned { return u16(o)|(u16(o+2)<<16); };
  if (!xmpWalk(x,cells,levels,why)) { printf("walk: FAIL (%s)\n",why.c_str()); fails++; }
  else printf("walk: %d cells, %d level changes: OK\n",cells,levels);
  if (levels==0) { printf("no level changes at all: FAIL\n"); fails++; }
  std::vector<unsigned char> cut(x.begin(),x.begin()+x.size()*3/4);
  int c2, l2;
  if (xmpWalk(cut,c2,l2,why)) { printf("negative control: a truncated song walked clean: FAIL\n"); fails++; }
  else printf("negative control: truncated song refused (%s): OK\n",why.c_str());
  if (fails) {
    fflush(stdout);
    _exit(1);
  }
  unsigned tickRate=u32(64), want=(unsigned)lrint(e.curSubSong->hz*65536.0);
  printf("tick rate %u (song %u): %s\n",tickRate,want,tickRate==want?"OK":"FAIL");
  if (tickRate!=want) fails++;
  if (u32(24)!=smpSize) { printf("sampleBytes %u, out.smp %u: FAIL\n",u32(24),(unsigned)smpSize); fails++; }
  // sample records: ADSR and flags match the instrument whose keymap points at them
  unsigned numIns=u16(18), numSmp=u16(20), insOff=u32(36), smpOff=u32(40);
  int checked=0;
  for (unsigned i=0; i<numIns && i<(unsigned)e.song.insLen; i++) {
    DivInstrument* ins=e.song.ins[i];
    if (ins->type!=DIV_INS_PS1) continue;
    unsigned wantAdsr=ins->ps1.getHwADSR1()|((unsigned)ins->ps1.getHwADSR2()<<16);
    for (int n=0; n<96; n++) {
      unsigned s=x[insOff+i*208+n];
      if (s==0xff) continue;
      if (s>=numSmp) { printf("instrument %u note %d: sample %u of %u: FAIL\n",i,n,s,numSmp); fails++; continue; }
      size_t r=smpOff+s*32;
      unsigned flags=x[r+22];
      bool ok=u32(r+28)==wantAdsr && (flags&4) && (bool)(flags&8)==(bool)(ps1SpecialFirst(ins)&PS1_SPECIAL_REVERB) && (bool)(flags&16)==(bool)(ps1SpecialFirst(ins)&PS1_SPECIAL_NOISE) && (bool)(flags&32)==(bool)(ps1SpecialFirst(ins)&PS1_SPECIAL_PMOD);
      if (!ok) { printf("instrument %u sample record %u: adsr %08x flags %02x, want %08x: FAIL\n",i,s,u32(r+28),flags,wantAdsr); fails++; }
      checked++;
    }
  }
  printf("sample records: %d keymap entries checked against their instruments\n",checked);
  if (!checked) { printf("no PS1 instrument keymap entries: FAIL\n"); fails++; }
  // reverb block against the platform's registers
  const unsigned short* regs=(const unsigned short*)e.getDispatch(0)->getRegisterPool();
  unsigned rvb=u32(68), mbase=regs[(0xda2-0xc00)>>1];
  if ((rvb!=0)!=(mbase!=0)) { printf("reverb offset %u with mBASE %04x: FAIL\n",rvb,mbase); fails++; }
  if (rvb) {
    int bad=0;
    for (int i=0; i<32; i++) if (u16(rvb+i*2)!=regs[((0xdc0-0xc00)>>1)+i]) bad++;
    if (u16(rvb+64)!=mbase) bad++;
    printf("reverb block: %d of 33 registers differ: %s\n",bad,bad?"FAIL":"OK");
    fails+=bad?1:0;
  }
  printf("%s: %s\n",songPath,fails?"FAIL":"ALL OK");
  fflush(stdout);
  // DivEngine::quit() can hang here (see the upload arm), so leave without it
  _exit(fails?1:0);
}

// edge cases for both exporters, on a song cut down to three orders A/B/A on channel 0: B sets the
// volume, so the second A has to be converted with B's volume (and not share the first A's bytes);
// 0F20 clamps to a speed, 0F00 is dropped, 8080 keeps full level; an instrument without samples
// writes a 29-byte header and a key without a sample stays silent; progress ends after index 0.
static DivROMExport* runExport(DivEngine& e, DivROMExportOptions which, std::vector<unsigned char>& x, const char* name) {
  DivROMExport* ex=e.buildROM(which);
  if (ex==NULL || !ex->go(&e)) return NULL;
  ex->wait();
  if (ex->hasFailed()) return NULL;
  for (DivROMExportOutput& o: ex->getResult()) {
    if (o.name==name) x.assign(o.data->getFinalBuf(),o.data->getFinalBuf()+o.data->size());
  }
  return ex;
}

// Envelope-off releases in the xmplayer export. The platform latches the instrument's envelope
// mode at note-on, and a release on a voice whose envelope is off leaves it keyed on, so such a
// release must not export as a key off. Covers instrument-only rows, FCxx, a jump that skips an
// order holding a note, and the null note-on of an instrument change under portamento.
static int xmRelArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  int smp=e.song.ins[0]->amiga.initSample;
  int ON=addPS1Ins(e,smp,false,false,false), OFF=addPS1Ins(e,smp,false,false,false);
  e.song.ins[ON]->ps1.useEnv=true;
  e.song.ins[OFF]->ps1.useEnv=false;
  DivSubSong* sub=e.curSubSong;
  int chans=e.getTotalChannelCount();
  const int P[5]={200,201,202,203,204}, Z=210;
  sub->patLen=32;
  sub->ordersLen=5;
  for (int c=0; c<chans; c++) for (int o=0; o<5; o++) sub->orders.ord[c][o]=(c==0)?P[o]:Z;
  sub->pat[0].effectCols=MAX(1,sub->pat[0].effectCols);
  for (int c=0; c<chans; c++) sub->pat[c].getPattern(Z,true);
  DivPattern* p[5];
  for (int o=0; o<5; o++) {
    p[o]=sub->pat[0].getPattern(P[o],true);
    for (int r=0; r<DIV_MAX_ROWS; r++) for (int k=0; k<DIV_MAX_COLS; k++) p[o]->newData[r][k]=-1;
  }
  auto note=[&](int o, int r, int ins) { p[o]->newData[r][DIV_PAT_NOTE]=120; p[o]->newData[r][DIV_PAT_INS]=ins; };
  auto fx=[&](int o, int r, int f, int v) { p[o]->newData[r][DIV_PAT_FX(0)]=f; p[o]->newData[r][DIV_PAT_FXVAL(0)]=v; };
  // order 0: instrument-only rows do not relatch
  note(0,0,OFF); p[0]->newData[1][DIV_PAT_INS]=ON; p[0]->newData[2][DIV_PAT_NOTE]=DIV_NOTE_REL;
  note(0,3,ON); p[0]->newData[4][DIV_PAT_INS]=OFF; p[0]->newData[5][DIV_PAT_NOTE]=DIV_MACRO_REL;
  // FCxx follows the same rule
  note(0,6,OFF); fx(0,7,0xfc,2);
  note(0,8,ON); fx(0,9,0xfc,2);
  // portamento: the instrument change's null note-on latches the new mode
  note(0,10,ON); fx(0,11,0x03,0x10); p[0]->newData[11][DIV_PAT_INS]=OFF; p[0]->newData[12][DIV_PAT_NOTE]=DIV_NOTE_REL;
  fx(0,13,0x03,0);
  // a jump over order 1: order 2 is entered with order 0's OFF note, never order 1's ON note
  note(0,14,OFF); fx(0,15,0x0b,2);
  note(1,0,ON);
  p[2]->newData[0][DIV_PAT_NOTE]=DIV_NOTE_REL;
  // a hard note off always keys off
  note(3,0,OFF); p[3]->newData[1][DIV_PAT_NOTE]=DIV_NOTE_OFF;
  // order 4, portamento cases where playback does send a note-on (or releases first)
  auto bare=[&](int r) { p[4]->newData[r][DIV_PAT_NOTE]=120; };
  // 0300 is no portamento: the note latches the selected ON
  note(4,0,OFF); p[4]->newData[1][DIV_PAT_INS]=ON; bare(2); fx(4,2,0x03,0); p[4]->newData[3][DIV_PAT_NOTE]=DIV_NOTE_REL;
  // E1xy still sends a note-on
  note(4,4,OFF); p[4]->newData[5][DIV_PAT_INS]=ON; bare(6); fx(4,6,0xe1,0x11); p[4]->newData[7][DIV_PAT_NOTE]=DIV_NOTE_REL;
  // 0100 ends a running 03xx
  note(4,8,OFF); fx(4,9,0x03,0x10); fx(4,10,0x01,0); note(4,11,ON); p[4]->newData[12][DIV_PAT_NOTE]=DIV_NOTE_REL;
  // after a hard note off, a 03xx note is a new note-on
  note(4,13,OFF); p[4]->newData[14][DIV_PAT_NOTE]=DIV_NOTE_OFF; note(4,15,ON); fx(4,15,0x03,0x10); p[4]->newData[16][DIV_PAT_NOTE]=DIV_NOTE_REL;
  // a release on the row of a portamento instrument change ends the ON note
  fx(4,17,0x03,0); note(4,17,ON); fx(4,18,0x03,0x10); p[4]->newData[19][DIV_PAT_NOTE]=DIV_MACRO_REL; p[4]->newData[19][DIV_PAT_INS]=OFF;
  fx(4,20,0x03,0);
  int fails=0;
  auto check=[&](const char* what, bool cond) { printf("%s: %s\n",what,cond?"OK":"FAIL"); if (!cond) fails++; };
  auto run=[&](std::vector<unsigned char>& y)->bool {
    DivROMExport* ex=runExport(e,DIV_ROM_XMP_PS1,y,"out.xmp");
    int cells, levels;
    String why;
    return ex!=NULL && y.size()>72 && xmpWalk(y,cells,levels,why);
  };
  // channel 0 of order o, row r: {note, fx}
  auto cell=[&](const std::vector<unsigned char>& y, int o, int r)->std::pair<int,int> {
    auto v16=[&](size_t q)->unsigned { return y[q]|(y[q+1]<<8); };
    auto v32=[&](size_t q)->unsigned { return v16(q)|(v16(q+2)<<16); };
    unsigned yChans=y[8], ordOff=v32(28), patOff=v32(32);
    unsigned pi=y[ordOff+o];
    size_t q=v32(patOff+pi*8);
    std::pair<int,int> got(-1,-1);
    for (int n=0; n<=r*(int)yChans; n++) {
      unsigned char m=y[q++];
      int nt=0, f=0;
      if (m&1) nt=y[q++];
      if (m&2) q++;
      if (m&4) q++;
      if (m&8) f=y[q++];
      if (m&16) q++;
      if (m&32) q+=3;
      if (n==r*(int)yChans) got=std::make_pair(nt,f);
    }
    return got;
  };
  e.song.compatFlags.newInsTriggersInPorta=true;
  e.setRepeatPattern(true);
  std::vector<unsigned char> y;
  bool ok=run(y);
  check("xmp export",ok);
  check("the analysis pass leaves pattern repeat as it found it",e.getRepeatPattern());
  e.setRepeatPattern(false);
  if (!ok) { fflush(stdout); _exit(1); }
  check("instrument-only row: release of an OFF note stays keyed on",cell(y,0,2).first==0);
  check("instrument-only row: release of an ON note keys off",cell(y,0,5).first==97);
  check("FC on an OFF note is dropped",cell(y,0,7).second==0);
  check("FC on an ON note is key off (14)",cell(y,0,9).second==0x14);
  check("portamento instrument change latches OFF",cell(y,0,12).first==0);
  check("jump: order 2 release follows order 0's OFF note",cell(y,2,0).first==0);
  check("hard note off keys off",cell(y,3,1).first==97);
  check("0300 note latches ON",cell(y,4,3).first==97);
  check("E1xy note latches ON",cell(y,4,7).first==97);
  check("release on the porta instrument-change row ends the ON note",cell(y,4,19).first==97);
  e.song.compatFlags.newInsTriggersInPorta=false;
  ok=run(y);
  check("portamento without the null note-on keeps ON",ok && cell(y,0,12).first==97);
  check("0100 ends portamento, the next note latches ON",ok && cell(y,4,12).first==97);
  check("03xx note after a hard off latches ON",ok && cell(y,4,16).first==97);
  printf("xmrel: %s\n",fails?"FAIL":"PASS");
  fflush(stdout);
  _exit(fails?1:0);
}

static int xmEdgeArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  DivSubSong* sub=e.curSubSong;
  int chans=e.getTotalChannelCount();
  const int A=200, B=201, Z=202;
  sub->ordersLen=3;
  for (int c=0; c<chans; c++) for (int o=0; o<3; o++) sub->orders.ord[c][o]=Z;
  sub->orders.ord[0][0]=A; sub->orders.ord[0][1]=B; sub->orders.ord[0][2]=A;
  sub->pat[0].effectCols=MAX(1,sub->pat[0].effectCols);
  for (int c=0; c<chans; c++) sub->pat[c].getPattern(Z,true);
  DivPattern* pa=sub->pat[0].getPattern(A,true);
  DivPattern* pb=sub->pat[0].getPattern(B,true);
  pa->newData[0][DIV_PAT_NOTE]=108; pa->newData[0][DIV_PAT_INS]=0;
  pa->newData[1][DIV_PAT_FX(0)]=0x0f; pa->newData[1][DIV_PAT_FXVAL(0)]=0x20;
  pa->newData[2][DIV_PAT_FX(0)]=0x0f; pa->newData[2][DIV_PAT_FXVAL(0)]=0x00;
  pa->newData[3][DIV_PAT_FX(0)]=0x80; pa->newData[3][DIV_PAT_FXVAL(0)]=0x80;
  pb->newData[0][DIV_PAT_VOL]=63;
  // instrument E: no sample at all; instrument U: sample 0 from C-4 up, nothing below
  DivInstrument* ie=new DivInstrument; ie->name="empty"; ie->amiga.initSample=-1; ie->amiga.useNoteMap=false;
  DivInstrument* iu=new DivInstrument; iu->name="upper"; iu->amiga.useNoteMap=true;
  for (int n=0; n<180; n++) { iu->amiga.noteMap[n].freq=n; iu->amiga.noteMap[n].map=(n>=108)?0:-1; }
  e.song.ins.push_back(ie); e.song.ins.push_back(iu); e.song.insLen=(int)e.song.ins.size();
  int insE=e.song.insLen-2, insU=e.song.insLen-1;
  int fails=0;
  auto check=[&](const char* what, bool cond) { printf("%s: %s\n",what,cond?"OK":"FAIL"); if (!cond) fails++; };

  // plain XM
  std::vector<unsigned char> x;
  DivROMExport* ex=runExport(e,DIV_ROM_XM_PS1,x,"out.xm");
  check("xm export",ex!=NULL && x.size()>336);
  if (ex==NULL || x.size()<=336) { fflush(stdout); _exit(1); }
  check("xm progress ends after index 0",!ex->getProgress(0).name.empty() && ex->getProgress(1).name.empty());
  auto u16=[&](size_t o)->unsigned { return o+2<=x.size()?(x[o]|(x[o+1]<<8)):0; };
  auto u32=[&](size_t o)->unsigned { return u16(o)|(u16(o+2)<<16); };
  unsigned ordN=u16(64), xmChans=u16(68), patN=u16(70), insN=u16(72);
  check("xm three orders",ordN==3);
  check("xm second A is its own pattern",x[80]!=x[82]);
  // cells of channel 0, rows 0..3, for each pattern
  std::vector<size_t> patAt;
  std::vector<std::vector<std::array<int,5>>> ch0;
  size_t o=60+u32(60);
  for (unsigned p=0; p<patN && o+9<=x.size(); p++) {
    unsigned rows=u16(o+5), len=u16(o+7);
    size_t q=o+u32(o), end=q+len;
    std::vector<std::array<int,5>> cells;
    for (unsigned n=0; n<rows*xmChans && q<end; n++) {
      std::array<int,5> c={0,0,0,0,0};
      unsigned char m=x[q];
      if (m&0x80) { q++; for (int k=0; k<5; k++) if (m&(1<<k)) c[k]=x[q++]; }
      else { for (int k=0; k<5; k++) c[k]=x[q++]; }
      if (n%xmChans==0 && n/xmChans<4) cells.push_back(c);
    }
    ch0.push_back(cells);
    o=end;
  }
  bool shapes=ch0.size()==patN && x[80]<patN && x[82]<patN;
  for (auto& c: ch0) shapes=shapes && c.size()==4;
  check("xm patterns decode",shapes);
  if (shapes) {
    auto& a1=ch0[x[80]];
    auto& a2=ch0[x[82]];
    check("xm first A starts at volume 64",a1[0][2]==0x10+64);
    check("xm second A starts at B's volume (63 of 127 -> 32)",a2[0][2]==0x10+32);
    check("xm 0F20 becomes speed 31",a1[1][3]==0x0f && a1[1][4]==31);
    check("xm 0F00 is dropped",a1[2][3]==0 && a1[2][4]==0);
    check("xm 8080 keeps full volume",a1[3][2]==0 || a1[3][2]==0x10+64);
  }
  // instruments, each advanced by its declared header size; the file has to end exactly
  bool walk=true; unsigned emptySize=0; int keyLow=-1, keyHigh=-1, uSamples=-1;
  for (unsigned i=0; i<insN && walk; i++) {
    if (o+29>x.size()) { walk=false; break; }
    unsigned size=u32(o), ns=u16(o+27);
    if ((int)i==insE) emptySize=size;
    if ((int)i==insU && o+33+96<=x.size()) { keyLow=x[o+33+0]; keyHigh=x[o+33+95]; uSamples=ns; }
    size_t next=o+size;
    if (ns) {
      size_t sh=next, data=0;
      for (unsigned k=0; k<ns; k++) { data+=u32(sh); sh+=u32(o+29); }
      next=sh+data;
    }
    if (next>x.size()) walk=false;
    o=next;
  }
  check("xm instruments walk to the end of the file",walk && o==x.size());
  check("xm sampleless instrument declares 29 bytes",emptySize==29);
  check("xm key without a sample points past the samples",uSamples==1 && keyLow==1 && keyHigh==0);

  // xmplayer
  std::vector<unsigned char> y;
  ex=runExport(e,DIV_ROM_XMP_PS1,y,"out.xmp");
  check("xmp export",ex!=NULL && y.size()>72);
  if (ex==NULL || y.size()<=72) { fflush(stdout); _exit(1); }
  check("xmp progress ends after index 0",!ex->getProgress(0).name.empty() && ex->getProgress(1).name.empty());
  int cells, levels;
  String why;
  check("xmp walk",xmpWalk(y,cells,levels,why));
  auto v16=[&](size_t o)->unsigned { return y[o]|(y[o+1]<<8); };
  auto v32=[&](size_t o)->unsigned { return v16(o)|(v16(o+2)<<16); };
  unsigned yChans=y[8], ordOff=v32(28), patOff=v32(32), insOff=v32(36);
  unsigned a1=y[ordOff], a2=y[ordOff+2];
  check("xmp second A is its own pattern",a1!=a2);
  // levels set on channel 0, row 0 of each A (-1: none)
  auto row0Level=[&](unsigned p)->int {
    size_t q=v32(patOff+p*8);
    unsigned char m=y[q++];
    q+=(m&1)+((m>>1)&1)+((m>>2)&1)+((m>>3)&1)+((m>>4)&1);
    if ((m&32) && y[q]==1) return (int)v16(q+1);
    return -1;
  };
  (void)yChans;
  check("xmp first A sets (255,255)",row0Level(a1)==(255|(255<<8)));
  int l2=row0Level(a2);
  check("xmp second A keeps B's (126,126)",l2==-1 || l2==(126|(126<<8)));
  check("xmp key without a sample is 0xff",y[insOff+insU*208+0]==0xff && y[insOff+insU*208+95]!=0xff);
  // custom clock: the SPU dump refuses it, and the XM release fadeout follows the output rate
  {
    auto ins0Fade=[&]()->int {
      std::vector<unsigned char> z;
      if (runExport(e,DIV_ROM_XM_PS1,z,"out.xm")==NULL) return -1;
      auto z16=[&](size_t q)->unsigned { return q+2<=z.size()?(z[q]|(z[q+1]<<8)):0; };
      auto z32=[&](size_t q)->unsigned { return z16(q)|(z16(q+2)<<16); };
      size_t q=60+z32(60);
      for (unsigned p=0; p<z16(70) && q+9<=z.size(); p++) q+=z32(q)+z16(q+7);
      if (q+241>z.size() || z16(q+27)==0) return -1;
      return (int)z16(q+239);
    };
    // a slow linear release on instrument 0, so the fadeout lands inside 2..4095
    DivInstrumentPS1 keep=e.song.ins[0]->ps1;
    e.song.ins[0]->ps1.useEnv=true;
    e.song.ins[0]->ps1.setADSR2((e.song.ins[0]->ps1.getADSR2()&~0x3f)|16);
    std::vector<unsigned char> d;
    bool stockDump=runExport(e,DIV_ROM_SPUDUMP,d,"out.spd")!=NULL;
    int fStock=ins0Fade();
    e.song.systemFlags[0].set("customClock",16934400);
    e.updateSysFlags(0,false,false);
    bool halfDump=runExport(e,DIV_ROM_SPUDUMP,d,"out.spd")!=NULL;
    int fHalf=ins0Fade();
    e.song.systemFlags[0].remove("customClock");
    e.updateSysFlags(0,false,false);
    e.song.ins[0]->ps1=keep;
    printf("custom clock 16934400: SPU dump %s (stock %s), XM fadeout of instrument 0 %d (stock %d)\n",halfDump?"exported":"refused",stockDump?"exported":"refused",fHalf,fStock);
    check("SPU dump exports at the stock clock and refuses a custom one",stockDump && !halfDump);
    check("XM fadeout at half the output rate is half the stock one",fStock>2 && fStock<4095 && abs(fHalf*2-fStock)<=1);
  }
  printf("%s edge cases: %s\n",songPath,fails?"FAIL":"ALL OK");
  fflush(stdout);
  _exit(fails?1:0);
}

static int uploadArm(const char* songPath, const char* vabPath) {
  std::vector<unsigned char> vab, song;
  if (!fileBytes(vabPath,vab) || vab.size()<32 || memcmp(vab.data(),"pBAV",4)!=0) { printf("bad VAB %s\n",vabPath); return 1; }
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  int nprog=vab[18]|(vab[19]<<8), nvag=vab[22]|(vab[23]<<8);
  size_t obase=32+128*16+(size_t)nprog*16*32;
  std::vector<std::vector<unsigned char>> bodies;
  size_t o=obase+512;
  for (int i=0; i<nvag; i++) {
    size_t sz=(size_t)(vab[obase+2*i]|(vab[obase+2*i+1]<<8))<<3;
    bodies.push_back(std::vector<unsigned char>(vab.begin()+o,vab.begin()+o+sz));
    o+=sz;
  }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  DivDispatch* d=e.getDispatch(0);
  const DivMemoryComposition* mc=d->getMemCompo(0);
  const unsigned char* mem=(const unsigned char*)d->getSampleMem(0);
  int compared=0, equal=0, spu=0;
  for (const DivMemoryEntry& m: mc->entries) {
    if (m.type!=DIV_MEMORY_SAMPLE) continue;
    compared++;
    if (e.song.sample[m.asset]->depth==DIV_SAMPLE_DEPTH_SPU_ADPCM) spu++;
    int match=-1;
    for (int i=0; i<nvag && match<0; i++) {
      if (bodies[i].size()==m.end-m.begin && memcmp(bodies[i].data(),mem+m.begin,bodies[i].size())==0) match=i;
    }
    if (match>=0) equal++;
    else printf("  sample %d (%s): %u bytes in SPU RAM, no identical VAB body\n",m.asset,e.song.sample[m.asset]->name.c_str(),(unsigned)(m.end-m.begin));
  }
  printf("%s: %d VAB bodies; %d samples (%d SPU ADPCM) uploaded; %d compared, %d byte-identical to a VAB body: %s\n",
    songPath,nvag,e.song.sampleLen,spu,compared,equal,(compared>0 && equal==compared)?"ALL EQUAL":"MISMATCH");
  // like the rvbregs arm: an init()ed engine's quit() can hang without audio/MIDI devices.
  fflush(stdout);
  _exit((compared>0 && equal==compared)?0:1);
}

// written entries of an osc buffer over [0,end): nonzero count and peak magnitude.
// -1 means "hold", nothing written there.
static void oscStats(const DivDispatchOscBuffer* b, unsigned end, int& nonZero, int& peak) {
  nonZero=0; peak=0;
  for (unsigned i=0; i<end; i++) {
    short v=b->data[i];
    if (v==-1) continue;
    if (v!=0) nonZero++;
    int m=v<0?-v:v;
    if (m>peak) peak=m;
  }
}

static int oscArm(DivEngine& e) {
  int fails=0;
  // bridge: three voices on one looped 1 kHz sine. voice 0 full volume, voice 1 volume 0,
  // voice 2 never keyed. the voice-1 control tells the after-volume tap from the raw and
  // enveloped ones, which would trace there while its volume is 0.
  {
    PS1SPUBridge b;
    const int n=28*64;
    std::vector<short> pcm(n);
    for (int i=0; i<n; i++) pcm[i]=(short)round(16000.0*sin(2.0*M_PI*i/44.1));
    std::vector<unsigned char> adpcm(PS1SPUBridge::encodedSize(n));
    size_t bytes=PS1SPUBridge::encodeADPCM(pcm.data(),n,0,n,adpcm.data(),adpcm.size());
    b.writeRAM(0x1000,adpcm.data(),bytes);
    for (int v=0; v<3; v++) {
      unsigned base=0xc00+v*16;
      unsigned short vol=(v==0)?0x3fff:0;
      b.writeReg(base+0,vol);
      b.writeReg(base+2,vol);
      b.writeReg(base+4,0x1000);
      b.writeReg(base+6,0x1000>>3);
      b.writeReg(base+8,0x000f);
      b.writeReg(base+10,0x0000);
    }
    b.writeReg(0xd88,0x0003);
    const size_t frames=44100/10, half=frames/2;
    std::vector<short> L(frames), R(frames);
    std::vector<std::vector<short>> voice(PS1SPUBridge::VOICES,std::vector<short>(frames,0x5555));
    short* vp[PS1SPUBridge::VOICES];
    for (int v=0; v<PS1SPUBridge::VOICES; v++) vp[v]=voice[v].data();
    b.render(L.data(),R.data(),half,vp);
    // voice 1 was keyed with the others: raising its volume now, without a new key-on, has
    // to make it trace from here on, which shows it was running while it stayed flat.
    b.writeReg(0xc10,0x3fff);
    b.writeReg(0xc12,0x3fff);
    short* vp2[PS1SPUBridge::VOICES];
    for (int v=0; v<PS1SPUBridge::VOICES; v++) vp2[v]=voice[v].data()+half;
    b.render(L.data()+half,R.data()+half,frames-half,vp2);
    for (int v=0; v<3; v++) {
      int nz[2]={0,0}, peak=0;
      for (size_t i=0; i<frames; i++) {
        if (voice[v][i]!=0) nz[i>=half]++;
        int m=voice[v][i]<0?-voice[v][i]:voice[v][i];
        if (m>peak) peak=m;
      }
      bool ok;
      const char* what;
      if (v==0) { ok=nz[0]>(int)half/2 && nz[1]>(int)half/2; what="full volume"; }
      else if (v==1) { ok=nz[0]==0 && nz[1]>(int)half/2; what="keyed at volume 0, raised to full at the half"; }
      else { ok=nz[0]==0 && nz[1]==0; what="never keyed"; }
      printf("bridge voice %d (%s): nonzero first half=%d/%u second half=%d/%u peak=%d -> %s\n",v,what,nz[0],(unsigned)half,nz[1],(unsigned)(frames-half),peak,ok?"PASS":"FAIL");
      if (!ok) fails++;
    }
    // the voice trace against the mix: voice 0 alone, centred, so mix L == voice 0 up to
    // the main volume.
    printf("bridge RMS first half, mix L=%.1f voice 0=%.1f\n",rmsOf(L,0,half),rmsOf(voice[0],0,half));
    // without the voices argument the ring is not read and the mix is unchanged
    PS1SPUBridge c;
    c.writeRAM(0x1000,adpcm.data(),bytes);
    for (int v=0; v<3; v++) {
      unsigned base=0xc00+v*16;
      unsigned short vol=(v==0)?0x3fff:0;
      c.writeReg(base+0,vol); c.writeReg(base+2,vol); c.writeReg(base+4,0x1000);
      c.writeReg(base+6,0x1000>>3); c.writeReg(base+8,0x000f); c.writeReg(base+10,0x0000);
    }
    c.writeReg(0xd88,0x0003);
    std::vector<short> L2(frames), R2(frames);
    c.render(L2.data(),R2.data(),half);
    c.writeReg(0xc10,0x3fff);
    c.writeReg(0xc12,0x3fff);
    c.render(L2.data()+half,R2.data()+half,frames-half);
    bool same=(L==L2 && R==R2);
    printf("mix with vs without voice output: %s -> %s\n",same?"identical":"DIFFERENT",same?"PASS":"FAIL");
    if (!same) fails++;
  }
  // bridge: a pitch-mod source is heard through its own volume, so it traces in its own scope.
  // PMON bit 4 makes voice 4 the target and voice 3 its source; both play the sine at full volume.
  {
    PS1SPUBridge b;
    const int n=28*64;
    std::vector<short> pcm(n);
    for (int i=0; i<n; i++) pcm[i]=(short)round(16000.0*sin(2.0*M_PI*i/44.1));
    std::vector<unsigned char> adpcm(PS1SPUBridge::encodedSize(n));
    size_t bytes=PS1SPUBridge::encodeADPCM(pcm.data(),n,0,n,adpcm.data(),adpcm.size());
    b.writeRAM(0x1000,adpcm.data(),bytes);
    for (int v=3; v<5; v++) {
      unsigned base=0xc00+v*16;
      b.writeReg(base+0,0x3fff);
      b.writeReg(base+2,0x3fff);
      b.writeReg(base+4,0x1000);
      b.writeReg(base+6,0x1000>>3);
      b.writeReg(base+8,0x000f);
      b.writeReg(base+10,0x0000);
    }
    b.writeReg(0xd90,0x0010);
    b.writeReg(0xd88,0x0018);
    const size_t frames=44100/10;
    std::vector<short> L(frames), R(frames);
    std::vector<std::vector<short>> voice(PS1SPUBridge::VOICES,std::vector<short>(frames,0x5555));
    short* vp[PS1SPUBridge::VOICES];
    for (int v=0; v<PS1SPUBridge::VOICES; v++) vp[v]=voice[v].data();
    b.render(L.data(),R.data(),frames,vp);
    for (int v=3; v<5; v++) {
      int nz=0, peak=0;
      for (size_t i=0; i<frames; i++) {
        if (voice[v][i]!=0) nz++;
        int m=voice[v][i]<0?-voice[v][i]:voice[v][i];
        if (m>peak) peak=m;
      }
      bool ok=nz>(int)frames/2;
      printf("bridge pitch-mod voice %d (%s): nonzero=%d/%u peak=%d -> %s\n",v,v==3?"source":"target",nz,(unsigned)frames,peak,ok?"PASS":"FAIL");
      if (!ok) fails++;
    }
  }
  // platform: channel 0 plays, channel 1 idle; read their osc buffers.
  {
    DivSample* s=newSample(44100,44100);
    for (unsigned int i=0; i<s->samples; i++) s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/44100));
    int si=addSample(e,s);
    int ins=addPS1Ins(e,si,false,false,false);
    DivPlatformPS1 p;
    p.init(&e,24,44100,DivConfig());
    p.renderSamples(0);
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,ins));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
    const size_t total=44100/4, tickLen=44100/60;
    std::vector<short> L(total), R(total);
    size_t pos=0;
    while (pos<total) {
      p.tick(true);
      size_t n=std::min(tickLen,total-pos);
      short* bufs[2]={&L[pos],&R[pos]};
      p.acquire(bufs,n);
      pos+=n;
    }
    for (int ch=0; ch<2; ch++) {
      DivDispatchOscBuffer* b=p.getOscBuffer(ch);
      int nz, peak;
      oscStats(b,b->needle>>16,nz,peak);
      bool ok=(ch==0)?(nz>(int)(b->needle>>17)):(nz==0);
      printf("platform channel %d (%s): osc nonzero=%d of %u entries, peak=%d -> %s\n",ch,ch==0?"note on":"idle",nz,b->needle>>16,peak,ok?"PASS":"FAIL");
      if (!ok) fails++;
    }
    p.quit();
  }
  printf("osc: %s\n",fails?"FAIL":"ALL PASS");
  return fails?1:0;
}


// PS2 SPU2 as two PS1 cores: output rate 48 kHz; a 1 kHz tone sampled at 48 kHz
// plays at 1 kHz on C-4 (in tune at the 48 kHz pitch scale); a voice on core 0 (channel 0) and one on core 1 (channel 24) each sound alone,
// each stays silent when only the other plays, and together their output is the sum of the
// two solo renders sample for sample.
static int ps2Arm(DivEngine& e) {
  const int srate=48000;
  DivSample* s=newSample(srate,srate);
  for (int i=0; i<srate; i++) s->data16[i]=(short)round(12000.0*sin(2.0*M_PI*1000.0*i/srate));
  s->loop=true; s->loopStart=0; s->loopEnd=srate; s->loopMode=DIV_SAMPLE_LOOP_FORWARD;
  int ss=addSample(e,s);
  int ins=addPS1Ins(e,ss,false,false,false);
  bool ok=true;
  auto check=[&](const char* what, bool pass) {
    printf("  %s: %s\n",what,pass?"OK":"FAIL");
    if (!pass) ok=false;
  };
  const size_t frames=srate/2;
  auto render=[&](bool on0, bool on24, std::vector<short>& L, std::vector<short>& R, int& rate) {
    DivPlatformPS2 p;
    p.init(&e,48,srate,DivConfig());
    p.renderSamples(0);
    rate=p.rate;
    if (on0) { p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,ins)); p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108)); }
    if (on24) { p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,24,ins)); p.dispatch(DivCommand(DIV_CMD_NOTE_ON,24,103)); }
    L.assign(frames,0); R.assign(frames,0);
    const size_t tickLen=srate/60;
    short bl[tickLen], br[tickLen];
    short* bufs[2]={bl,br};
    for (size_t done=0; done<frames; done+=tickLen) {
      p.tick(true);
      size_t n=MIN(tickLen,frames-done);
      p.acquire(bufs,n);
      memcpy(&L[done],bl,n*sizeof(short));
      memcpy(&R[done],br,n*sizeof(short));
    }
    p.quit();
  };
  std::vector<short> aL,aR,bL,bR,cL,cR,zL,zR;
  int rA=0, rB=0, rC=0, rZ=0;
  render(true,false,aL,aR,rA);
  render(false,true,bL,bR,rB);
  render(true,true,cL,cR,rC);
  render(false,false,zL,zR,rZ);
  printf("ps2: rate %d\n",rA);
  check("output rate is 48000",rA==48000 && rB==48000 && rC==48000);
  report("  core 0 alone: ",aL,aR,rA,"-");
  report("  core 1 alone: ",bL,bR,rB,"-");
  double ra=rmsOf(aL,1024,frames-1024), rb=rmsOf(bL,1024,frames-1024), rz=rmsOf(zL,0,frames);
  auto zcHz=[&](const std::vector<short>& v) {
    size_t c=0, f=0, l=0;
    for (size_t i=1025; i<v.size(); i++) if (v[i-1]<0 && v[i]>=0) { if (!c) f=i; l=i; c++; }
    return c>1?(double)(c-1)*srate/(double)(l-f):0.0;
  };
  double hz0=zcHz(aL);
  printf("  core 0 C-4 plays at %.2f Hz\n",hz0);
  check("C-4 on a 48 kHz 1 kHz tone plays at 1 kHz (+-1 Hz)",fabs(hz0-1000.0)<1.0);
  check("core 0 voice sounds",ra>1000.0);
  check("core 1 voice sounds",rb>1000.0);
  check("no notes is silent",rz==0.0);
  size_t mismatch=0;
  for (size_t i=0; i<frames; i++) {
    int sl=CLAMP((int)aL[i]+(int)bL[i],-32768,32767), sr=CLAMP((int)aR[i]+(int)bR[i],-32768,32767);
    if (cL[i]!=sl || cR[i]!=sr) mismatch++;
  }
  printf("  both vs sum of solos: %u of %u frames differ\n",(unsigned)mismatch,(unsigned)frames);
  check("both cores = core 0 + core 1",mismatch==0);
  {
    // poke: 0xd80 (main volume left) reaches core 0, 0x1d80 core 1, each in its own register pool
    DivPlatformPS2 p;
    p.init(&e,48,srate,DivConfig());
    p.poke(0xd80,0x1234);
    p.poke(0x1d80,0x2345);
    unsigned short* r0=(unsigned short*)p.getCore(0).getRegisterPool();
    unsigned short* r1=(unsigned short*)p.getCore(1).getRegisterPool();
    unsigned int at=(0xd80-0xc00)>>1;
    printf("  poke: core 0 reg d80=%04x, core 1 reg d80=%04x\n",r0[at],r1[at]);
    check("poke 0xd80 writes core 0, 0x1d80 core 1",r0[at]==0x1234 && r1[at]==0x2345);
    p.quit();
  }
  printf("ps2: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}


// ps2song <in.fur> <out.fur>: switches chip 0 of a PS1 song to the PS2 SPU2 (patterns kept,
// on channels 1-24), saves it, loads the saved file back and checks the chip and channel count
// survived the round trip.
// hash of every pattern in channel c of subsong 0, by order index; c=-1 is the hash of an
// all-empty channel
// PS2 shared 2 MB sample RAM: two 10 s fillers push a 2 kHz sample past 512 KB; it must load and
// play at 2 kHz from either core, and with reverb on both cores (both work areas above 512 KB)
// the samples in the shared RAM must come out untouched while both cores' reverb rings.
static int ps2RamArm(DivEngine& e) {
  const int srate=48000;
  bool ok=true;
  auto check=[&](const char* what, bool pass) {
    printf("  %s: %s\n",what,pass?"OK":"FAIL");
    if (!pass) ok=false;
  };
  int fill[2];
  for (int k=0; k<2; k++) {
    DivSample* f=newSample(srate*10,srate);
    for (int i=0; i<srate*10; i++) f->data16[i]=(short)round(9000.0*sin(2.0*M_PI*(300.0+200.0*k)*i/srate));
    fill[k]=addSample(e,f);
  }
  DivSample* t=newSample(srate,srate);
  for (int i=0; i<srate; i++) t->data16[i]=(short)round(12000.0*sin(2.0*M_PI*2000.0*i/srate));
  t->loop=true; t->loopStart=0; t->loopEnd=srate; t->loopMode=DIV_SAMPLE_LOOP_FORWARD;
  int st=addSample(e,t);
  int ins=addPS1Ins(e,st,false,false,false);
  int insRvb=addPS1Ins(e,st,true,false,false);
  (void)fill;
  auto zcHz=[&](const std::vector<short>& v, size_t from) {
    size_t c=0, f=0, l=0;
    for (size_t i=from+1; i<v.size(); i++) if (v[i-1]<0 && v[i]>=0) { if (!c) f=i; l=i; c++; }
    return c>1?(double)(c-1)*srate/(double)(l-f):0.0;
  };
  const size_t tickLen=srate/60;
  auto run=[&](DivPlatformPS2& p, int ch, int in, size_t frames, size_t offAt, std::vector<short>& L) {
    p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,ch,in));
    p.dispatch(DivCommand(DIV_CMD_NOTE_ON,ch,108));
    L.assign(frames,0);
    short bl[tickLen], br[tickLen];
    short* bufs[2]={bl,br};
    for (size_t done=0; done<frames; done+=tickLen) {
      if (done>=offAt && done<offAt+tickLen) p.dispatch(DivCommand(DIV_CMD_NOTE_OFF,ch));
      p.tick(true);
      size_t n=MIN(tickLen,frames-done);
      p.acquire(bufs,n);
      memcpy(&L[done],bl,n*sizeof(short));
    }
  };
  {
    DivPlatformPS2 p;
    p.init(&e,48,srate,DivConfig());
    p.renderSamples(0);
    size_t begin=0, end=0;
    const DivMemoryComposition* mc=p.getMemCompo(0);
    for (const DivMemoryEntry& m: mc->entries) if (m.type==DIV_MEMORY_SAMPLE && m.asset==st) { begin=m.begin; end=m.end; }
    printf("ps2ram: 2 kHz sample at %06x-%06x, capacity %u, sample area ends at %u\n",(unsigned)begin,(unsigned)end,(unsigned)mc->capacity,(unsigned)p.getSampleMemCapacity(0));
    check("the sample past 512 KB is loaded",p.isSampleLoaded(0,st) && begin>=PS1SPUBridge::RAM_SIZE);
    check("capacity is 2 MB",mc->capacity==DivPlatformPS2::RAM_SIZE);
    std::vector<short> L;
    for (int ch: {0,24}) {
      run(p,ch,ins,srate/2,srate,L);
      double hz=zcHz(L,1024), r=rmsOf(L,1024,srate/2-1024);
      printf("  channel %d: %.2f Hz, rms %.0f\n",ch+1,hz,r);
      check(ch?"core 1 plays it at 2 kHz":"core 0 plays it at 2 kHz",fabs(hz-2000.0)<2.0 && r>1000.0);
      p.reset();
    }
    p.quit();
  }
  {
    // reverb on (preset 2): both work areas at the top, past 512 KB
    DivConfig f;
    f.set("reverbPreset",2);
    DivPlatformPS2 p;
    p.init(&e,48,srate,f);
    p.renderSamples(0);
    const DivMemoryComposition* mc=p.getMemCompo(0);
    size_t rvbLo=DivPlatformPS2::RAM_SIZE, rvbN=0, smpHi=0;
    for (const DivMemoryEntry& m: mc->entries) {
      if (m.type==DIV_MEMORY_ECHO) { rvbLo=MIN(rvbLo,m.begin); rvbN++; printf("  %s %06x-%06x\n",m.name.c_str(),(unsigned)m.begin,(unsigned)m.end); }
      if (m.type==DIV_MEMORY_SAMPLE) smpHi=MAX(smpHi,m.end);
    }
    unsigned int area=DivPlatformPS1::reverbAreaSize(f);
    check("two work areas, the top 2x the preset's size, samples below them",rvbN==2 && rvbLo==DivPlatformPS2::RAM_SIZE-2*area && smpHi<=rvbLo && p.isSampleLoaded(0,st));
    // each core alone (reset between): the note is off at 0.25 s; 0.75-1 s is reverb tail, and
    // the same note with no reverb send is the control
    std::vector<short> L0, L1, C0, C1;
    const unsigned char* ram=(const unsigned char*)p.getSharedRam();
    // nonzero bytes in core 0's area (the top one) and core 1's (below it)
    auto ringing=[&](size_t& a0, size_t& a1) {
      a0=a1=0;
      for (size_t a=DivPlatformPS2::RAM_SIZE-area; a<DivPlatformPS2::RAM_SIZE; a++) if (ram[a]) a0++;
      for (size_t a=DivPlatformPS2::RAM_SIZE-2*area; a<DivPlatformPS2::RAM_SIZE-area; a++) if (ram[a]) a1++;
    };
    size_t w00, w01, w10, w11;
    run(p,0,insRvb,srate,srate/4,L0);
    ringing(w00,w01);
    p.reset();
    run(p,24,insRvb,srate,srate/4,L1);
    ringing(w10,w11);
    p.reset();
    printf("  nonzero work area bytes: core 0 note -> area 0 %u, area 1 %u; core 1 note -> area 0 %u, area 1 %u\n",(unsigned)w00,(unsigned)w01,(unsigned)w10,(unsigned)w11);
    check("each core's reverb writes its own area only",w00>0 && w01==0 && w10==0 && w11>0);
    run(p,0,ins,srate,srate/4,C0); p.reset();
    run(p,24,ins,srate,srate/4,C1);
    double t0=rmsOf(L0,srate*3/4,srate/4), t1=rmsOf(L1,srate*3/4,srate/4);
    double c0=rmsOf(C0,srate*3/4,srate/4), c1=rmsOf(C1,srate*3/4,srate/4);
    printf("  0.75-1 s rms: core 0 %.1f (no send %.1f), core 1 %.1f (no send %.1f)\n",t0,c0,t1,c1);
    check("both cores' reverb rings past the dry note",t0>20.0 && t1>20.0 && c0<2.0 && c1<2.0);
    const unsigned char* host=(const unsigned char*)p.getSampleMem(0);
    size_t diff=0;
    for (size_t a=0x1000; a<smpHi; a++) if (ram[a]!=host[a]) diff++;
    printf("  samples in shared RAM vs placed: %u of %u bytes differ\n",(unsigned)diff,(unsigned)(smpHi-0x1000));
    check("reverb left the samples alone",diff==0 && smpHi>0x1000);
    p.quit();
  }
  printf("ps2ram: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

// a start address write keeps the high bits it was issued with, even when they change again
// before the core applies it: two looped tones at 0x81000 (1 kHz) and 0x101000 (3 kHz) in a
// 2 MB block, start high 1, write 0x200, high 2, key on. 0x81000 must play.
static int ramHighArm() {
  bool ok=true;
  std::vector<unsigned short> ram(1024*1024,0);
  const int n=44100;
  std::vector<short> pcm(n);
  std::vector<unsigned char> enc(PS1SPUBridge::encodedSize(n));
  const struct { unsigned int at; double hz; } tone[2]={{0x81000,1000.0},{0x101000,3000.0}};
  for (int k=0; k<2; k++) {
    for (int i=0; i<n; i++) pcm[i]=(short)round(12000.0*sin(2.0*M_PI*tone[k].hz*i/44100.0));
    size_t len=PS1SPUBridge::encodeADPCM(pcm.data(),n,0,n,enc.data(),enc.size());
    memcpy((unsigned char*)ram.data()+tone[k].at,enc.data(),len);
  }
  for (int order=0; order<2; order++) {
    PS1SPUBridge b;
    b.useRAM(ram.data(),2*1024*1024);
    b.writeReg(0xc00,0x3fff);
    b.writeReg(0xc02,0x3fff);
    b.writeReg(0xc04,0x1000);
    b.writeReg(0xc08,0x000f);
    b.writeReg(0xc0a,0x0008);
    b.setVoiceStartHigh(0,1);
    b.writeReg(0xc06,0x200);
    // order 0: change the high bits before the write is applied; order 1 (control): leave them
    if (order==0) b.setVoiceStartHigh(0,2);
    b.writeReg(0xd88,1);
    std::vector<short> L(8192), R(8192);
    b.render(L.data(),R.data(),L.size());
    size_t c=0, f=0, l=0;
    for (size_t i=1025; i<L.size(); i++) if (L[i-1]<0 && L[i]>=0) { if (!c) f=i; l=i; c++; }
    double hz=c>1?(double)(c-1)*44100.0/(double)(l-f):0.0;
    bool o=fabs(hz-1000.0)<5.0;
    printf("ramhigh: high %s before the write applies: %.1f Hz (want 1000): %s\n",order?"left at 1":"changed to 2",hz,o?"OK":"FAIL");
    if (!o) ok=false;
  }
  {
    // a reverb base at or past the work area end (high bits 3, 0xfb28: 0xfeca0 samples, end at
    // 0xfeca0) must not hang the render; it reads as reverb off
    PS1SPUBridge b;
    b.useRAM(ram.data(),2*1024*1024);
    b.setReverbEnd(0xfeca0*2);
    b.writeReg(0xd84,0x3fff);
    b.writeReg(0xd86,0x3fff);
    b.writeReg(0xdc4,0x6000);
    b.writeReg(0xdfc,0x8000);
    b.writeReg(0xdfe,0x8000);
    b.setReverbBaseHigh(3);
    b.writeReg(0xda2,0xfb28);
    b.writeReg(0xdaa,0xc080);
    b.writeReg(0xc00,0x3fff);
    b.writeReg(0xc02,0x3fff);
    b.writeReg(0xc04,0x1000);
    b.writeReg(0xc08,0x000f);
    b.writeReg(0xc0a,0x0008);
    b.setVoiceStartHigh(0,1);
    b.writeReg(0xc06,0x200);
    b.writeReg(0xd98,1);
    b.writeReg(0xd88,1);
    std::vector<short> L(8192), R(8192);
    b.render(L.data(),R.data(),L.size());
    printf("ramhigh: reverb base past the area end: render returned\n");
  }
  {
    // the other order: a valid base, then the end lowered onto it, must leave the reverb off
    // (the same output as a reverb that was never on)
    std::vector<short> out[2];
    int stray=0;
    for (int k=0; k<2; k++) {
      // the first halfwords of RAM: a disabled area must not be written through index 0
      for (int i=0; i<4; i++) ram[i]=0;
      PS1SPUBridge b;
      b.useRAM(ram.data(),2*1024*1024);
      b.writeReg(0xd84,0x3fff);
      b.writeReg(0xd86,0x3fff);
      b.writeReg(0xdc4,0x6000);
      b.writeReg(0xdc6,0x7fff);
      b.writeReg(0xdfc,0x8000);
      b.writeReg(0xdfe,0x8000);
      if (k==0) {
        b.setReverbBaseHigh(3);
        b.writeReg(0xda2,0xfb28);
      }
      b.writeReg(0xdaa,0xc080);
      b.writeReg(0xc00,0x3fff);
      b.writeReg(0xc02,0x3fff);
      b.writeReg(0xc04,0x1000);
      b.writeReg(0xc08,0x000f);
      b.writeReg(0xc0a,0x0008);
      b.setVoiceStartHigh(0,1);
      b.writeReg(0xc06,0x200);
      b.writeReg(0xd98,1);
      b.writeReg(0xd88,1);
      // 4096 samples with the reverb running (k 0), then the end lowered and 4096 more
      std::vector<short> L(4096), R(4096);
      b.render(L.data(),R.data(),L.size());
      if (k==0) {
        size_t wet=0;
        for (size_t i=0; i<R.size(); i++) if (R[i]) wet++;
        printf("ramhigh: before the end moves, %u nonzero right samples\n",(unsigned)wet);
      }
      b.setReverbEnd(0xfeca0*2);
      b.render(L.data(),R.data(),L.size());
      L.insert(L.end(),R.begin(),R.end());
      out[k]=L;
      if (k==0) for (int i=0; i<4; i++) if (ram[i]) stray++;
    }
    size_t diff=0;
    for (size_t i=0; i<out[0].size(); i++) if (out[0][i]!=out[1][i]) diff++;
    bool o=diff==0 && stray==0;
    printf("ramhigh: end lowered onto a valid base: %u of %u samples differ from reverb off, %d of the first 4 RAM halfwords written: %s\n",(unsigned)diff,(unsigned)out[0].size(),stray,o?"OK":"FAIL");
    if (!o) ok=false;
  }
  {
    // an end that is not a multiple of 8 bytes (0x2002) over a base of 0x400 (0x2000 bytes): the
    // area is rounded to nothing and the render returns
    PS1SPUBridge b;
    b.useRAM(ram.data(),2*1024*1024);
    b.writeReg(0xd84,0x3fff);
    b.writeReg(0xd86,0x3fff);
    b.writeReg(0xdfc,0x8000);
    b.writeReg(0xdfe,0x8000);
    b.writeReg(0xda2,0x400);
    b.writeReg(0xdaa,0xc080);
    b.writeReg(0xc00,0x3fff);
    b.writeReg(0xc02,0x3fff);
    b.writeReg(0xc04,0x1000);
    b.writeReg(0xc08,0x000f);
    b.writeReg(0xc0a,0x0008);
    b.setVoiceStartHigh(0,1);
    b.writeReg(0xc06,0x200);
    b.writeReg(0xd98,1);
    b.writeReg(0xd88,1);
    std::vector<short> L(4096), R(4096);
    b.render(L.data(),R.data(),64);
    b.setReverbEnd(0x2002);
    b.render(L.data()+64,R.data()+64,L.size()-64);
    printf("ramhigh: end 0x2002 over base 0x2000: render returned\n");
  }
  printf("ramhigh: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

static unsigned long long ps2ChanHash(DivEngine& e, int c) {
  unsigned long long h=1469598103934665603ULL;
  DivSubSong* s=e.song.subsong[0];
  for (int o=0; o<s->ordersLen; o++) {
    DivPattern* p=(c<0)?NULL:s->pat[c].getPattern(s->orders.ord[c][o],false);
    for (int r=0; r<s->patLen; r++) for (int k=0; k<DIV_MAX_COLS; k++) {
      h^=(unsigned short)(p?p->newData[r][k]:-1); h*=1099511628211ULL;
    }
  }
  return h;
}

static int ps2SongArm(const char* inPath, const char* outPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(inPath,song)) { printf("cannot open %s\n",inPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),inPath)) { printf("load failed\n"); return 1; }
  if (e.song.system[0]!=DIV_SYSTEM_PS1) { printf("chip 0 is not PS1\n"); return 1; }
  // a second chip with a marker note, so the check below can see whether its channels move
  // with it when chip 0 grows from 24 to 48 channels
  if (e.song.systemLen==1) {
    if (!e.addSystem(DIV_SYSTEM_PS1)) { printf("addSystem failed\n"); return 1; }
    DivPattern* mk=e.curSubSong->pat[e.song.systemChans[0]].getPattern(e.curSubSong->orders.ord[e.song.systemChans[0]][0],true);
    mk->newData[0][DIV_PAT_NOTE]=60+37;
  }
  std::vector<unsigned long long> before;
  for (int c=0; c<e.getTotalChannelCount(); c++) before.push_back(ps2ChanHash(e,c));
  int oldChip0=e.song.systemChans[0];
  if (!e.changeSystem(0,DIV_SYSTEM_PS2_SPU2,false)) { printf("changeSystem failed\n"); return 1; }
  e.renderSamples();
  SafeWriter* w=e.saveFur();
  if (w==NULL) { printf("saveFur failed\n"); return 1; }
  FILE* f=fopen(outPath,"wb");
  if (f==NULL) { printf("cannot write %s\n",outPath); w->finish(); delete w; return 1; }
  fwrite(w->getFinalBuf(),1,w->size(),f);
  fclose(f);
  w->finish(); delete w;
  std::vector<unsigned char> back;
  if (!fileBytes(outPath,back)) { printf("cannot reopen %s\n",outPath); return 1; }
  DivEngine e2;
  e2.preInit(true);
  e2.setAudio(DIV_AUDIO_DUMMY);
  if (!e2.init()) return 1;
  unsigned char* b2=new unsigned char[back.size()];
  memcpy(b2,back.data(),back.size());
  if (!e2.load(b2,back.size(),outPath)) { printf("reload failed\n"); return 1; }
  bool ok=e2.song.system[0]==DIV_SYSTEM_PS2_SPU2 && e2.song.systemChans[0]==48 && e2.getTotalChannelCount()==e.getTotalChannelCount();
  // chip 0's old channels stay put, its new core-1 channels are empty, every later chip's
  // channels are shifted by the growth and carry the same pattern data as before
  int grow=48-oldChip0, moved=0;
  for (int c=0; ok && c<(int)before.size(); c++) {
    int n=c<oldChip0?c:c+grow;
    if (ps2ChanHash(e2,n)!=before[c]) { printf("channel %d (now %d) changed in the round trip\n",c,n); ok=false; }
    if (c>=oldChip0 && before[c]!=ps2ChanHash(e2,-1)) moved++;
  }
  for (int c=oldChip0; ok && c<48; c++) if (ps2ChanHash(e2,c)!=ps2ChanHash(e2,-1)) { printf("core 1 channel %d is not empty\n",c); ok=false; }
  if (ok && moved==0) { printf("no later-chip channel carried data, the check saw nothing move\n"); ok=false; }
  // init() starts the log-file thread; stop it, or exit() can block on its condition variable
  finishLogFile();
  printf("ps2song: wrote %s (%u bytes), reloaded chip 0 = %d with %d channels, %d in the song (converted song: %d): %s\n",outPath,(unsigned)back.size(),(int)e2.song.system[0],(int)e2.song.systemChans[0],e2.getTotalChannelCount(),e.getTotalChannelCount(),ok?"PASS":"FAIL");
  return ok?0:1;
}

// init() starts the log-file worker; every exit path of an arm that initialised an engine has to
// stop it or the process waits on it at exit. Idempotent, so arms that already call it are fine.
static int withLogClosed(int ret) {
  finishLogFile();
  return ret;
}

// DAW view round trip: for a span with slide, vibrato and volume-slide commands,
// clearing the span's effect cells and writing DivDAW::quantise(forward(span)) back must play
// the same per-tick curve. Run twice: the song's own compat flags, then linear pitch flipped.
// DAW view tick map: against the engine's own timestamp walk, and against a speed change
// written into the song, which must move exactly the rows after it.
static int dawMapArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  int fails=0;
  std::vector<DAWTick> m;
  bool ok=DivDAW::tickMap(&e,1<<24,m);
  int starts=0;
  for (const DAWTick& k: m) if (k.rowStart) starts++;
  e.calcSongTimestamps();
  printf("dawmap: %d ticks, %d row starts; engine walk: %d ticks, %d rows\n",(int)m.size(),starts,(int)e.curSubSong->ts.totalTicks,e.curSubSong->ts.totalRows);
  {
    // per-row lengths that differ from the first row's, for the report
    int first=0; while (first<(int)m.size() && m[first].order==m[0].order && m[first].row==m[0].row) first++;
    int odd=0, len=0;
    for (size_t i=0; i<=m.size(); i++) {
      if (i>0 && (i==m.size() || m[i].rowStart)) {
        if (len!=first && odd<6) {
          int ro=m[i-1].order, rr=m[i-1].row;
          printf("  row %d.%d lasts %d ticks (row 0: %d); effects on it:",ro,rr,len,first);
          for (int c=0; c<e.getTotalChannelCount(); c++) {
            DivPattern* pp=e.curPat[c].getPattern(e.curOrders->ord[c][ro],false);
            for (int x=0; x<e.curPat[c].effectCols; x++) if (pp->newData[rr][DIV_PAT_FX(x)]>=0) printf(" ch%d %02X%02X",c,pp->newData[rr][DIV_PAT_FX(x)],pp->newData[rr][DIV_PAT_FXVAL(x)]&0xff);
          }
          printf("\n");
          odd++;
        }
        len=0;
      }
      len++;
    }
  }
  if (!ok || m.empty() || !m[0].rowStart || m[0].order!=0 || m[0].row!=0) { printf("  first tick is not order 0 row 0 starting: FAIL\n"); fails++; }
  // the walk (DivSong::calcTimestamps) counts the song's last row at the speed before that
  // row's own 09xx/0Fxx (seen on keynote: 12 ticks where playback plays 9); the map follows
  // playback, so the totals may differ by exactly that row's change
  int lastLen=0, prevLen=0;
  {
    int i=(int)m.size()-1;
    while (i>=0 && !m[i].rowStart) { lastLen++; i--; }
    if (i>=0) lastLen++;
    i--;
    while (i>=0 && !m[i].rowStart) { prevLen++; i--; }
    if (i>=0) prevLen++;
  }
  long long dTicks=(long long)e.curSubSong->ts.totalTicks-(long long)m.size();
  bool totals=(starts==e.curSubSong->ts.totalRows) && (dTicks==0 || dTicks==prevLen-lastLen);
  printf("  rows equal the walk, ticks differ by %lld (last row %d ticks, the row before %d): %s\n",dTicks,lastLen,prevLen,totals?"OK":"FAIL");
  if (!totals) fails++;
  // every tick that is not a row start continues the row before it
  int bad=0;
  for (size_t i=1; i<m.size(); i++) if (!m[i].rowStart && (m[i].order!=m[i-1].order || m[i].row!=m[i-1].row)) bad++;
  printf("  ticks inside a row keep its position (%d breaks): %s\n",bad,bad?"FAIL":"OK");
  if (bad) fails++;
  // speed change: 0F03 on row 4 of order 0, channel 0; rows 4.. of order 0 must last 3 ticks
  auto rowLen=[&](const std::vector<DAWTick>& mm, int ord, int row) {
    int n=0;
    for (const DAWTick& k: mm) if (k.order==ord && k.row==row) n++;
    return n;
  };
  int before4=rowLen(m,0,4), before3=rowLen(m,0,3);
  if (e.curPat[0].effectCols<1) e.curPat[0].effectCols=1;
  DivPattern* p=e.curPat[0].getPattern(e.curOrders->ord[0][0],true);
  int col=e.curPat[0].effectCols-1;
  p->newData[4][DIV_PAT_FX(col)]=0x0f;
  p->newData[4][DIV_PAT_FXVAL(col)]=3;
  std::vector<DAWTick> m2;
  DivDAW::tickMap(&e,1<<24,m2);
  int after4=rowLen(m2,0,4), after5=rowLen(m2,0,5), after3=rowLen(m2,0,3);
  bool spd=(after4==3 && after5==3 && after3==before3 && before4!=3);
  printf("  0F03 on row 4: row 3 %d->%d ticks, row 4 %d->%d, row 5 ->%d: %s\n",before3,after3,before4,after4,after5,spd?"OK":"FAIL");
  if (!spd) fails++;
  printf("dawmap: %s\n",fails?"FAIL":"PASS");
  finishLogFile();
  return fails?1:0;
}

// DAW view note timing: EDxx placement in DivDAW::rollNotes against the tick where playback
// actually moves the channel's pitch register, under two delay policies.
static int dawNotesArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  int fails=0;
  // channel 0, order 0: the first note row whose note differs from the note before it
  const int chan=0;
  DivPattern* p=e.curPat[chan].getPattern(e.curOrders->ord[chan][0],true);
  short prev=-1;
  int row=-1;
  for (int r=0; r<e.curSubSong->patLen; r++) {
    short n=p->newData[r][DIV_PAT_NOTE];
    if (n<0 || n>=180) continue;
    if (prev>=0 && n!=prev) { row=r; break; }
    prev=n;
  }
  if (row<0) { printf("no pitch change in order 0\n"); return 1; }
  e.curPat[chan].effectCols++;
  const int col=e.curPat[chan].effectCols-1;
  // first tick, from the row start over two rows' span, where the channel's pitch register
  // holds `target` (the delayed note's pitch); -1 if it never does
  int target=-1;
  auto pitchTick=[&](int& rowTicks) {
    std::vector<DAWTick> m;
    DivDAW::tickMap(&e,1<<24,m);
    rowTicks=0;
    for (const DAWTick& k: m) if (k.order==0 && k.row==row) rowTicks++;
    // a row playback never reaches (after an FFxx stop) has no ticks to look at
    if (rowTicks<1) return -3;
    DAWCurve c;
    if (!DivDAW::forward(&e,chan,0,row,rowTicks*2,c)) return -2;
    if (target<0) target=c.pitch[rowTicks-1];
    for (int t=0; t<rowTicks*2; t++) if (c.pitch[t]==target) return t;
    return -1;
  };
  auto rollStart=[&]() {
    std::vector<DAWTick> m;
    DivDAW::tickMap(&e,1<<24,m);
    std::vector<DAWNote> notes;
    std::vector<DAWMark> marks;
    DivDAW::rollNotes(&e,m,chan,notes,marks);
    int rs=-1;
    for (int t=0; t<(int)m.size(); t++) if (m[t].rowStart && m[t].order==0 && m[t].row==row) { rs=t; break; }
    for (const DAWNote& n: notes) if (n.order==0 && n.row==row) return n.start-rs;
    return -1000;
  };
  int len=0;
  int base=pitchTick(len);
  int baseRoll=rollStart();
  printf("dawnotes: chan %d row %d (%d ticks): no delay -> pitch settles at tick %d, roll start +%d\n",chan,row,len,base,baseRoll);
  if (base<0 || baseRoll!=0) { printf("  baseline: FAIL\n"); fails++; return fails; }
  struct Case { int policy, val; };
  const Case cases[]={{2,5},{0,5},{0,len},{1,len},{1,len+1},{2,len+3}};
  for (const Case& c: cases) {
    e.song.compatFlags.delayBehavior=c.policy;
    p->newData[row][DIV_PAT_FX(col)]=0xed;
    p->newData[row][DIV_PAT_FXVAL(col)]=c.val;
    int l2=0;
    int play=pitchTick(l2);
    int roll=rollStart();
    // the roll puts the note where playback first plays its pitch, and leaves out a note that
    // a complete capture never plays (rollStart returns -1000 for a missing note); a failed
    // capture (-2) or an unreachable row (-3) fails the case
    bool ok=(play>=0) ? (roll==play-base) : (play==-1 && roll==-1000);
    printf("  delayBehavior %d, ED%.2X: playback first plays the note at %d, roll start +%d: %s\n",c.policy,c.val,play,roll,ok?"OK":"FAIL");
    if (!ok) fails++;
  }

  // execution order, each case written from scratch on rows 0-3 of order 0 and checked against
  // the KON/KOFF writes forward() records over rows 0-3
  p->newData[row][DIV_PAT_FX(col)]=-1;
  p->newData[row][DIV_PAT_FXVAL(col)]=-1;
  {
    short ins=-1;
    for (int r=0; r<e.curSubSong->patLen && ins<0; r++) if (p->newData[r][DIV_PAT_INS]>=0) ins=p->newData[r][DIV_PAT_INS];
    std::vector<short> saved(&p->newData[0][0],&p->newData[0][0]+5*DIV_MAX_COLS);
    const int savedCols=e.curPat[chan].effectCols;
    const int savedPolicy=e.song.compatFlags.delayBehavior;
    if (e.curPat[chan].effectCols<2) e.curPat[chan].effectCols=2;
    e.song.compatFlags.delayBehavior=2;
    auto clearRows=[&]() { for (int r=0; r<5; r++) for (int c=0; c<DIV_MAX_COLS; c++) p->newData[r][c]=-1; };
    auto put=[&](int r, short note, short fx0, short v0, short fx1, short v1) {
      p->newData[r][DIV_PAT_NOTE]=note;
      if (note>=0 && note<180) p->newData[r][DIV_PAT_INS]=ins;
      p->newData[r][DIV_PAT_FX(0)]=fx0; p->newData[r][DIV_PAT_FXVAL(0)]=v0;
      p->newData[r][DIV_PAT_FX(1)]=fx1; p->newData[r][DIV_PAT_FXVAL(1)]=v1;
    };
    std::vector<DAWTick> m;
    std::vector<DAWNote> notes;
    std::vector<int> rs, kon, koff;
    // tick map, the first starts of rows 0-4 of order 0, the roll, and forward's KON/KOFF ticks
    auto run=[&]() {
      DivDAW::tickMap(&e,1<<24,m);
      rs.assign(5,-1);
      for (int t=0; t<(int)m.size(); t++) if (m[t].rowStart && m[t].order==0 && m[t].row<5 && rs[m[t].row]<0) rs[m[t].row]=t;
      for (int r=0; r<5; r++) if (rs[r]<0 || (r>0 && rs[r]<rs[r-1])) return false;
      std::vector<DAWMark> marks;
      DivDAW::rollNotes(&e,m,chan,notes,marks);
      DAWCurve c;
      if (!DivDAW::forward(&e,chan,0,0,rs[4],c)) return false;
      kon.clear(); koff.clear();
      for (int t=0; t<rs[4]; t++) { if (c.keyOn[t]) kon.push_back(t); if (c.keyOff[t]) koff.push_back(t); }
      return true;
    };
    auto list=[](const std::vector<int>& v) { std::string o; for (int x: v) o+=" "+std::to_string(x); return o.empty()?std::string(" none"):o; };
    auto spanNotes=[&]() { std::string o; for (const DAWNote& n: notes) if (n.start<rs[4]) o+=" "+std::to_string(n.start)+"-"+std::to_string(n.end); return o.empty()?std::string(" none"):o; };
    if (ins<0) { printf("  no instrument in order 0: FAIL\n"); fails++; }
    else {
      // lax: a pending EDxx is replaced by the next row's own, so that row's note never plays
      clearRows();
      put(0,60,-1,-1,-1,-1);
      if (!run()) { printf("  rows 0-4 of order 0 are not played in order: FAIL\n"); fails++; }
      else {
        const int L0=rs[1]-rs[0], L1=rs[2]-rs[1];
        clearRows();
        put(0,60,0xed,L0+2,-1,-1);
        put(1,64,0xed,3,-1,-1);
        bool r1=run();
        int want=rs[1]+3;
        bool okKon=r1 && kon.size()==1 && kon[0]==want;
        int seen=0; bool okRoll=true;
        for (const DAWNote& n: notes) if (n.start<rs[4]) { seen++; if (n.start!=want || n.note!=64) okRoll=false; }
        okRoll=okRoll && seen==1;
        bool fit=(L1>3);
        printf("  lax ED%.2X then ED03 next row: playback KON at%s (want %d only), roll notes%s: %s\n",L0+2,list(kon).c_str(),want,spanNotes().c_str(),!fit?"SKIP (row 1 too short)":(okKon && okRoll)?"OK":"FAIL");
        if (fit && !(okKon && okRoll)) fails++;
        // ECxx counts from the delayed start: ED02 EC04 ends the note at 6
        clearRows();
        put(0,60,0xed,2,0xec,4);
        bool r2=run();
        bool cutKoff=false;
        for (int t: koff) if (t==6) cutKoff=true;
        bool kon2=r2 && !kon.empty() && kon[0]==2;
        bool roll2=false;
        for (const DAWNote& n: notes) if (n.start==2) roll2=(n.end==6 && n.endKind==DAW_END_CUT);
        bool fit2=(6<rs[4]);
        printf("  ED02 EC04: playback KON at%s KOFF at%s (want KON 2, KOFF 6), roll notes%s: %s\n",list(kon).c_str(),list(koff).c_str(),spanNotes().c_str(),!fit2?"SKIP (rows too short)":(kon2 && cutKoff && roll2)?"OK":"FAIL");
        if (fit2 && !(kon2 && cutKoff && roll2)) fails++;
        // an ECxx in a later row ends the note; lengthening it past there removes that ECxx
        clearRows();
        put(0,60,-1,-1,-1,-1);
        put(1,-1,0xec,2,-1,-1);
        bool r3=run();
        DAWNote a; bool gotA=false;
        for (const DAWNote& n: notes) if (n.start==0 && n.order==0 && n.row==0) { a=n; gotA=true; }
        bool before=r3 && gotA && a.end==rs[1]+2 && a.endKind==DAW_END_CUT && a.endRow==1;
        bool beforeKoff=false;
        for (int t: koff) if (t==rs[1]+2) beforeKoff=true;
        printf("  EC02 on row 1: playback KOFF at%s, roll notes%s (want end %d by the row 1 cut): %s\n",list(koff).c_str(),spanNotes().c_str(),rs[1]+2,(before && beforeKoff)?"OK":"FAIL");
        if (!(before && beforeKoff)) fails++;
        const int newEnd=rs[2]+1;
        bool set=gotA && DivDAW::setNoteEnd(&e,m,chan,a,newEnd);
        bool r4=run();
        bool newKoff=false, oldKoff=false;
        for (int t: koff) { if (t==newEnd) newKoff=true; if (t==rs[1]+2) oldKoff=true; }
        bool rollEnd=false;
        for (const DAWNote& n: notes) if (n.start==0 && n.row==0) rollEnd=(n.end==newEnd);
        printf("  lengthen to %d: %s, playback KOFF at%s (want %d, not %d), roll notes%s: %s\n",newEnd,set?"done":"refused",list(koff).c_str(),newEnd,rs[1]+2,spanNotes().c_str(),(set && r4 && newKoff && !oldKoff && rollEnd)?"OK":"FAIL");
        if (!(set && r4 && newKoff && !oldKoff && rollEnd)) fails++;
        auto rowsSame=[&](const std::vector<short>& snap) { return memcmp(snap.data(),&p->newData[0][0],snap.size()*sizeof(short))==0; };
        auto noteAt=[&](int row, DAWNote& out) { for (const DAWNote& n: notes) if (n.order==0 && n.row==row) { out=n; return true; } return false; };
        // an off left between the note and the new end: the resize must be refused and write nothing
        clearRows();
        put(0,60,0xec,2,-1,-1);
        put(1,DIV_NOTE_OFF,-1,-1,-1,-1);
        {
          bool rr=run();
          DAWNote a2;
          bool got=rr && noteAt(0,a2);
          std::vector<short> snap(&p->newData[0][0],&p->newData[0][0]+5*DIV_MAX_COLS);
          bool refused=got && !DivDAW::setNoteEnd(&e,m,chan,a2,rs[2]+1);
          printf("  EC02 then an off on row 1, lengthen to %d: %s, pattern unchanged: %s\n",rs[2]+1,refused?"refused":"done",rowsSame(snap)?"yes":"no");
          if (!refused || !rowsSame(snap)) fails++;
        }
        // lax: an off with EDxx written into row 2 would replace row 1's pending delay and drop
        // that note; the resize must be refused
        clearRows();
        put(0,60,-1,-1,-1,-1);
        put(1,64,0xed,L1+3,-1,-1);
        {
          bool rr=run();
          DAWNote a2;
          bool got=rr && noteAt(0,a2);
          bool laterThere=false;
          for (const DAWNote& n: notes) if (n.row==1 && n.start==rs[2]+3) laterThere=true;
          std::vector<short> snap(&p->newData[0][0],&p->newData[0][0]+5*DIV_MAX_COLS);
          bool refused=got && !DivDAW::setNoteEnd(&e,m,chan,a2,rs[2]+1);
          printf("  lax ED%.2X on row 1 (note at %d: %s), end row 0's note at %d: %s, pattern unchanged: %s\n",L1+3,rs[2]+3,laterThere?"yes":"no",rs[2]+1,refused?"refused":"done",rowsSame(snap)?"yes":"no");
          if (!laterThere || !refused || !rowsSame(snap)) fails++;
        }
        // the speed playback checks against, not the ticks a row lasts: with virtual tempo 1:2
        // rows last twice their speed, and strict policy ignores an EDxx at or above the speed
        {
          const short vN=e.curSubSong->virtualTempoN, vD=e.curSubSong->virtualTempoD;
          e.curSubSong->virtualTempoN=1;
          e.curSubSong->virtualTempoD=2;
          e.song.compatFlags.delayBehavior=0;
          clearRows();
          put(0,60,-1,-1,-1,-1);
          bool rr=run();
          const int L=rr?rs[1]-rs[0]:0, sp=rr?m[rs[0]].speed:0;
          clearRows();
          put(0,60,0xed,sp+1,-1,-1);
          bool rr2=run();
          DAWNote a2;
          bool got=rr2 && noteAt(0,a2);
          int k0=kon.empty()?-1:kon[0];
          bool okv=rr && rr2 && L>sp+1 && got && a2.start==k0;
          printf("  virtual tempo 1:2, strict: row 0 lasts %d ticks at speed %d, ED%.2X: playback KON at%s, roll start %d: %s\n",L,sp,sp+1,list(kon).c_str(),got?a2.start:-1,okv?"OK":"FAIL");
          if (!okv) fails++;
          // and a move to that offset is refused
          bool mvRefused=got && !DivDAW::moveNote(&e,m,chan,a2,rs[0]+sp+1,a2.note);
          printf("  move to offset %d refused: %s\n",sp+1,mvRefused?"OK":"FAIL");
          if (!mvRefused) fails++;
          e.curSubSong->virtualTempoN=vN;
          e.curSubSong->virtualTempoD=vD;
          e.song.compatFlags.delayBehavior=2;
        }
        // first row start of (order 0, row) in a fresh map, -1 if not played
        auto startOf=[&](std::vector<DAWTick>& mm, int row) {
          DivDAW::tickMap(&e,1<<24,mm);
          for (int t=0; t<(int)mm.size(); t++) if (mm[t].rowStart && mm[t].order==0 && mm[t].row==row) return t;
          return -1;
        };
        if (e.curPat[chan].effectCols<3) e.curPat[chan].effectCols=3;
        // two EDxx in the target row: the move is refused and writes nothing
        clearRows();
        put(0,60,-1,-1,-1,-1);
        put(1,-1,0xed,2,0xed,5);
        {
          bool rr=run();
          DAWNote a2;
          bool got=rr && noteAt(0,a2);
          std::vector<short> snap(&p->newData[0][0],&p->newData[0][0]+5*DIV_MAX_COLS);
          bool refused=got && !DivDAW::moveNote(&e,m,chan,a2,rs[1]+3,a2.note);
          printf("  ED02 ED05 in the target row, move to row 1 + 3: %s, pattern unchanged: %s\n",refused?"refused":"done",rowsSame(snap)?"yes":"no");
          if (!refused || !rowsSame(snap)) fails++;
        }
        // lax: OFF + ED08 + FF00 on row 1 stops playback after the delayed row; a resize that
        // removes that EDxx moves the stop, so it is refused
        clearRows();
        put(0,60,-1,-1,-1,-1);
        put(1,DIV_NOTE_OFF,0xed,L1+2,0xff,0);
        {
          std::vector<DAWTick> mm;
          int r1=startOf(mm,1);
          int r2=(r1>=0)?r1+(int)0:-1;
          std::vector<DAWNote> nn;
          std::vector<DAWMark> mk;
          DivDAW::rollNotes(&e,mm,chan,nn,mk);
          DAWNote a2; bool got=false;
          for (const DAWNote& x: nn) if (x.order==0 && x.row==0) { a2=x; got=true; }
          int L1=(r1>=0)?(int)mm.size()-r1:0;
          (void)r2;
          int newEnd=(r1>=0)?a2.end+1:-1;
          std::vector<short> snap(&p->newData[0][0],&p->newData[0][0]+5*DIV_MAX_COLS);
          bool refused=got && newEnd<(int)mm.size() ? !DivDAW::setNoteEnd(&e,mm,chan,a2,newEnd) : true;
          bool same2=rowsSame(snap);
          std::vector<DAWTick> mm2;
          DivDAW::tickMap(&e,1<<24,mm2);
          printf("  OFF+EDxx (row 1 length + 2)+FF00 on row 1: map %d ticks (row 1 at %d, %d after), note ends %d, resize to %d: %s, pattern unchanged: %s, map now %d\n",(int)mm.size(),r1,L1,got?a2.end:-1,newEnd,refused?"refused":"done",same2?"yes":"no",(int)mm2.size());
          if (!got || !refused || !same2 || mm2.size()!=mm.size()) fails++;
        }
        // a loop reset restores the song speed before the row runs: one order, 0903 0F03 on row 0,
        // 0D03 on row 1 (jump past the end, back to row 3), strict policy, ED04 on row 3
        {
          const int oLen=e.curSubSong->ordersLen;
          const unsigned char lm=e.song.compatFlags.loopModality;
          e.curSubSong->ordersLen=1;
          e.song.compatFlags.loopModality=0;
          // other channels' song-control effects on rows 0-4 (keynote sets its speed there) would
          // override the ones written here
          std::vector<std::vector<short>> others;
          for (int c=0; c<e.getTotalChannelCount(); c++) {
            DivPattern* q=e.curPat[c].getPattern(e.curOrders->ord[c][0],true);
            others.push_back(std::vector<short>(&q->newData[0][0],&q->newData[0][0]+5*DIV_MAX_COLS));
            if (c==chan) continue;
            for (int r=0; r<5; r++) for (int x=0; x<DIV_MAX_EFFECTS; x++) {
              short fx=q->newData[r][DIV_PAT_FX(x)];
              if (fx==0x09 || fx==0x0f || fx==0x0b || fx==0x0d || fx==0xff || fx==0xf0 || fx==0xfd || fx==0xfe) { q->newData[r][DIV_PAT_FX(x)]=-1; q->newData[r][DIV_PAT_FXVAL(x)]=-1; }
            }
          }
          e.song.compatFlags.delayBehavior=0;
          clearRows();
          put(0,-1,0x09,3,0x0f,3);
          put(1,-1,0x0d,3,-1,-1);
          put(3,60,0xed,4,-1,-1);
          std::vector<DAWTick> mm;
          int r3=startOf(mm,3);
          std::vector<DAWNote> nn;
          std::vector<DAWMark> mk;
          DivDAW::rollNotes(&e,mm,chan,nn,mk);
          int rollAt=-1;
          for (const DAWNote& x: nn) if (x.order==0 && x.row==3) rollAt=x.start;
          DAWCurve c;
          bool cap=DivDAW::forward(&e,chan,0,0,(int)mm.size(),c);
          int konAt=-1;
          for (int t=(r3<0?0:r3); t<c.ticks() && konAt<0; t++) if (c.keyOn[t]) konAt=t;
          // the case only means something when the reset changed the speed under the row
          bool okr=cap && r3>=0 && rollAt>=0 && rollAt==konAt && mm[r3].rowSpeed!=mm[r3].speed;
          printf("  loop reset: row 3 starts at %d (row speed %d, tick speed %d), playback KON at %d, roll start %d: %s\n",r3,r3>=0?mm[r3].rowSpeed:-1,r3>=0?mm[r3].speed:-1,konAt,rollAt,okr?"OK":"FAIL");
          if (!okr) fails++;
          for (int cc=0; cc<e.getTotalChannelCount(); cc++) {
            if (cc==chan) continue;
            DivPattern* q=e.curPat[cc].getPattern(e.curOrders->ord[cc][0],true);
            memcpy(&q->newData[0][0],others[cc].data(),others[cc].size()*sizeof(short));
          }
          e.curSubSong->ordersLen=oLen;
          e.song.compatFlags.loopModality=lm;
          e.song.compatFlags.delayBehavior=2;
        }
        // a loop back resets the channels: a cut still pending from before it is dropped. One
        // order, lax, EC past row 0's end and 0D02 on row 0, a note on row 2 after the reset.
        {
          const int oLen=e.curSubSong->ordersLen;
          const unsigned char lm=e.song.compatFlags.loopModality;
          e.curSubSong->ordersLen=1;
          e.song.compatFlags.loopModality=0;
          e.song.compatFlags.delayBehavior=2;
          clearRows();
          put(0,-1,0xec,L0+2,0x0d,2);
          put(2,64,-1,-1,-1,-1);
          std::vector<DAWTick> mm;
          int r2=startOf(mm,2);
          std::vector<DAWNote> nn;
          std::vector<DAWMark> mk;
          DivDAW::rollNotes(&e,mm,chan,nn,mk);
          DAWNote b2; bool got=false;
          for (const DAWNote& x: nn) if (x.order==0 && x.row==2) { b2=x; got=true; }
          DAWCurve c;
          bool cap=DivDAW::forward(&e,chan,0,0,(int)mm.size(),c);
          const int oldCut=L0+2;
          bool koffOld=cap && oldCut<c.ticks() && c.keyOff[oldCut];
          int firstKoff=-1;
          for (int t=(r2<0?0:r2)+1; cap && t<c.ticks() && firstKoff<0; t++) if (c.keyOff[t]) firstKoff=t;
          bool resetSeen=(r2>=0 && mm[r2].reset);
          bool okc=cap && got && resetSeen && !koffOld && b2.end!=oldCut && (firstKoff<0 || b2.end<=firstKoff);
          printf("  loop reset drops a pending EC%.2X: reset at %d: %s, playback KOFF at %d: %s, row 2 note %d-%d: %s\n",oldCut,r2,resetSeen?"yes":"no",oldCut,koffOld?"yes":"no",got?b2.start:-1,got?b2.end:-1,okc?"OK":"FAIL");
          if (!okc) fails++;
          e.curSubSong->ordersLen=oLen;
          e.song.compatFlags.loopModality=lm;
        }
      }
    }
    memcpy(&p->newData[0][0],saved.data(),saved.size()*sizeof(short));
    e.curPat[chan].effectCols=savedCols;
    e.song.compatFlags.delayBehavior=savedPolicy;
  }
  printf("dawnotes: %s\n",fails?"FAIL":"PASS");
  finishLogFile();
  return fails?1:0;
}

// DAW view editing: moving a note in time and pitch writes cells that play it there, a move
// back restores the pattern byte for byte, and a refused move writes nothing.
static int dawEditArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  int fails=0;
  const int chan=0;
  // keynote's channel 0 uses every effect column it has on row 0: the move must add one
  const int colsBefore=e.curPat[chan].effectCols;
  DivPattern* p=e.curPat[chan].getPattern(e.curOrders->ord[chan][0],true);
  std::vector<short> orig(&p->newData[0][0],&p->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS);
  auto same=[&]() { return memcmp(orig.data(),&p->newData[0][0],orig.size()*sizeof(short))==0; };
  std::vector<DAWTick> m;
  DivDAW::tickMap(&e,1<<24,m);
  std::vector<DAWNote> notes;
  std::vector<DAWMark> marks;
  DivDAW::rollNotes(&e,m,chan,notes,marks);
  // the first note of order 0 whose next note is at least 8 ticks later and not on the next row
  int pick=-1;
  for (int i=0; i+1<(int)notes.size(); i++) {
    if (notes[i].order!=0) continue;
    if (notes[i+1].start-notes[i].start>=8) { pick=i; break; }
  }
  if (pick<0) { printf("dawedit: no note to move\n"); return 1; }
  DAWNote n=notes[pick];
  const int to=n.start+5;
  const short newNote=n.note+2;
  printf("dawedit: chan %d note %d at %.2X:%.2X tick %d -> tick %d, note %d\n",chan,n.note,n.order,n.row,n.start,to,newNote);
  bool moved=DivDAW::moveNote(&e,m,chan,n,to,newNote);
  std::vector<DAWTick> m2;
  DivDAW::tickMap(&e,1<<24,m2);
  DivDAW::rollNotes(&e,m2,chan,notes,marks);
  bool found=false;
  for (const DAWNote& x: notes) if (x.start==to && x.note==newNote) found=true;
  printf("  move: %s, roll shows the note at tick %d: %s\n",moved?"done":"refused",to,found?"OK":"FAIL");
  printf("  effect columns %d -> %d (row %d had %s free)\n",colsBefore,e.curPat[chan].effectCols,n.row,e.curPat[chan].effectCols>colsBefore?"none":"one");
  if (!moved || !found) fails++;
  // playback: the moved note's pitch first appears at `to` (pitch register, same instrument)
  DAWCurve before, after;
  int tStart=n.start;
  // span from the source row start through the moved start
  int rs=tStart; while (rs>0 && !m[rs].rowStart) rs--;
  int span=to-rs+2;
  DivDAW::forward(&e,chan,m[rs].order,m[rs].row,span,after);
  int target=after.pitch[span-1], first=-1;
  for (int t=0; t<span; t++) if (after.pitch[t]==target) { first=t; break; }
  bool playOK=(first==to-rs);
  printf("  playback: the new pitch %.4X first appears %d ticks into the row (want %d): %s\n",target,first,to-rs,playOK?"OK":"FAIL");
  if (!playOK) fails++;
  // move back
  DAWNote back;
  bool gotBack=false;
  for (const DAWNote& x: notes) if (x.start==to && x.note==newNote) { back=x; gotBack=true; }
  bool undone=gotBack && DivDAW::moveNote(&e,m2,chan,back,n.start,n.note);
  printf("  move back restores the pattern byte for byte: %s\n",(undone && same())?"OK":"FAIL");
  // the rest builds on the restored pattern and on the same note pair
  if (!undone || !same()) { printf("dawedit: FAIL\n"); return 1; }
  // refused: onto the next note's own start (an occupied cell)
  DivDAW::tickMap(&e,1<<24,m);
  DivDAW::rollNotes(&e,m,chan,notes,marks);
  if (pick+1>=(int)notes.size() || notes[pick].start!=n.start || notes[pick].note!=n.note) { printf("  the note pair is not back in the roll: FAIL\ndawedit: FAIL\n"); return 1; }
  bool refused=!DivDAW::moveNote(&e,m,chan,notes[pick],notes[pick+1].start,n.note);
  printf("  move onto an occupied cell is refused and writes nothing: %s\n",(refused && same())?"OK":"FAIL");
  if (!refused || !same()) fails++;
  // across rows: empty the next row's cell, move the note into it 3 ticks late, then back
  {
    DAWNote a=notes[pick], nx=notes[pick+1];
    DivPattern* q=e.curPat[chan].getPattern(e.curOrders->ord[chan][nx.order],true);
    q->newData[nx.row][DIV_PAT_NOTE]=-1;
    q->newData[nx.row][DIV_PAT_INS]=-1;
    q->newData[nx.row][DIV_PAT_VOL]=-1;
    std::vector<short> snap(&p->newData[0][0],&p->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS);
    std::vector<short> snapQ(&q->newData[0][0],&q->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS);
    DivDAW::tickMap(&e,1<<24,m);
    DivDAW::rollNotes(&e,m,chan,notes,marks);
    int nxStart=-1;
    for (int t=0; t<(int)m.size(); t++) if (m[t].rowStart && m[t].order==nx.order && m[t].row==nx.row) { nxStart=t; break; }
    for (const DAWNote& x: notes) if (x.order==a.order && x.row==a.row) a=x;
    bool mv=nxStart>=0 && DivDAW::moveNote(&e,m,chan,a,nxStart+3,a.note);
    DivDAW::tickMap(&e,1<<24,m2);
    DivDAW::rollNotes(&e,m2,chan,notes,marks);
    DAWNote got; bool f2=false;
    for (const DAWNote& x: notes) if (x.start==nxStart+3 && x.note==a.note && x.order==nx.order && x.row==nx.row) { got=x; f2=true; }
    bool srcEmpty=true;
    for (const DAWNote& x: notes) if (x.order==a.order && x.row==a.row) srcEmpty=false;
    printf("  across rows: moved into %.2X:%.2X at tick %d (row start %d + 3): %s, source cell empty: %s\n",nx.order,nx.row,nxStart+3,nxStart,f2?"OK":"FAIL",srcEmpty?"OK":"FAIL");
    if (!mv || !f2 || !srcEmpty) fails++;
    bool bk=f2 && DivDAW::moveNote(&e,m2,chan,got,a.start,a.note);
    bool eq=memcmp(snap.data(),&p->newData[0][0],snap.size()*sizeof(short))==0 && memcmp(snapQ.data(),&q->newData[0][0],snapQ.size()*sizeof(short))==0;
    printf("  across rows, move back restores the pattern byte for byte: %s\n",(bk && eq)?"OK":"FAIL");
    if (!bk || !eq) fails++;
  }
  printf("dawedit: %s\n",fails?"FAIL":"PASS");
  finishLogFile();
  return fails?1:0;
}

// DAW view note length: shortening a note inside its row (ECxx) and across rows (off + EDxx)
// shows in the roll, changes playback from that tick on and not before, and restoring the
// original end gives back the pattern byte for byte.
static int dawLenArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  DivEngine e;
  e.preInit(true);
  e.setAudio(DIV_AUDIO_DUMMY);
  if (!e.init()) return 1;
  unsigned char* b=new unsigned char[song.size()];
  memcpy(b,song.data(),song.size());
  if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
  int fails=0;
  const int chan=0;
  std::vector<DAWTick> m;
  std::vector<DAWNote> notes;
  std::vector<DAWMark> marks;
  DivDAW::tickMap(&e,1<<24,m);
  DivDAW::rollNotes(&e,m,chan,notes,marks);
  if (notes.size()<3) { printf("dawlen: too few notes\n"); return 1; }
  // empty the second note's cell so the first note runs two rows
  DAWNote a=notes[0], nx=notes[1];
  DivPattern* q=e.curPat[chan].getPattern(e.curOrders->ord[chan][nx.order],true);
  q->newData[nx.row][DIV_PAT_NOTE]=-1;
  q->newData[nx.row][DIV_PAT_INS]=-1;
  q->newData[nx.row][DIV_PAT_VOL]=-1;
  DivDAW::tickMap(&e,1<<24,m);
  DivDAW::rollNotes(&e,m,chan,notes,marks);
  a=notes[0];
  DivPattern* p=e.curPat[chan].getPattern(e.curOrders->ord[chan][a.order],true);
  std::vector<short> snapP(&p->newData[0][0],&p->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS);
  std::vector<short> snapQ(&q->newData[0][0],&q->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS);
  auto same=[&]() {
    return memcmp(snapP.data(),&p->newData[0][0],snapP.size()*sizeof(short))==0 && memcmp(snapQ.data(),&q->newData[0][0],snapQ.size()*sizeof(short))==0;
  };
  int rs=a.start; while (rs>0 && !m[rs].rowStart) rs--;
  DAWCurve ref;
  int span=a.end-rs;
  DivDAW::forward(&e,chan,m[rs].order,m[rs].row,span,ref);
  printf("dawlen: chan %d note %d at %.2X:%.2X, ticks %d-%d\n",chan,a.note,a.order,a.row,a.start,a.end);
  const int ends[]={a.start+7,a.start+17};
  for (int end: ends) {
    bool ok=DivDAW::setNoteEnd(&e,m,chan,a,end);
    std::vector<DAWTick> m2;
    DivDAW::tickMap(&e,1<<24,m2);
    DivDAW::rollNotes(&e,m2,chan,notes,marks);
    DAWNote got; bool f=false;
    for (const DAWNote& x: notes) if (x.order==a.order && x.row==a.row) { got=x; f=true; }
    bool rollOK=f && got.end==end;
    // playback: the voice registers and its KON/KOFF bits match the uncut note before `end` and differ from it on
    DAWCurve c;
    DivDAW::forward(&e,chan,m[rs].order,m[rs].row,span,c);
    int firstDiff=-1;
    for (int t=0; t<span; t++) if (c.volL[t]!=ref.volL[t] || c.volR[t]!=ref.volR[t] || c.pitch[t]!=ref.pitch[t] || c.keyOn[t]!=ref.keyOn[t] || c.keyOff[t]!=ref.keyOff[t]) { firstDiff=t; break; }
    int want=end-rs;
    bool playOK=(firstDiff==want);
    bool back=f && DivDAW::setNoteEnd(&e,m2,chan,got,a.end);
    bool restored=back && same();
    printf("  end at tick %d: %s, roll end %d: %s; playback first differs %d ticks into the row (want %d): %s; restore byte for byte: %s\n",end,ok?"written":"refused",f?got.end:-1,rollOK?"OK":"FAIL",firstDiff,want,playOK?"OK":"FAIL",restored?"OK":"FAIL");
    if (!ok || !rollOK || !playOK || !restored) fails++;
  }
  // refused: past the next note
  DivDAW::tickMap(&e,1<<24,m);
  DivDAW::rollNotes(&e,m,chan,notes,marks);
  bool ref1=!DivDAW::setNoteEnd(&e,m,chan,notes[0],notes[1].start+1);
  printf("  end past the next note is refused and writes nothing: %s\n",(ref1 && same())?"OK":"FAIL");
  if (!ref1 || !same()) fails++;
  printf("dawlen: %s\n",fails?"FAIL":"PASS");
  finishLogFile();
  return fails?1:0;
}

static int dawArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  int fails=0;
  std::vector<int> pitch0;
  for (int pass=0; pass<2; pass++) {
    DivEngine e;
    e.preInit(true);
    e.setAudio(DIV_AUDIO_DUMMY);
    if (!e.init()) return 1;
    unsigned char* b=new unsigned char[song.size()];
    memcpy(b,song.data(),song.size());
    if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
    if (pass==1) e.song.compatFlags.linearPitch=e.song.compatFlags.linearPitch?0:1;
    // first channel with a note in order 0, and that note's row
    int chan=-1, row=-1;
    for (int c=0; c<24 && chan<0; c++) {
      DivPattern* p=e.curPat[c].getPattern(e.curOrders->ord[c][0],false);
      for (int r=0; r+8<e.curSubSong->patLen; r++) {
        short n=p->newData[r][DIV_PAT_NOTE];
        if (n>=0 && n<180) { chan=c; row=r; break; }
      }
    }
    if (chan<0) { printf("no note in order 0\n"); return 1; }
    const int rows=8;
    const int ticks=rows*MAX(1,(int)e.curSubSong->speeds.val[0]);
    if (e.curPat[chan].effectCols<1) e.curPat[chan].effectCols=1;
    DivPattern* p=e.curPat[chan].getPattern(e.curOrders->ord[chan][0],true);
    DivDAW::clearEffects(&e,chan,0,row,rows);
    std::vector<DAWCmd> orig={{0,row+1,0,0x01,0x08},{0,row+3,0,0x04,0x46},{0,row+5,0,0x0a,0x0f}};
    DivDAW::apply(&e,chan,orig);
    DAWCurve ref, again, bare, rt;
    bool okRef=DivDAW::forward(&e,chan,0,row,ticks,ref);
    bool okAgain=DivDAW::forward(&e,chan,0,row,ticks,again);
    DivDAW::clearEffects(&e,chan,0,row,rows);
    bool okBare=DivDAW::forward(&e,chan,0,row,ticks,bare);
    // the contract is reachable: writing the original commands back restores the curve
    DAWCurve back;
    DivDAW::apply(&e,chan,orig);
    bool okBack=DivDAW::forward(&e,chan,0,row,ticks,back);
    DivDAW::clearEffects(&e,chan,0,row,rows);
    std::vector<DAWCmd> q=DivDAW::quantise(&e,chan,0,row,ref);
    DivDAW::apply(&e,chan,q);
    bool okRt=DivDAW::forward(&e,chan,0,row,ticks,rt);
    (void)p;
    auto diff=[&](const DAWCurve& a, const DAWCurve& c) {
      int d=0;
      for (int t=0; t<a.ticks(); t++) if (a.pitch[t]!=c.pitch[t] || a.volL[t]!=c.volL[t] || a.volR[t]!=c.volR[t]) d++;
      return d;
    };
    int written=0;
    for (int t=0; t<ref.ticks(); t++) if (ref.pitch[t]>=0) written++;
    printf("pass %d (linearPitch=%d): chan %d row %d, %d ticks, pitch written on %d\n",pass,e.song.compatFlags.linearPitch,chan,row,ticks,written);
    bool fwdOK=okRef && okAgain && okBare && okBack && okRt;
    printf("  forward completed all five spans: %s\n",fwdOK?"OK":"FAIL");
    printf("  original commands written back restore the curve: %s\n",diff(ref,back)==0?"OK":"FAIL");
    printf("  forward is deterministic (same commands, same curve): %s\n",diff(ref,again)==0?"OK":"FAIL");
    printf("  the commands move the curve (bare span differs on %d ticks): %s\n",diff(ref,bare),diff(ref,bare)>0?"OK":"FAIL");
    printf("  round trip: quantise wrote %d commands, curve differs on %d of %d ticks: %s\n",(int)q.size(),diff(ref,rt),ticks,diff(ref,rt)==0?"OK":"FAIL");
    if (pass==0) pitch0=ref.pitch;
    else {
      int d=0;
      for (int t=0; t<ref.ticks() && t<(int)pitch0.size(); t++) if (pitch0[t]!=ref.pitch[t]) d++;
      printf("  the flipped flag changes the pitch curve on %d ticks: %s\n",d,d>0?"OK":"FAIL");
      if (d==0) fails++;
    }
    if (!fwdOK || diff(ref,again)!=0 || diff(ref,bare)==0 || diff(ref,back)!=0 || written==0 || diff(ref,rt)!=0) fails++;
  }
  printf("daw: %s\n",fails?"FAIL":"PASS");
  // init() starts the log-file thread; stop it, or exit() can block on its condition variable
  finishLogFile();
  return fails?1:0;
}

// pitch slides, legato and portamento in a song: 01xx/02xx move the pitch register up/down, 00xy
// steps it, F1xx nudges it, and 03xx glides to the next note without keying on again
static int slidesArm(const char* songPath) {
  std::vector<unsigned char> song;
  if (!fileBytes(songPath,song)) { printf("cannot open %s\n",songPath); return 1; }
  int fails=0;
  auto check=[&](const char* what, bool ok) {
    printf("  %s: %s\n",what,ok?"OK":"FAIL");
    if (!ok) fails++;
  };
  for (int linear=0; linear<2; linear++) {
    DivEngine e;
    e.preInit(true);
    e.setAudio(DIV_AUDIO_DUMMY);
    if (!e.init()) return 1;
    unsigned char* b=new unsigned char[song.size()];
    memcpy(b,song.data(),song.size());
    if (!e.load(b,song.size(),songPath)) { printf("load failed\n"); return 1; }
    e.song.compatFlags.linearPitch=linear;
    int chan=-1, row=-1;
    for (int c=0; c<24 && chan<0; c++) {
      DivPattern* p=e.curPat[c].getPattern(e.curOrders->ord[c][0],false);
      for (int r=0; r+8<e.curSubSong->patLen; r++) {
        short n=p->newData[r][DIV_PAT_NOTE];
        if (n>=0 && n<160) { chan=c; row=r; break; }
      }
    }
    if (chan<0) { printf("no note in order 0\n"); return 1; }
    const int rows=8;
    const int ticks=rows*MAX(1,(int)e.curSubSong->speeds.val[0]);
    if (e.curPat[chan].effectCols<1) e.curPat[chan].effectCols=1;
    DivPattern* p=e.curPat[chan].getPattern(e.curOrders->ord[chan][0],true);
    // one held note over the whole span, on one instrument (a new one keys on during a portamento)
    for (int r=row+1; r<row+rows; r++) p->newData[r][DIV_PAT_NOTE]=p->newData[r][DIV_PAT_INS]=p->newData[r][DIV_PAT_VOL]=-1;
    const short note=p->newData[row][DIV_PAT_NOTE];
    bool played=true;
    auto run=[&](std::vector<DAWCmd> cmds, short second) {
      DAWCurve c;
      DivDAW::clearEffects(&e,chan,0,row,rows);
      p->newData[row+2][DIV_PAT_NOTE]=second;
      DivDAW::apply(&e,chan,cmds);
      if (!DivDAW::forward(&e,chan,0,row,ticks,c)) played=false;
      return c;
    };
    auto keyOns=[](const DAWCurve& c) { int n=0; for (char k: c.keyOn) n+=k?1:0; return n; };
    DAWCurve held=run({},-1);
    DAWCurve up=run({{0,row+1,0,0x01,0x20}},-1);
    DAWCurve down=run({{0,row+1,0,0x02,0x20}},-1);
    DAWCurve fine=run({{0,row+1,0,0xf1,0x20}},-1);
    DAWCurve arp=run({{0,row+1,0,0x00,0x47}},-1);
    DAWCurve plain=run({},note+2);
    DAWCurve glide=run({{0,row+2,0,0x03,0x08}},note+2);
    printf("linearPitch=%d: chan %d row %d, %d ticks\n",linear,chan,row,ticks);
    check("forward completed every span",played);
    if (!played) continue;
    const int last=ticks-1;
    const int base=held.pitch[last];
    printf("  last tick: held %04X, 0120 %04X, 0220 %04X, F120 %04X; second note plain %04X, 0308 %04X\n",base,up.pitch[last],down.pitch[last],fine.pitch[last],plain.pitch[last],glide.pitch[last]);
    check("0120 raises the pitch",up.pitch[last]>base);
    check("0220 lowers the pitch",down.pitch[last]<base);
    check("F120 raises the pitch",fine.pitch[last]>base);
    std::set<int> steps;
    for (int t=0; t<ticks; t++) if (arp.pitch[t]>0) steps.insert(arp.pitch[t]);
    check("0047 plays three pitches",steps.size()==3);
    int between=0, over=0;
    for (int t=0; t<ticks; t++) {
      if (glide.pitch[t]>base && glide.pitch[t]<plain.pitch[last]) between++;
      if (glide.pitch[t]>plain.pitch[last]) over++;
    }
    printf("  0308: %d ticks between the notes, %d past the second; key-ons %d (without it %d)\n",between,over,keyOns(glide),keyOns(plain));
    check("0308 glides up to the second note and stops there",between>0 && over==0 && glide.pitch[last]==plain.pitch[last]);
    check("0308 does not key on again",keyOns(glide)==keyOns(plain)-1);

    // the same on an instrument whose sample map plays every note two octaves down
    DivInstrument* ins=e.getIns(p->newData[row][DIV_PAT_INS]);
    ins->amiga.useNoteMap=true;
    for (int n=0; n<180; n++) {
      ins->amiga.noteMap[n].map=ins->amiga.initSample;
      ins->amiga.noteMap[n].freq=MAX(0,n-24);
    }
    DAWCurve mapped=run({},-1);
    DAWCurve mdown=run({{0,row+1,0,0x02,0x20}},-1);
    DAWCurve mlow=run({{0,row+2,0,0xea,0x01}},10);
    // a two-step arpeggio macro after a legato must play what it plays on the same note keyed on
    ins->std.arpMacro.len=2;
    ins->std.arpMacro.loop=0;
    ins->std.arpMacro.val[0]=0;
    ins->std.arpMacro.val[1]=12;
    DAWCurve mkeyed=run({},note+2);
    DAWCurve mleg=run({{0,row+2,0,0xea,0x01}},note+2);
    check("forward completed every mapped span",played);
    if (!played) continue;
    const int mbase=mapped.pitch[last];
    printf("  mapped 24 down, last tick: held %04X, 0220 %04X, legato to note 10 %04X\n",mbase,mdown.pitch[last],mlow.pitch[last]);
    check("the map lowers the pitch",mbase<base);
    check("0220 lowers a mapped note",mdown.pitch[last]<mbase);
    check("legato to a note the map takes below 0 lowers the pitch",mlow.pitch[last]<mbase);
    std::set<int> pk, pl;
    for (int t=last-3; t<=last; t++) { pk.insert(mkeyed.pitch[t]); pl.insert(mleg.pitch[t]); }
    printf("  arpeggio macro on note+2: keyed %04X/%04X, legato %04X/%04X\n",*pk.begin(),*pk.rbegin(),*pl.begin(),*pl.rbegin());
    check("an arpeggio macro after a legato plays the mapped notes",pk.size()==2 && pk==pl);
    check("the legato does not key on again",keyOns(mleg)==keyOns(mkeyed)-1);
  }
  printf("slides: %s\n",fails?"FAIL":"PASS");
  return fails?1:0;
}

// DivSample::alignLoop: the loop lands on the alignment, keeps every whole block it had, stays in
// tune, and a loop holding whole periods still does
static int alignLoopArm() {
  int cases=0, badAlign=0, badLength=0, badPitch=0, badSeam=0;
  const int aligns[][2]={{28,28},{2,2},{16,16},{4,16}};
  const int periods=5;
  for (const int* al: aligns) {
    for (int length=100; length<1000; length+=7) {
      for (int start: {0,1,13,14,15,27,28,333}) {
        for (int tail: {0,1,40}) {
          DivSample s;
          s.depth=DIV_SAMPLE_DEPTH_16BIT;
          s.centerRate=32000;
          s.init(start+length+tail);
          for (unsigned int i=0; i<s.samples; i++) s.data16[i]=(short)round(16000.0*sin(2.0*M_PI*periods*(double)i/length));
          s.loop=true;
          s.loopStart=start;
          s.loopEnd=start+length;
          if (s.alignLoop(al[0],al[1],DIV_RESAMPLE_LINEAR)!=DIV_ALIGN_LOOP_OK) { badAlign++; continue; }
          cases++;
          int newLength=s.loopEnd-s.loopStart;
          int want=MAX(al[1],((length+al[1]/2)/al[1])*al[1]);
          if (s.loopStart<0 || s.loopEnd>(int)s.samples || s.loopStart%al[0] || newLength%al[1]) badAlign++;
          if (newLength!=want) badLength++;
          // centerRate is a whole number of Hz
          if (fabs((double)s.centerRate-32000.0*want/length)>1.01) badPitch++;
          // one full loop apart, the wave is the same
          for (int i=0; s.loopEnd+i<(int)s.samples && i<8; i++) {
            if (abs(s.data16[s.loopStart+i]-s.data16[s.loopEnd+i])>400) { badSeam++; break; }
          }
        }
      }
    }
  }
  DivSample none;
  none.depth=DIV_SAMPLE_DEPTH_16BIT;
  none.centerRate=32000;
  none.init(20);
  bool refused=none.alignLoop(28,28,DIV_RESAMPLE_LINEAR)==DIV_ALIGN_LOOP_INVALID;
  // the rate stops at 384 kHz, short of the length asked for: the loop still comes out one block long
  DivSample tiny;
  tiny.depth=DIV_SAMPLE_DEPTH_16BIT;
  tiny.centerRate=96000;
  tiny.init(1000);
  tiny.loop=true;
  tiny.loopStart=0;
  tiny.loopEnd=1;
  bool tinyOK=tiny.alignLoop(16,16,DIV_RESAMPLE_LINEAR)==DIV_ALIGN_LOOP_OK && tiny.loopStart==0 && tiny.loopEnd==16;
  printf("alignloop: one-sample loop at 96 kHz: %s\n",tinyOK?"OK":"FAIL");
  bool ok=tinyOK && cases>0 && !badAlign && !badLength && !badPitch && !badSeam && refused;
  printf("alignloop: %d loops; off the alignment %d, wrong length %d, out of tune %d, seam broken %d; no loop refused: %s\n",cases,badAlign,badLength,badPitch,badSeam,refused?"yes":"no");
  printf("alignloop: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

// a mono 16-bit WAV holding a sine at the given MIDI note, with an optional smpl chunk (root, loop)
static bool writeSineWav(const String& path, int rate, int frames, double midiNote, double amp, int root=-1, int ls=-1, int le=-1, double rootFraction=0.0) {
  std::vector<unsigned char> o;
  auto u32=[&](unsigned int v) { for (int i=0; i<4; i++) o.push_back((v>>(8*i))&255); };
  auto u16=[&](unsigned int v) { for (int i=0; i<2; i++) o.push_back((v>>(8*i))&255); };
  auto tag=[&](const char* t) { for (int i=0; i<4; i++) o.push_back(t[i]); };
  tag("RIFF"); u32(0); tag("WAVE");
  tag("fmt "); u32(16); u16(1); u16(1); u32(rate); u32(rate*2); u16(2); u16(16);
  if (root>=0) {
    bool loop=ls>=0;
    tag("smpl"); u32(36+(loop?24:0));
    u32(0); u32(0); u32(1000000000/rate); u32(root); u32((unsigned int)(rootFraction*4294967296.0)); u32(0); u32(0); u32(loop?1:0); u32(0);
    if (loop) { u32(0); u32(0); u32(ls); u32(le); u32(0); u32(0); }
  }
  tag("data"); u32(frames*2);
  double hz=440.0*pow(2.0,(midiNote-69.0)/12.0);
  for (int i=0; i<frames; i++) u16((unsigned short)(short)round(amp*sin(2.0*M_PI*hz*i/rate)));
  unsigned int riff=o.size()-8;
  for (int i=0; i<4; i++) o[4+i]=(riff>>(8*i))&255;
  FILE* f=fopen(path.c_str(),"wb");
  if (f==NULL) return false;
  bool ok=fwrite(o.data(),1,o.size(),f)==o.size();
  fclose(f);
  return ok;
}

// SFZ import: every key plays the right sample at the right pitch, with the loop the file asks for
static int sfzArm(const char* dirPath) {
  int fails=0;
  auto check=[&](const char* what, bool ok) {
    printf("  %s: %s\n",what,ok?"OK":"FAIL");
    if (!ok) fails++;
  };
  String dir=dirPath;
  makeDir(dir.c_str());
  makeDir((dir+"/Samples").c_str());
  auto text=[&](const char* name, const String& body) {
    FILE* f=fopen((dir+"/"+name).c_str(),"wb");
    if (f==NULL) return false;
    bool ok=fwrite(body.data(),1,body.size(),f)==body.size();
    fclose(f);
    return ok;
  };
  bool wrote=
    writeSineWav(dir+"/Samples/Low Note C2.wav",44100,20000,36,12000) &&
    writeSineWav(dir+"/Samples/mid.wav",32000,20000,60.5,12000,60,1000,3016) &&
    writeSineWav(dir+"/Samples/soft.wav",32000,4000,60,3000) &&
    writeSineWav(dir+"/Samples/high.wav",44100,20000,84,12000,84) &&
    writeSineWav(dir+"/Samples/drum.wav",44100,5000,70,12000) &&
    writeSineWav(dir+"/Samples/frac.wav",44100,5000,60.3,12000,60,-1,-1,0.3) &&
    text("keys.inc","#define $TOPKEY 95\r\n") &&
    text("test.sfz",
      "// comment with sample=no.wav\r\n"
      "#include \"keys.inc\"\r\n"
      "<control> default_path=samples\\\r\n"
      "<global> volume=-3 /* over\r\n two lines */\r\n"
      "<group> lovel=0 hivel=127\r\n"
      "<region> sample=Low Note C2.wav lokey=c2 hikey=47 pitch_keycenter=36 loop_mode=loop_continuous loop_start=5000 loop_end=9999\r\n"
      "<region> sample=mid.wav lokey=48 hikey=71 pitch_keycenter=60 tune=-50 volume=-9\r\n"
      "<region> sample=soft.wav lokey=48 hikey=71 hivel=63\r\n"
      "<region> sample=HIGH.WAV lokey=72 hikey=$TOPKEY pitch_keycenter=sample loop_mode=one_shot\r\n"
      "<region> sample=high.wav lokey=96 hikey=100 pitch_keycenter=84 transpose=-12 loop_mode=one_shot\r\n"
      "<group>\r\n"
      "<region> sample=drum.wav key=24 pitch_keycenter=70 pitch_keytrack=0 lokey=20 hikey=26\r\n"
      "<region> sample=gone.wav key=10\r\n"
      "<region> sample=soft.wav key=60 trigger=release\r\n"
      "<region> sample=*sine key=12\r\n");
  if (!wrote) { printf("sfz: cannot write to %s\n",dirPath); return 1; }

  struct Want { int key; double pitch; const char* sample; };
  // pitch is the MIDI note that must sound
  const Want want[]={{36,36,"Low Note C2"},{47,47,"Low Note C2"},{48,48,"mid"},{60,60,"mid"},{71,71,"mid"},
    {72,72,"high"},{95,95,"high"},{96,84,"high"},{100,88,"high"},{20,70,"drum"},{26,70,"drum"}};
  for (int spu=0; spu<2; spu++) {
    DivEngine e;
    e.preInit(true);
    e.setAudio(DIV_AUDIO_DUMMY);
    if (!e.init()) return 1;
    if (!e.changeSystem(0,spu?DIV_SYSTEM_PS1:DIV_SYSTEM_SNES,false)) { printf("changeSystem failed: %s\n",e.getLastError().c_str()); return 1; }
    int before=e.song.sampleLen;
    std::vector<DivInstrument*> got=e.instrumentFromFile((dir+"/test.sfz").c_str());
    printf("%s: %d instrument(s), %d sample(s) added\n",spu?"PS1":"SNES",(int)got.size(),e.song.sampleLen-before);
    check("one instrument",got.size()==1);
    if (got.size()!=1) { printf("  %s\n",e.getLastError().c_str()); continue; }
    DivInstrument* ins=got[0];
    check("the instrument type fits the chip",ins->type==(spu?DIV_INS_PS1:DIV_INS_AMIGA));
    // low, mid, high (shared by two regions), drum
    check("four samples, the shared one once",e.song.sampleLen-before==4);
    int bad=0;
    for (const Want& w: want) {
      int note=w.key+48;
      int which=ins->amiga.getSample(note);
      if (which<0 || which>=e.song.sampleLen || e.song.sample[which]->name!=w.sample) { printf("  key %d: wrong sample %d\n",w.key,which); bad++; continue; }
      DivSample* s=e.song.sample[which];
      // measure the sine in the sample: rising zero crossings over the first 3000 samples
      int first=-1, last=-1, count=0;
      for (int i=1; i<3000; i++) if (s->data16[i-1]<0 && s->data16[i]>=0) { if (first<0) first=i; last=i; count++; }
      if (count<2) { printf("  key %d: silent\n",w.key); bad++; continue; }
      double cycles=(double)(count-1)/(last-first);
      double hz=cycles*s->centerRate*pow(2.0,(ins->amiga.getFreq(note)-108)/12.0);
      double midi=69.0+12.0*log2(hz/440.0);
      if (fabs(midi-w.pitch)>0.06) { printf("  key %d: plays note %.2f, want %.2f\n",w.key,midi,w.pitch); bad++; }
    }
    check("every key plays its sample at its pitch",bad==0);
    check("keys outside every region play nothing",ins->amiga.getSample(101+48)<0 && ins->amiga.getSample(19+48)<0 && ins->amiga.getSample(27+48)<0);
    DivSample* low=e.song.sample[ins->amiga.getSample(36+48)];
    DivSample* mid=e.song.sample[ins->amiga.getSample(60+48)];
    DivSample* high=e.song.sample[ins->amiga.getSample(84+48)];
    printf("  loops: low %d-%d, mid %d-%d\n",low->loopStart,low->loopEnd,mid->loopStart,mid->loopEnd);
    if (spu) {
      check("loops sit on SPU blocks",low->loop && mid->loop && low->loopStart%28==0 && low->loopEnd%28==0 && mid->loopStart%28==0 && mid->loopEnd%28==0);
    } else {
      check("loop from the SFZ, end included",low->loop && low->loopStart==5000 && low->loopEnd==10000);
      check("loop from the WAV",mid->loop && mid->loopStart==1000 && mid->loopEnd==3017);
    }
    check("one_shot does not loop",!high->loop);
    int peakLow=0, peakMid=0;
    for (int i=0; i<3000; i++) { peakLow=MAX(peakLow,abs(low->data16[i])); peakMid=MAX(peakMid,abs(mid->data16[i])); }
    // the group clears nothing of <global>: low is at -3, mid at -9
    check("volume differences are kept",abs(peakLow-12000)<20 && abs(peakMid-6014)<60);
    String w=e.getWarnings();
    check("the missing file, the release sample and the built-in wave are reported",w.find("gone.wav")!=String::npos && w.find("left out: a note")!=String::npos && w.find("waveform")!=String::npos);
    for (DivInstrument* i: got) delete i;
  }
  // files that try to hang the parser or fill the memory
  {
    DivEngine e;
    e.preInit(true);
    e.setAudio(DIV_AUDIO_DUMMY);
    if (!e.init()) return 1;
    String spaces="<region> sample=a"+String(1000000,' ')+"b\n";
    String regions, open;
    for (int i=0; i<200000; i++) regions+="<region> ";
    for (int i=0; i<1000000; i++) open+="<\n";
    String bomb="#define $a "+String(1000000,'x')+"\n<region> sample=";
    for (int i=0; i<20000; i++) bomb+="$a";
    const String hostile[]={
      "<region> sample=Samples/soft.wav tune=2000000 key=60",
      "<region> sample=Samples/soft.wav transpose=-20000 key=60",
      "<control> octave_offset=1000000000 <region> sample=Samples/soft.wav key=60",
      spaces, regions, open, bomb
    };
    time_t start=time(NULL);
    for (const String& h: hostile) {
      if (!text("hostile.sfz",h)) return 1;
      for (DivInstrument* i: e.instrumentFromFile((dir+"/hostile.sfz").c_str())) delete i;
    }
    check("hostile files end in good time",time(NULL)-start<20);

    // edge values: end=0 is one sample long, a fractional root in the file keeps an untracked
    // region at its own pitch, and an instrument read without its samples refers to none
    if (!text("edge.sfz","<region> sample=Samples/mid.wav key=40 end=0\n<region> sample=Samples/frac.wav key=50 pitch_keycenter=sample pitch_keytrack=0\n")) return 1;
    std::vector<DivInstrument*> bare=e.instrumentFromFile((dir+"/edge.sfz").c_str(),false);
    check("no sample is referred to when samples are not loaded",bare.size()==1 && bare[0]->amiga.getSample(108)==-1);
    for (DivInstrument* i: bare) delete i;
    std::vector<DivInstrument*> edge=e.instrumentFromFile((dir+"/edge.sfz").c_str());
    check("the edge file loads",edge.size()==1);
    if (edge.size()==1) {
      int one=edge[0]->amiga.getSample(40+48), frac=edge[0]->amiga.getSample(50+48);
      check("end=0 keeps one sample",one>=0 && e.song.sample[one]->samples==1);
      double ratio=(frac<0)?0.0:(e.song.sample[frac]->centerRate*pow(2.0,(edge[0]->amiga.getFreq(50+48)-108)/12.0)/44100.0);
      printf("  untracked region with root 60.30 plays at %.4f of its own rate\n",ratio);
      check("an untracked region with a fractional root plays at its own rate",fabs(ratio-1.0)<0.001);
    }
    for (DivInstrument* i: edge) delete i;
  }
  printf("sfz: %s\n",fails?"FAIL":"PASS");
  return fails?1:0;
}

// every sample format, at lengths around the block sizes: encoded from 16-bit, decoded again, and
// decoded from noise. Built with sanitizers, this finds any access outside of the sample buffers.
static int formatsArm() {
  const int lengths[]={0,1,2,3,7,8,9,15,16,17,27,28,29,63,64,65,127,128,129,255,256,257,510,511,512,513,1023,1024,1025,4095,4096,4097};
  int done=0, lost=0, bad=0;
  for (int length: lengths) {
    for (int loop=0; loop<2; loop++) {
      DivSample s;
      s.depth=DIV_SAMPLE_DEPTH_16BIT;
      s.centerRate=32000;
      if (!s.init(length)) { bad++; continue; }
      for (int i=0; i<length; i++) s.data16[i]=(short)round(12000.0*sin(2.0*M_PI*i/64.0));
      if (loop && length>1) {
        s.loop=true;
        s.loopStart=length/2;
        s.loopEnd=length;
      }
      s.render(0xffffffffU);
      for (int d=0; d<DIV_SAMPLE_DEPTH_MAX; d++) {
        if (d==2 || d==DIV_SAMPLE_DEPTH_16BIT) continue;
        for (int noise=0; noise<2; noise++) {
          DivSample t;
          t.depth=(DivSampleDepth)d;
          t.centerRate=32000;
          if (!t.init(length)) { printf("  format %d, length %d: no buffer\n",d,length); bad++; continue; }
          t.loop=s.loop;
          t.loopStart=s.loopStart;
          t.loopEnd=s.loopEnd;
          DivSampleDepth was=s.depth;
          s.depth=(DivSampleDepth)d;
          size_t n=MIN(s.getCurBufLen(),t.getCurBufLen());
          unsigned char* from=(unsigned char*)s.getCurBuf();
          unsigned char* to=(unsigned char*)t.getCurBuf();
          for (size_t i=0; i<n; i++) to[i]=noise?(unsigned char)((i*167+(i>>3)*31+d)&255):from[i];
          s.depth=was;
          t.render(0xffffffffU);
          done++;
          // the wave has to come back where the format can hold it
          bool exact=(d==DIV_SAMPLE_DEPTH_8BIT || d==DIV_SAMPLE_DEPTH_12BIT || d==DIV_SAMPLE_DEPTH_IMA_ADPCM);
          if (!noise && exact) {
            int worst=0;
            // IMA ADPCM starts with its smallest step and needs a while to catch up, and its
            // encoder leaves out an incomplete group of eight at the end
            bool ima=(d==DIV_SAMPLE_DEPTH_IMA_ADPCM);
            for (int i=ima?64:0; i<(ima?length-8:length); i++) worst=MAX(worst,abs(t.data16[i]-s.data16[i]));
            if (worst>1000) { printf("  format %d, length %d: off by %d\n",d,length,worst); lost++; }
          }
        }
      }
    }
  }
  bool ok=done>0 && !lost && !bad;
  printf("formats: %d conversions, %d lost the wave, %d had no buffer\n",done,lost,bad);
  printf("formats: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

// damaged files: the SFZ importer and the .fur loader must refuse or survive them. The files are
// the same on every run. Build with -fsanitize=address,undefined for this to see all it can.
static int damagedArm(const char* dirPath, int count) {
  String dir=dirPath;
  makeDir(dir.c_str());
  unsigned int seed=1;
  auto rnd=[&](unsigned int n) {
    seed^=seed<<13; seed^=seed>>17; seed^=seed<<5;
    return seed%n;
  };
  // one draw to a statement: the order of evaluation inside an expression is up to the compiler
  auto anyByte=[&]() -> unsigned char {
    if (rnd(2)) return rnd(2)?0:255;
    return rnd(256);
  };
  auto put=[&](const char* name, const std::vector<unsigned char>& body) {
    FILE* f=fopen((dir+"/"+name).c_str(),"wb");
    if (f==NULL) return false;
    bool ok=fwrite(body.data(),1,body.size(),f)==body.size();
    fclose(f);
    return ok;
  };
  std::vector<unsigned char> wav;
  if (!writeSineWav(dir+"/good.wav",32000,600,60,12000,60,100,400) || !fileBytes((dir+"/good.wav").c_str(),wav)) {
    printf("damaged: cannot write to %s\n",dirPath);
    return 1;
  }
  const char* keys[]={"lokey","hikey","key","pitch_keycenter","tune","transpose","pitch_keytrack","volume","offset","end",
    "loop_mode","loop_start","loop_end","hivel","seq_position","lorand","sw_last","sw_default","trigger","sample"};
  const char* values[]={"0","-1","1","27","60","127","128","-128","2147483647","-2147483648","99999999999999999999","1e300","-1e300",
    "nan","inf","0.5","c4","c#-1","b10","g","sample","loop_continuous","loop_sustain","one_shot","599","600","601","","$x","bad.wav","good.wav"};
  const int numKeys=sizeof(keys)/sizeof(*keys);
  const int numValues=sizeof(values)/sizeof(*values);
  int sfzIn=0, furIn=0;
  bool goodSfz=true, goodFur=true;
  double slowest=0.0;
  auto timed=[&](auto&& what) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC,&t0);
    what();
    clock_gettime(CLOCK_MONOTONIC,&t1);
    slowest=MAX(slowest,(t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9);
  };
  DivEngine* e=NULL;
  for (int i=0; i<count; i++) {
    if (i%50==0) {
      if (e!=NULL) e->quit();
      delete e;
      e=new DivEngine;
      e->preInit(true);
      e->setAudio(DIV_AUDIO_DUMMY);
      if (!e->init()) return 1;
      if (!e->changeSystem(0,(i%100)?DIV_SYSTEM_PS1:DIV_SYSTEM_SNES,false)) return 1;
    }
    std::vector<unsigned char> bad=wav;
    // the header more often than the wave
    for (unsigned int n=rnd(4); n>0; n--) {
      unsigned int at=rnd(2)?rnd(120):rnd(bad.size());
      bad[at]=anyByte();
    }
    if (rnd(8)==0) bad.resize(rnd(bad.size()));
    if (!put("bad.wav",bad)) return 1;
    String s;
    if (rnd(4)==0) {
      s+=String("<control> note_offset=")+values[rnd(numValues)];
      s+=String(" octave_offset=")+values[rnd(numValues)];
      s+=String("\n#define $x ")+values[rnd(numValues)]+"\n";
    }
    for (unsigned int r=1+rnd(3); r>0; r--) {
      s+=rnd(6)?"<region> ":"<group> ";
      s+=rnd(3)?"sample=good.wav":"sample=bad.wav";
      for (unsigned int n=rnd(7); n>0; n--) {
        s+=String(" ")+keys[rnd(numKeys)];
        s+=String("=")+values[rnd(numValues)];
      }
      s+="\n";
    }
    if (rnd(3)==0) for (unsigned int n=1+rnd(4); n>0; n--) {
      unsigned int at=rnd(s.size());
      s[at]="<>=/*\"$# \n\t\\\0\377ak9"[rnd(17)];
    }
    if (i==0) s="<region> sample=good.wav";
    if (!put("damaged.sfz",std::vector<unsigned char>(s.begin(),s.end()))) return 1;
    timed([&]() {
      std::vector<DivInstrument*> got=e->instrumentFromFile((dir+"/damaged.sfz").c_str());
      if (!got.empty()) sfzIn++;
      else if (i==0) goodSfz=false;
      for (DivInstrument* j: got) delete j;
    });
  }
  if (e!=NULL) e->quit();
  delete e;

  // the bell song, uncompressed, with a few bytes changed or its end missing
  std::vector<unsigned char> fur;
  {
    std::vector<unsigned char> song;
    if (!fileBytes("papers/ps1-examples/pitchmod-bell.fur",song)) { printf("damaged: no example song\n"); return 1; }
    DivEngine o;
    o.preInit(true);
    o.setAudio(DIV_AUDIO_DUMMY);
    if (!o.init()) return 1;
    unsigned char* b=new unsigned char[song.size()];
    memcpy(b,song.data(),song.size());
    if (!o.load(b,song.size(),"bell.fur")) return 1;
    SafeWriter* w=o.saveFur();
    if (w==NULL) return 1;
    fur.assign(w->getFinalBuf(),w->getFinalBuf()+w->size());
    w->finish();
    delete w;
  }
  DivEngine l;
  l.preInit(true);
  l.setAudio(DIV_AUDIO_DUMMY);
  if (!l.init()) return 1;
  for (int i=0; i<count; i++) {
    std::vector<unsigned char> bad=fur;
    if (i>0) {
      for (unsigned int n=1+rnd(4); n>0; n--) {
        unsigned int at=16+(rnd(2)?rnd(bad.size()-16):rnd(MIN((unsigned int)bad.size()-16,1024u)));
        bad[at]=anyByte();
      }
      if (rnd(8)==0) bad.resize(16+rnd(bad.size()-16));
    }
    if (getenv("DAMAGED_KEEP") && !put("damaged.fur",bad)) return 1;
    unsigned char* b=new unsigned char[bad.size()];
    memcpy(b,bad.data(),bad.size());
    timed([&]() {
      if (l.load(b,bad.size(),"damaged.fur")) {
        furIn++;
        // and it plays, for about a third of a second
        std::vector<float> bufs[DIV_MAX_OUTPUTS];
        float* out[DIV_MAX_OUTPUTS];
        for (int j=0; j<DIV_MAX_OUTPUTS; j++) {
          bufs[j].resize(1024);
          out[j]=bufs[j].data();
        }
        l.play();
        for (int j=0; j<16; j++) l.nextBuf(NULL,out,0,2,1024);
        l.stop();
      }
      else if (i==0) goodFur=false;
    });
  }
  // more channels or chips than there is room for, with every count in agreement
  int tooMany=0;
  {
    // channels, chips, then the chip: its id and its channels
    size_t at=0;
    for (size_t j=16; j+8<=fur.size() && !at; j++) {
      if (fur[j]==24 && !fur[j+1] && fur[j+2]==1 && !fur[j+3] && fur[j+6]==24 && !fur[j+7]) at=j;
    }
    if (!at) { printf("damaged: no chip list in the song\n"); return 1; }
    for (int chips=1; chips<=33; chips+=32) {
      const int perChip=(chips==1)?200:1;
      std::vector<unsigned char> list;
      auto put16=[&](int v) { list.push_back(v&255); list.push_back(v>>8); };
      put16(chips*perChip);
      put16(chips);
      for (int j=0; j<chips; j++) {
        list.push_back(fur[at+4]);
        list.push_back(fur[at+5]);
        put16(perChip);
        list.insert(list.end(),fur.begin()+at+8,fur.begin()+at+20);
      }
      std::vector<unsigned char> bad(fur.begin(),fur.begin()+at);
      bad.insert(bad.end(),list.begin(),list.end());
      bad.insert(bad.end(),fur.begin()+at+20,fur.end());
      unsigned char* b=new unsigned char[bad.size()];
      memcpy(b,bad.data(),bad.size());
      bool in=l.load(b,bad.size(),"damaged.fur");
      printf("  %d chip(s) of %d channel(s): %s\n",chips,perChip,in?"loaded":l.getLastError().c_str());
      if (!in && l.getLastError().find("too many")!=String::npos) tooMany++;
    }
  }
  bool ok=goodSfz && goodFur && sfzIn>count/4 && sfzIn<count && furIn>count/4 && furIn<count && tooMany==2 && slowest<20.0;
  printf("damaged: %d of %d SFZ files and %d of %d songs loaded, the slowest took %.2f s; the good ones: %s\n",sfzIn,count,furIn,count,slowest,(goodSfz && goodFur)?"loaded":"FAIL");
  printf("damaged: %s\n",ok?"PASS":"FAIL");
  return ok?0:1;
}

int main(int argc, char** argv) {
  const char* mode=argc>1?argv[1]:"on";
  if (strcmp(mode,"spu")==0) return spuArm(argc>2?argv[2]:"/tmp",argc>3?argv[3]:NULL);
  if (strcmp(mode,"upload")==0) {
    if (argc<4) { printf("usage: ps1spu_test upload <song.fur> <bank.vab>\n"); return 1; }
    return uploadArm(argv[2],argv[3]);
  }
  if (strcmp(mode,"xmp")==0) return xmpArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur");
  if (strcmp(mode,"xmedge")==0) return xmEdgeArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur");
  if (strcmp(mode,"xmrel")==0) return xmRelArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur");
  if (strcmp(mode,"fmt")==0) return fmtArm();
  if (strcmp(mode,"envlen")==0) return envLenArm();
  if (strcmp(mode,"alignloop")==0) return alignLoopArm();
  if (strcmp(mode,"sfz")==0) return withLogClosed(sfzArm(argc>2?argv[2]:"/tmp/ps1spu-sfz"));
  if (strcmp(mode,"formats")==0) return withLogClosed(formatsArm());
  if (strcmp(mode,"damaged")==0) return withLogClosed(damagedArm(argc>2?argv[2]:"/tmp/ps1spu-damaged",argc>3?atoi(argv[3]):1500));
  if (strcmp(mode,"ps2song")==0) {
    if (argc<4) { printf("usage: ps1spu_test ps2song <in.fur> <out.fur>\n"); return 1; }
    return ps2SongArm(argv[2],argv[3]);
  }
  if (strcmp(mode,"ps2")==0) { DivEngine e; return ps2Arm(e); }
  if (strcmp(mode,"ps2ram")==0) { DivEngine e; return ps2RamArm(e); }
  if (strcmp(mode,"ramhigh")==0) return ramHighArm();
  if (strcmp(mode,"dawnotes")==0) return withLogClosed(dawNotesArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"dawedit")==0) return withLogClosed(dawEditArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"dawlen")==0) return withLogClosed(dawLenArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"dawmap")==0) return withLogClosed(dawMapArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"slides")==0) return withLogClosed(slidesArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"daw")==0) return withLogClosed(dawArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur"));
  if (strcmp(mode,"fxsong")==0) return fxSongArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur");
  if (strcmp(mode,"rvbnames")==0) return rvbNamesArm();
  if (strcmp(mode,"rvbregs")==0) return rvbRegsArm(argc>2?argv[2]:"papers/ps1-examples/keynote.fur",argc>3?argv[3]:NULL);
  if (strcmp(mode,"osc")==0) {
    DivEngine e;
    return oscArm(e);
  }
  if (strcmp(mode,"reverb")==0 || strcmp(mode,"noise")==0 || strcmp(mode,"pmod")==0 || strcmp(mode,"special")==0 || strcmp(mode,"fxtoggle")==0 || strcmp(mode,"sweep")==0 || strcmp(mode,"hints")==0) {
    DivEngine e;
    if (strcmp(mode,"hints")==0) return hintsArm(e);
    if (strcmp(mode,"sweep")==0) return sweepArm(e,argc>2?argv[2]:NULL);
    if (strcmp(mode,"reverb")==0) return reverbArm(e);
    if (strcmp(mode,"noise")==0) return noiseArm(e);
    if (strcmp(mode,"special")==0) return specialArm(e,argc>2?argv[2]:NULL);
    if (strcmp(mode,"fxtoggle")==0) return fxToggleArm(e);
    return pmodArm(e);
  }
  if (strcmp(mode,"on")!=0 && strcmp(mode,"off")!=0 && strcmp(mode,"two")!=0 && strcmp(mode,"time")!=0 && strcmp(mode,"envoff")!=0 && strcmp(mode,"clock")!=0 && strcmp(mode,"adsr")!=0 && strcmp(mode,"pan")!=0) {
    printf("no such mode: %s\n",mode);
    return 2;
  }
  bool noteOn=strcmp(mode,"off")!=0;
  bool two=strcmp(mode,"two")==0;
  bool timed=strcmp(mode,"time")==0;
  const char* wavPath=argc>2?argv[2]:"ps1test.wav";
  const int rate=44100;

  DivEngine e;
  DivSample* s=new DivSample;
  s->depth=DIV_SAMPLE_DEPTH_16BIT;
  s->centerRate=rate;
  s->init(rate); // one second
  for (unsigned int i=0; i<s->samples; i++) {
    s->data16[i]=(short)round(16000.0*sin(2.0*M_PI*1000.0*i/rate));
  }
  e.song.sample.push_back(s);
  e.song.sampleLen=1;
  DivInstrument* ins=new DivInstrument;
  ins->type=DIV_INS_AMIGA;
  ins->amiga.initSample=0;
  e.song.ins.push_back(ins);
  e.song.insLen=1;

  if (strcmp(mode,"envoff")==0) {
    // "Use envelope" off: the level must follow the volume macro alone, and a macro release
    // must leave the voice keyed on. Controls: the same instrument with the envelope on.
    const size_t tickLen=rate/60;
    bool ok=true;
    // the hold registers, run through the core's envelope: full within a few samples, stays
    // there for 5 s, then the fastest linear release cuts
    {
      DivInstrumentPS1 h; h.useEnv=false;
      std::vector<unsigned short> lv(rate*5+rate/10);
      PS1SPUBridge::envelope(h.getHwADSR1(),h.getHwADSR2(),rate*5,lv.data(),lv.size());
      size_t full=0;
      while (full<lv.size() && lv[full]<0x7fff) full++;
      unsigned short mn=0x7fff;
      for (size_t i=full; i<(size_t)rate*5; i++) mn=MIN(mn,lv[i]);
      size_t zero=rate*5;
      while (zero<lv.size() && lv[zero]>0) zero++;
      printf("hold ADSR %04x %04x: 0x7fff at sample %u, min until key off %04x, 0 at %u samples after key off\n",h.getHwADSR1(),h.getHwADSR2(),(unsigned)full,mn,(unsigned)(zero-rate*5));
      bool hOK=full<16 && mn>=0x7ff0 && zero-rate*5<8;
      printf("  %s\n",hOK?"OK":"FAIL");
      ok=ok&&hOK;
      DivInstrumentPS1 d;
      PS1SPUBridge::envelope(d.getHwADSR1(),d.getHwADSR2(),(size_t)-1,lv.data(),rate);
      printf("  default ADSR %04x %04x for comparison: level at 100 ms %04x\n",d.getHwADSR1(),d.getHwADSR2(),lv[rate/10]);
    }
    ins->type=DIV_INS_PS1;
    // a sustain that falls fast: the macro test only passes if the instrument ignores it
    ins->ps1.ar=0; ins->ps1.dr=0; ins->ps1.sl=15; ins->ps1.sr=60; ins->ps1.srDec=true; ins->ps1.srExp=true;
    const int mv[8]={127,112,96,80,64,48,32,16};
    ins->std.volMacro.len=8;
    for (int i=0; i<8; i++) ins->std.volMacro.val[i]=mv[i];
    for (int useEnv=0; useEnv<2; useEnv++) {
      ins->ps1.useEnv=useEnv;
      std::vector<short> L, R;
      {
        DivPlatformPS1 p;
        renderNote(e,p,-1,-1,tickLen*8,(size_t)-1,L,R);
      }
      double r0=rmsOf(L,tickLen/8,tickLen*3/4);
      double worst=0;
      printf("envelope %s, volume macro 127..16: tick RMS ratio vs macro ratio\n",useEnv?"ON (control)":"off");
      for (int k=0; k<8; k++) {
        double r=rmsOf(L,k*tickLen+tickLen/8,tickLen*3/4)/r0;
        double want=(double)mv[k]/mv[0];
        double err=fabs(r/want-1.0);
        worst=MAX(worst,err);
        printf("  tick %d macro %3d: %.4f want %.4f\n",k,mv[k],r,want);
      }
      printf("  worst relative error %.4f\n",worst);
      if (!useEnv) ok=ok&&worst<0.03;
      else ok=ok&&worst>0.03;
    }
    // macro release: values hold at index 3 until released, then fade to 0
    const int rv[8]={127,127,127,127,64,32,16,0};
    for (int i=0; i<8; i++) ins->std.volMacro.val[i]=rv[i];
    ins->std.volMacro.rel=3;
    ins->ps1.sr=0; ins->ps1.srDec=false; ins->ps1.srExp=false;
    for (int useEnv=0; useEnv<2; useEnv++) {
      ins->ps1.useEnv=useEnv;
      DivPlatformPS1 p;
      std::vector<short> L(tickLen*16,0), R(tickLen*16,0);
      p.init(&e,24,rate,DivConfig());
      p.renderSamples(0);
      p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,0));
      p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
      for (int k=0; k<16; k++) {
        if (k==8) p.dispatch(DivCommand(DIV_CMD_NOTE_OFF_ENV,0));
        p.tick(true);
        short* bufs[2]={&L[k*tickLen],&R[k*tickLen]};
        p.acquire(bufs,tickLen);
      }
      p.quit();
      printf("envelope %s, macro release at tick 8, tick RMS:",useEnv?"ON (control)":"off");
      double rr[16];
      for (int k=0; k<16; k++) { rr[k]=rmsOf(L,k*tickLen+tickLen/8,tickLen*3/4); printf(" %.0f",rr[k]); }
      printf("\n");
      // off: ticks 9..11 carry the macro's 64/32/16 (ratios to the held 127), tick 13 on is 0
      if (!useEnv) {
        bool rOK=fabs(rr[9]/rr[7]-64.0/127)<0.03 && fabs(rr[10]/rr[7]-32.0/127)<0.03 && fabs(rr[11]/rr[7]-16.0/127)<0.03 && rr[13]<1;
        printf("  release follows the macro: %s\n",rOK?"OK":"FAIL");
        ok=ok&&rOK;
      } else {
        bool cOK=rr[10]<1;
        printf("  control keys off (silent by tick 10): %s\n",cOK?"yes":"NO");
        ok=ok&&cOK;
      }
    }
    printf("envoff: %s\n",ok?"PASS":"FAIL");
    return ok?0:1;
  }
  if (strcmp(mode,"clock")==0) {
    // custom clock: the output rate follows it and a note stays in tune at that rate.
    // control: the default clock.
    bool ok=true;
    // system clocks: stock, +8.8% (48 kHz out), half (22.05 kHz out)
    const int clocks[3]={0,36864000,16934400};
    for (int c=0; c<3; c++) {
      DivConfig f;
      if (clocks[c]) f.set("customClock",clocks[c]);
      DivPlatformPS1 p;
      p.init(&e,24,rate,f);
      p.renderSamples(0);
      std::vector<short> L(p.rate,0), R(p.rate,0);
      p.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,0));
      p.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108));
      const size_t tickLen=p.rate/60;
      for (size_t pos=0; pos<L.size(); pos+=tickLen) {
        p.tick(true);
        size_t n=std::min(tickLen,L.size()-pos);
        short* bufs[2]={&L[pos],&R[pos]};
        p.acquire(bufs,n);
      }
      int out=p.rate;
      p.quit();
      // rising zero crossings over the last 0.9 s
      int cross=0;
      for (size_t i=L.size()/10+1; i<L.size(); i++) if (L[i-1]<0 && L[i]>=0) cross++;
      double hz=cross/0.9;
      bool want=out==(clocks[c]?clocks[c]/768:44100);
      bool tune=fabs(hz-1000.0)<3.0;
      printf("customClock %8d: output rate %d (%s), tone %.1f Hz (%s)\n",clocks[c],out,want?"OK":"FAIL",hz,tune?"in tune":"FAIL");
      ok=ok&&want&&tune;
    }
    printf("clock: %s\n",ok?"PASS":"FAIL");
    return ok?0:1;
  }
  if (strcmp(mode,"adsr")==0) {
    const size_t win=rate/20; // 50 ms
    std::vector<short> L, R;
    ins->type=DIV_INS_PS1;
    ins->ps1.rr=10;
    double rmsFast, rmsSlow;
    {
      DivPlatformPS1 p; ins->ps1.ar=0;
      renderNote(e,p,-1,-1,rate/2,(size_t)-1,L,R);
      rmsFast=rmsOf(L,0,win);
      printf("attack ar=0  (ADSR1=%04x): RMS first 50 ms=%.1f, 400-450 ms=%.1f\n",ins->ps1.getADSR1(),rmsFast,rmsOf(L,rate*4/10,win));
    }
    {
      DivPlatformPS1 p; ins->ps1.ar=60;
      renderNote(e,p,-1,-1,rate/2,(size_t)-1,L,R);
      rmsSlow=rmsOf(L,0,win);
      printf("attack ar=60 (ADSR1=%04x): RMS first 50 ms=%.1f, 400-450 ms=%.1f  slow/fast=%.4f\n",ins->ps1.getADSR1(),rmsSlow,rmsOf(L,rate*4/10,win),rmsSlow/rmsFast);
    }
    {
      DivPlatformPS1 p; ins->ps1.ar=0;
      size_t offPos=renderNote(e,p,-1,-1,rate/2,rate/5,L,R);
      // linear release, shift rr<=11: level drops by 8<<(11-rr) per sample from 0x7fff
      double expMs=1000.0*(32767.0/(8<<(11-ins->ps1.rr)))/rate;
      printf("release rr=%d linear (ADSR2=%04x): note off at sample %u; expected ~%.1f ms to 0\n",ins->ps1.rr,ins->ps1.getADSR2(),(unsigned)offPos,expMs);
      printf("  RMS 10 ms before off=%.1f\n",rmsOf(L,offPos-rate/100,rate/100));
      size_t silentAt=0;
      for (size_t i=offPos; i<L.size(); i++) {
        bool allZero=true;
        for (size_t j=i; j<L.size(); j++) if (L[j]!=0) { allZero=false; break; }
        if (allZero) { silentAt=i; break; }
      }
      for (int k=0; k<8; k++) printf("  +%2d..%2d ms RMS=%.1f\n",k*10,k*10+10,rmsOf(L,offPos+k*rate/100,rate/100));
      printf("  output exactly 0 from %.1f ms after note off to end\n",1000.0*(silentAt-offPos)/rate);
    }
    return 0;
  }
  if (strcmp(mode,"pan")==0) {
    std::vector<short> L, R;
    {
      DivPlatformPS1 p;
      renderNote(e,p,255,0,rate/4,(size_t)-1,L,R);
      printf("pan full left  (L=255 R=0): RMS(L)=%.1f RMS(R)=%.1f\n",rmsOf(L,0,L.size()),rmsOf(R,0,R.size()));
    }
    {
      DivPlatformPS1 p;
      renderNote(e,p,0,255,rate/4,(size_t)-1,L,R);
      printf("pan full right (L=0 R=255): RMS(L)=%.1f RMS(R)=%.1f\n",rmsOf(L,0,L.size()),rmsOf(R,0,R.size()));
    }
    {
      DivPlatformPS1 p;
      renderNote(e,p,-1,-1,rate/4,(size_t)-1,L,R);
      printf("pan default (center): RMS(L)=%.1f RMS(R)=%.1f\n",rmsOf(L,0,L.size()),rmsOf(R,0,R.size()));
    }
    return 0;
  }

  DivPlatformPS1 ps1, ps1b;
  DivConfig flags;
  ps1.init(&e,24,rate,flags);
  ps1.renderSamples(0);
  if (two) {
    ps1b.init(&e,24,rate,flags);
    ps1b.renderSamples(0);
    ps1b.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,0));
  }
  printf("arm=%s sampleMemUsage=%u loaded=%d\n",mode,(unsigned)ps1.getSampleMemUsage(0),ps1.isSampleLoaded(0,0));

  ps1.dispatch(DivCommand(DIV_CMD_INSTRUMENT,0,0));
  if (noteOn) ps1.dispatch(DivCommand(DIV_CMD_NOTE_ON,0,108)); // C-4: the sample plays at its center rate

  const size_t total=timed?(size_t)rate*10:(size_t)rate/2;
  const size_t tickLen=rate/60;
  std::vector<short> outL(total), outR(total), bL(two?total:0), bR(two?total:0);
  size_t pos=0;
  bool first=true;
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC,&t0);
  while (pos<total) {
    ps1.tick(true);
    if (two) ps1b.tick(true);
    if (first) {
      printf("chan0 freq(pitch reg)=%d (expect 4096 for C-4 on a 44100 Hz sample)\n",ps1.getChanState(0)->freq);
      first=false;
    }
    size_t n=std::min(tickLen,total-pos);
    short* bufs[2]={&outL[pos],&outR[pos]};
    ps1.acquire(bufs,n);
    if (two) {
      short* bufsB[2]={&bL[pos],&bR[pos]};
      ps1b.acquire(bufsB,n);
    }
    pos+=n;
  }
  clock_gettime(CLOCK_MONOTONIC,&t1);
  ps1.quit();
  if (two) ps1b.quit();
  writeWav(wavPath,outL,outR,rate);

  if (timed) {
    double ms=(t1.tv_sec-t0.tv_sec)*1e3+(t1.tv_nsec-t0.tv_nsec)/1e6;
    printf("rendered %.1f s of audio in %.1f ms wall\n",(double)total/rate,ms);
  }
  report(two?"A: ":"",outL,outR,rate,wavPath);
  if (two) report("B: ",bL,bR,rate,"-");
  return 0;
}
