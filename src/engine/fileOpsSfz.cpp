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

// SFZ import: one SFZ file becomes one instrument. the key ranges fill its sample map, and the
// samples come in tuned (a note plays as itself unless regions share a sample) with their loops.

#include "engine.h"
#include "../ta-log.h"
#include "../fileutils.h"
#include <fmt/printf.h>
#include <math.h>
#include <map>
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#endif

#define SFZ_MAX_SIZE (16*1024*1024)
#define SFZ_MAX_INCLUDES 256
// limits on what #define and inheritance can blow a small file up to
#define SFZ_MAX_VALUE 65536
#define SFZ_MAX_TOTAL (64*1024*1024)

typedef std::map<String,String> SFZOpcodes;

// MIDI note 60 is C-4, which is note 108 here
#define SFZ_NOTE_OFFSET 48
// "end" of a region that has none
#define SFZ_NO_END 1000000000

static bool sfzReadFile(const String& path, String& out) {
  FILE* f=ps_fopen(path.c_str(),"rb");
  if (f==NULL) return false;
  char buf[4096];
  size_t got;
  out="";
  while ((got=fread(buf,1,4096,f))>0) {
    out.append(buf,got);
    if (out.size()>SFZ_MAX_SIZE) break;
  }
  bool ok=!ferror(f) && out.size()<=SFZ_MAX_SIZE;
  fclose(f);
  return ok;
}

static bool sfzFileExists(const String& path) {
  FILE* f=ps_fopen(path.c_str(),"rb");
  if (f==NULL) return false;
  // a directory opens too, but does not read
  char c;
  bool ok=fread(&c,1,1,f)==1;
  fclose(f);
  return ok;
}

// find rel (either slash) under dir. most SFZs are written on Windows, so on other systems a
// name that is not there as written is looked up without regard to case.
static bool sfzFindFile(const String& dir, const String& rel, String& out) {
  String fixed;
  for (char i: rel) fixed+=(i=='\\' || i=='/')?DIR_SEPARATOR:i;
#ifdef _WIN32
  bool absolute=(fixed.size()>1 && fixed[1]==':') || (!fixed.empty() && fixed[0]==DIR_SEPARATOR);
#else
  bool absolute=!fixed.empty() && fixed[0]==DIR_SEPARATOR;
#endif
  out=absolute?fixed:(dir+fixed);
  if (sfzFileExists(out)) return true;
#ifndef _WIN32
  String cur=absolute?String("/"):dir;
  size_t pos=0;
  while (pos<fixed.size()) {
    size_t next=fixed.find('/',pos);
    if (next==String::npos) next=fixed.size();
    String part=fixed.substr(pos,next-pos);
    pos=next+1;
    if (part.empty() || part==".") continue;
    if (part!="..") {
      DIR* d=opendir(cur.empty()?".":cur.c_str());
      if (d==NULL) return false;
      String match;
      struct dirent* de;
      while ((de=readdir(d))!=NULL) {
        if (part==de->d_name) {
          match=part;
          break;
        }
        if (match.empty() && strcasecmp(part.c_str(),de->d_name)==0) match=de->d_name;
      }
      closedir(d);
      if (match.empty()) return false;
      part=match;
    }
    cur+=part;
    if (pos<fixed.size()) cur+='/';
  }
  if (sfzFileExists(cur)) {
    out=cur;
    return true;
  }
#endif
  return false;
}

static bool sfzIsSpace(char c) {
  return c==' ' || c=='\t' || c=='\r' || c=='\n';
}

static bool sfzIsName(char c) {
  return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='_' || c=='$';
}

// position of c in s from pos on, or eol if this line does not have it
static size_t sfzFindInLine(const String& s, char c, size_t pos, size_t eol) {
  while (pos<eol && s[pos]!=c) pos++;
  return pos;
}

static String sfzStripComments(const String& in) {
  String out;
  size_t i=0;
  while (i<in.size()) {
    if (in[i]=='/' && i+1<in.size() && in[i+1]=='/') {
      while (i<in.size() && in[i]!='\n') i++;
    } else if (in[i]=='/' && i+1<in.size() && in[i+1]=='*') {
      size_t end=in.find("*/",i+2);
      if (end==String::npos) break;
      i=end+2;
      out+=' ';
    } else {
      out+=in[i++];
    }
  }
  return out;
}

// a note is a number or a name such as c#4 or db4. c4 is 60.
static bool sfzNote(const String& s, int& out) {
  if (s.empty()) return false;
  char c=s[0];
  if (c>='A' && c<='G') c+='a'-'A';
  if (c>='a' && c<='g') {
    static const int semis[7]={9,11,0,2,4,5,7};
    int note=semis[c-'a'];
    size_t i=1;
    if (i<s.size() && s[i]=='#') {
      note++;
      i++;
    } else if (i<s.size() && s[i]=='b') {
      note--;
      i++;
    }
    int oct=0;
    if (i>=s.size() || sscanf(s.c_str()+i,"%d",&oct)!=1) return false;
    if (oct<-2 || oct>10) return false;
    out=note+(oct+1)*12;
    return true;
  }
  double number=0.0;
  if (sscanf(s.c_str(),"%lf",&number)!=1 || !std::isfinite(number)) return false;
  // far outside of the keyboard is all the same, and leaves room to transpose
  out=(int)CLAMP(number,-1000.0,1000.0);
  return true;
}

static double sfzNumber(const SFZOpcodes& op, const char* name, double def) {
  auto i=op.find(name);
  double ret=0.0;
  if (i==op.end() || sscanf(i->second.c_str(),"%lf",&ret)!=1 || !std::isfinite(ret)) return def;
  return CLAMP(ret,-1e9,1e9);
}

static String sfzString(const SFZOpcodes& op, const char* name) {
  auto i=op.find(name);
  return (i==op.end())?String(""):i->second;
}

struct SFZParser {
  enum Level {
    LEVEL_CONTROL=0,
    LEVEL_GLOBAL,
    LEVEL_MASTER,
    LEVEL_GROUP,
    LEVEL_REGION,
    LEVEL_OTHER
  };
  String dir;
  SFZOpcodes level[LEVEL_OTHER+1];
  std::map<String,String> defines;
  std::vector<SFZOpcodes> regions;
  int cur=LEVEL_OTHER;
  int includes=0;
  size_t total=0;
  String error;

  void flush() {
    if (cur!=LEVEL_REGION) return;
    SFZOpcodes merged;
    // <control> goes in under its own names: it applies to regions, not as opcodes of theirs
    for (auto& i: level[LEVEL_CONTROL]) merged["control:"+i.first]=i.second;
    for (int l=LEVEL_GLOBAL; l<=LEVEL_REGION; l++) {
      for (auto& i: level[l]) {
        // "key" sets three opcodes, and beats the same ones of an outer header
        if (i.first=="key") {
          merged["lokey"]=i.second;
          merged["hikey"]=i.second;
          merged["pitch_keycenter"]=i.second;
        }
      }
      for (auto& i: level[l]) {
        if (i.first!="key") merged[i.first]=i.second;
      }
    }
    for (auto& i: merged) total+=i.first.size()+i.second.size()+64;
    if (total<=SFZ_MAX_TOTAL) regions.push_back(merged);
    level[LEVEL_REGION].clear();
  }

  void header(const String& name) {
    flush();
    if (name=="region") {
      cur=LEVEL_REGION;
      level[LEVEL_REGION].clear();
      return;
    }
    if (name=="control") cur=LEVEL_CONTROL;
    else if (name=="global") cur=LEVEL_GLOBAL;
    else if (name=="master") cur=LEVEL_MASTER;
    else if (name=="group") cur=LEVEL_GROUP;
    else cur=LEVEL_OTHER;
    // a header starts over, along with everything inside it. <control> only adds.
    if (cur!=LEVEL_CONTROL) {
      for (int l=cur; l<=LEVEL_REGION; l++) level[l].clear();
    }
  }

  // replace $NAME. the longest name that fits wins.
  String expand(const String& s) {
    if (defines.empty() || s.find('$')==String::npos) return s;
    String out;
    size_t i=0;
    while (i<s.size()) {
      if (s[i]=='$') {
        size_t best=0;
        const String* value=NULL;
        for (auto& d: defines) {
          if (d.first.size()>best && s.compare(i,d.first.size(),d.first)==0) {
            best=d.first.size();
            value=&d.second;
          }
        }
        if (value!=NULL) {
          out+=*value;
          i+=best;
          if (out.size()>SFZ_MAX_VALUE) return out.substr(0,SFZ_MAX_VALUE);
          continue;
        }
      }
      out+=s[i++];
    }
    return out;
  }

  void setOpcode(String name, String value) {
    for (char& i: name) if (i>='A' && i<='Z') i+='a'-'A';
    if (name=="loopmode") name="loop_mode";
    if (name=="loopstart") name="loop_start";
    if (name=="loopend") name="loop_end";
    if (name=="pitch") name="tune";
    if (name!="sample" && name!="default_path") {
      for (char& i: value) if (i>='A' && i<='Z') i+='a'-'A';
    }
    level[cur][name]=value;
  }

  bool parse(const String& path, int depth) {
    String raw;
    if (depth>16 || ++includes>SFZ_MAX_INCLUDES) {
      error="too many #include levels!";
      return false;
    }
    if (!sfzReadFile(path,raw)) {
      error=fmt::sprintf("could not read %s!",path);
      return false;
    }
    if (raw.compare(0,3,"\xef\xbb\xbf")==0) raw=raw.substr(3);
    String text=sfzStripComments(raw);
    size_t pos=0;
    size_t eol=0;
    while (pos<text.size()) {
      if (total>SFZ_MAX_TOTAL) {
        error="this SFZ file is too big!";
        return false;
      }
      if (sfzIsSpace(text[pos])) {
        pos++;
        continue;
      }
      if (pos>=eol) {
        eol=text.find('\n',pos);
        if (eol==String::npos) eol=text.size();
      }
      if (text[pos]=='<') {
        size_t end=sfzFindInLine(text,'>',pos,eol);
        if (end==eol) {
          pos=eol;
          continue;
        }
        String name=text.substr(pos+1,end-pos-1);
        for (char& i: name) if (i>='A' && i<='Z') i+='a'-'A';
        header(name);
        pos=end+1;
        continue;
      }
      if (text.compare(pos,7,"#define")==0) {
        size_t i=pos+7;
        while (i<eol && sfzIsSpace(text[i])) i++;
        size_t nameStart=i;
        while (i<eol && !sfzIsSpace(text[i])) i++;
        String name=text.substr(nameStart,i-nameStart);
        while (i<eol && sfzIsSpace(text[i])) i++;
        size_t valueStart=i;
        while (i<eol && !sfzIsSpace(text[i])) i++;
        if (name.size()>1 && name[0]=='$') defines[name]=text.substr(valueStart,i-valueStart);
        pos=i;
        continue;
      }
      if (text.compare(pos,8,"#include")==0) {
        size_t q1=sfzFindInLine(text,'"',pos,eol);
        size_t q2=(q1==eol)?eol:sfzFindInLine(text,'"',q1+1,eol);
        if (q2==eol) {
          pos=eol;
          continue;
        }
        String found;
        String name=expand(text.substr(q1+1,q2-q1-1));
        if (!sfzFindFile(dir,name,found)) {
          error=fmt::sprintf("could not find included file %s!",name);
          return false;
        }
        if (!parse(found,depth+1)) return false;
        pos=q2+1;
        continue;
      }
      // opcode=value. a value ends at the next opcode, header or line: file names have spaces.
      size_t eq=pos;
      while (eq<eol && sfzIsName(text[eq])) eq++;
      if (eq==pos || eq>=eol || text[eq]!='=') {
        // not an opcode: skip the word
        while (pos<eol && !sfzIsSpace(text[pos]) && text[pos]!='<') pos++;
        if (pos<eol && text[pos]=='<') continue;
        continue;
      }
      size_t end=eq+1;
      while (end<eol && text[end]!='<') {
        if (sfzIsSpace(text[end])) {
          size_t n=end;
          while (n<eol && sfzIsSpace(text[n])) n++;
          size_t w=n;
          while (w<eol && sfzIsName(text[w])) w++;
          if (w>n && w<eol && text[w]=='=') break;
          end=n;
          continue;
        }
        end++;
      }
      String value=text.substr(eq+1,end-eq-1);
      while (!value.empty() && sfzIsSpace(value.back())) value.pop_back();
      setOpcode(expand(text.substr(pos,eq-pos)),expand(value));
      pos=end;
    }
    if (depth==0) flush();
    return true;
  }
};

// the root note a WAV file carries (smpl chunk). false if it has none.
static bool sfzRootFromWAV(const String& path, double& root) {
  FILE* f=ps_fopen(path.c_str(),"rb");
  if (f==NULL) return false;
  unsigned char b[24];
  bool ok=false;
  if (fread(b,1,12,f)==12 && memcmp(b,"RIFF",4)==0 && memcmp(b+8,"WAVE",4)==0) {
    while (fread(b,1,8,f)==8) {
      unsigned int size=b[4]|(b[5]<<8)|(b[6]<<16)|((unsigned int)b[7]<<24);
      if (memcmp(b,"smpl",4)==0) {
        if (size>=20 && fread(b,1,20,f)==20) {
          unsigned int note=b[12]|(b[13]<<8)|(b[14]<<16)|((unsigned int)b[15]<<24);
          unsigned int fraction=b[16]|(b[17]<<8)|(b[18]<<16)|((unsigned int)b[19]<<24);
          if (note<128) {
            root=(double)note+(double)fraction/4294967296.0;
            ok=true;
          }
        }
        break;
      }
      if (size>0x7ffffffe || fseek(f,size+(size&1),SEEK_CUR)!=0) break;
    }
  }
  fclose(f);
  return ok;
}

struct SFZRegion {
  String file;
  int lo, hi, hiVel;
  bool rootFromFile;
  double root, tune, track, gain;
  int offset, end;
  String loopMode;
  int loopStart, loopEnd;
  bool used;
};

// what a region needs from its sample. two regions with the same key can share one.
struct SFZLoaded {
  String key;
  double semis;
  int index;
};

void DivEngine::loadSFZ(const char* path, std::vector<DivInstrument*>& ret, String& stripPath, bool loadAssets) {
  SFZParser p;
  String fullPath=path;
  size_t lastSep=fullPath.rfind(DIR_SEPARATOR);
#ifdef _WIN32
  size_t lastSlash=fullPath.rfind('/');
  if (lastSlash!=String::npos && (lastSep==String::npos || lastSlash>lastSep)) lastSep=lastSlash;
#endif
  p.dir=(lastSep==String::npos)?String(""):fullPath.substr(0,lastSep+1);
  if (!p.parse(fullPath,0)) {
    lastError=p.error;
    return;
  }

  std::vector<SFZRegion> regions;
  int notPlayed=0;
  int generators=0;
  for (SFZOpcodes& op: p.regions) {
    SFZRegion r;
    String sample=sfzString(op,"sample");
    if (sample.empty()) continue;
    if (sample[0]=='*') {
      generators++;
      continue;
    }
    r.file=sfzString(op,"control:default_path")+sample;
    int shift=(int)CLAMP(sfzNumber(op,"control:note_offset",0),-127.0,127.0)+12*(int)CLAMP(sfzNumber(op,"control:octave_offset",0),-10.0,10.0);
    r.lo=0;
    r.hi=127;
    // -1 means that no key plays this region
    String lo=sfzString(op,"lokey");
    String hi=sfzString(op,"hikey");
    if (!lo.empty() && !sfzNote(lo,r.lo)) r.lo=0;
    if (!hi.empty() && !sfzNote(hi,r.hi)) r.hi=127;
    if (lo=="-1" && hi=="-1") r.hi=-1;
    r.rootFromFile=(sfzString(op,"pitch_keycenter")=="sample");
    int root=60;
    if (r.rootFromFile || !sfzNote(sfzString(op,"pitch_keycenter"),root)) root=60;
    r.root=root;
    if (r.hi>=0) {
      r.lo+=shift;
      r.hi+=shift;
      r.root+=shift;
    }
    if (r.lo<0) r.lo=0;
    if (r.hi>127) r.hi=127;
    r.hiVel=(int)sfzNumber(op,"hivel",127);
    r.tune=sfzNumber(op,"transpose",0)+sfzNumber(op,"tune",0)/100.0;
    r.track=sfzNumber(op,"pitch_keytrack",100)/100.0;
    r.gain=sfzNumber(op,"volume",0);
    r.offset=(int)sfzNumber(op,"offset",0);
    r.end=(int)sfzNumber(op,"end",SFZ_NO_END);
    r.loopMode=sfzString(op,"loop_mode");
    r.loopStart=(int)sfzNumber(op,"loop_start",-1);
    r.loopEnd=(int)sfzNumber(op,"loop_end",-1);
    r.used=false;

    // one note plays one sample: keep the attack, first round robin, default key switch
    String trigger=sfzString(op,"trigger");
    bool skip=(!trigger.empty() && trigger!="attack" && trigger!="first");
    if (sfzNumber(op,"seq_position",1)>1.0 || sfzNumber(op,"lorand",0)>0.0) skip=true;
    if (op.count("sw_last")) {
      int want=0, def=0;
      if (sfzNote(sfzString(op,"sw_last"),want) && sfzNote(sfzString(op,"sw_default"),def) && want!=def) skip=true;
    }
    if (r.end<0) skip=true;
    if (r.hi<r.lo) skip=true;
    if (skip) {
      notPlayed++;
      continue;
    }
    regions.push_back(r);
  }
  if (regions.empty()) {
    lastError=p.regions.empty()?"this SFZ file has no regions!":"no region of this SFZ file plays a sample from a key!";
    return;
  }

  // the loudest velocity layer of each key
  int regionOf[128];
  for (int key=0; key<128; key++) {
    regionOf[key]=-1;
    for (int i=0; i<(int)regions.size(); i++) {
      if (key<regions[i].lo || key>regions[i].hi) continue;
      if (regionOf[key]<0 || regions[i].hiVel>regions[regionOf[key]].hiVel) regionOf[key]=i;
    }
    if (regionOf[key]>=0) regions[regionOf[key]].used=true;
  }
  double maxGain=-1e9;
  for (SFZRegion& i: regions) {
    if (i.used) {
      if (i.gain>maxGain) maxGain=i.gain;
    } else {
      notPlayed++;
    }
  }

  DivInstrument* ins=new DivInstrument;
  ins->name=stripPath;
  ins->type=DIV_INS_AMIGA;
  bool isSPU=false;
  for (int i=0; i<song.systemLen; i++) {
    if (song.system[i]==DIV_SYSTEM_PS1 || song.system[i]==DIV_SYSTEM_PS2_SPU2) isSPU=true;
  }
  if (isSPU) ins->type=DIV_INS_PS1;
  ins->amiga.initSample=-1;
  if (!loadAssets) {
    ret.push_back(ins);
    return;
  }

  ins->amiga.useNoteMap=true;
  std::vector<SFZLoaded> loaded;
  std::vector<DivSample*> samples;
  std::vector<String> failed;
  const int firstSample=(int)song.sample.size();
  // the SFZ has the tuning: the setting that tunes a sample by its own root note would apply it twice
  const int detune=getConfInt("sampleImportInstDetune",0);
  if (detune) setConf("sampleImportInstDetune",0);
  for (int i=0; i<(int)regions.size(); i++) {
    SFZRegion& r=regions[i];
    if (!r.used) continue;
    String file;
    if (!sfzFindFile(p.dir,r.file,file)) {
      failed.push_back(fmt::sprintf("%s: file not found",r.file));
      continue;
    }
    if (r.rootFromFile) {
      double fileRoot=60.0;
      if (sfzRootFromWAV(file,fileRoot)) r.root+=fileRoot-60.0;
    }
    // how far the sample has to go up for note 60 to sound right when it plays as itself
    double semis=60.0-r.root+r.tune;
    // every key plays the same note, a whole one: the rest of a fractional root goes into the tuning
    if (r.track==0.0) semis+=r.root-round(r.root);
    semis=CLAMP(semis,-120.0,120.0);
    double gain=r.gain-maxGain;
    String key=fmt::sprintf("%s|%d|%d|%s|%d|%d|%.3f",file,r.offset,r.end,r.loopMode,r.loopStart,r.loopEnd,gain);

    // a sample already loaded serves if it only differs by whole semitones
    int which=-1;
    int noteShift=0;
    for (SFZLoaded& j: loaded) {
      double diff=semis-j.semis;
      if (j.key!=key || fabs(diff-round(diff))>0.005) continue;
      which=j.index;
      noteShift=(int)round(diff);
      break;
    }
    if (which<0) {
      if (firstSample+(int)samples.size()>=32768) {
        failed.push_back(fmt::sprintf("%s: too many samples",r.file));
        continue;
      }
      std::vector<DivSample*> got=sampleFromFile(file.c_str());
      if (got.empty()) {
        failed.push_back(fmt::sprintf("%s: %s",r.file,lastError));
        continue;
      }
      DivSample* s=got[0];
      for (size_t j=1; j<got.size(); j++) delete got[j];

      // loop points count from the start of the file, and the end sample is part of the loop
      bool fileLoop=s->isLoopable();
      int loopStart=(r.loopStart>=0)?r.loopStart:(fileLoop?s->loopStart:0);
      int loopEnd=(r.loopEnd>=0)?(r.loopEnd+1):(fileLoop?s->loopEnd:(int)s->samples);
      bool loop=(r.loopMode=="loop_continuous" || r.loopMode=="loop_sustain");
      if (r.loopMode.empty()) loop=fileLoop || r.loopEnd>=0;
      DivSampleLoopMode loopMode=(fileLoop && r.loopStart<0 && r.loopEnd<0)?s->loopMode:DIV_SAMPLE_LOOP_FORWARD;

      if (s->depth==DIV_SAMPLE_DEPTH_16BIT || s->depth==DIV_SAMPLE_DEPTH_8BIT) {
        int begin=CLAMP(r.offset,0,(int)s->samples-1);
        int end=(r.end<(int)s->samples)?(r.end+1):(int)s->samples;
        if (end>begin && (begin>0 || end<(int)s->samples)) {
          s->loop=false;
          s->loopStart=-1;
          s->loopEnd=-1;
          s->trim(begin,end);
          loopStart-=begin;
          loopEnd-=begin;
        }
        if (gain<0.0) {
          double mul=pow(10.0,gain/20.0);
          if (s->depth==DIV_SAMPLE_DEPTH_16BIT) {
            for (unsigned int j=0; j<s->samples; j++) s->data16[j]=(short)round(s->data16[j]*mul);
          } else {
            for (unsigned int j=0; j<s->samples; j++) s->data8[j]=(signed char)round(s->data8[j]*mul);
          }
        }
        if (loopStart<0) loopStart=0;
        if (loopEnd>(int)s->samples) loopEnd=s->samples;
        s->loop=loop && loopEnd>loopStart;
        s->loopMode=loopMode;
        s->loopStart=s->loop?loopStart:-1;
        s->loopEnd=s->loop?loopEnd:-1;
        // the SPU loops whole 28-sample blocks
        if (s->loop && isSPU && s->alignLoop(28,28,DIV_RESAMPLE_BEST)!=DIV_ALIGN_LOOP_OK) {
          s->loop=false;
          s->loopStart=-1;
          s->loopEnd=-1;
          failed.push_back(fmt::sprintf("%s: too short to loop on this chip",r.file));
        }
      } else if (r.offset>0 || r.end!=SFZ_NO_END || gain<0.0 || !r.loopMode.empty() || r.loopStart>=0 || r.loopEnd>=0) {
        failed.push_back(fmt::sprintf("%s: already encoded, so its trim, volume and loop settings from the SFZ were not applied",r.file));
      }

      // tune through the sample's rate; octaves that take the rate out of its usual range go to the map
      double rate=(double)MAX(s->centerRate,100)*pow(2.0,semis/12.0);
      while (rate>96000.0) {
        rate/=2.0;
        semis-=12.0;
        noteShift+=12;
      }
      while (rate<4000.0) {
        rate*=2.0;
        semis+=12.0;
        noteShift-=12;
      }
      s->centerRate=(int)round(rate);
      which=(int)samples.size();
      samples.push_back(s);
      loaded.push_back(SFZLoaded{key,semis,which});
    }

    for (int key=0; key<128; key++) {
      if (regionOf[key]!=i) continue;
      // pitch_keytrack 0 (drums) plays every key at the root's pitch
      double played=CLAMP(r.root+(key-r.root)*r.track,-1000.0,1000.0);
      int note=(int)round(played)+SFZ_NOTE_OFFSET+noteShift;
      DivInstrumentAmiga::SampleMap& m=ins->amiga.noteMap[key+SFZ_NOTE_OFFSET];
      m.map=firstSample+which;
      m.freq=CLAMP(note,0,179);
    }
  }

  if (detune) setConf("sampleImportInstDetune",detune);
  warnings="";
  if (samples.empty()) {
    lastError=failed.empty()?"no samples!":fmt::sprintf("none of its samples could be loaded! (%s)",failed[0]);
    delete ins;
    return;
  }

  BUSY_BEGIN;
  saveLock.lock();
  for (DivSample* i: samples) song.sample.push_back(i);
  song.sampleLen=song.sample.size();
  checkAssetDir(song.sampleDir,song.sample.size());
  saveLock.unlock();
  renderSamples();
  BUSY_END;

  for (size_t i=0; i<failed.size(); i++) {
    if (i>=8) {
      addWarning(fmt::sprintf("...and %d more",(int)(failed.size()-i)));
      break;
    }
    addWarning(failed[i]);
  }
  if (notPlayed>0) addWarning(fmt::sprintf("%d regions left out: a note plays one sample here, so only the loudest layer of each key is used.",notPlayed));
  if (generators>0) addWarning(fmt::sprintf("%d regions left out: they use a built-in SFZ waveform.",generators));
  ret.push_back(ins);
}
