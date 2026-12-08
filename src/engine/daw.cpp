// Ours. See daw.h.
#include "daw.h"
#include <algorithm>
#include <string.h>
#include "engine.h"

// Analysis mode for a silent pass, constructed first thing inside the engine lock and destroyed
// at its end, so the audio thread never sees a half-detached output. MIDI output is detached for
// the whole pass, playSub(), nextTick() and reset() included, and pattern repeat is turned off;
// both come back before the lock is released. Song playback is stopped before the lock is taken
// (stopIfPlaying), with MIDI still attached so external notes get their note-offs.
struct DivDAW::Quiet {
  DivEngine* e;
  bool repeat;
  TAMidiOut* midi;
  Quiet(DivEngine* eng): e(eng), repeat(false), midi(NULL) {
    repeat=e->repeatPattern;
    e->repeatPattern=false;
    if (e->output) {
      midi=e->output->midiOut;
      e->output->midiOut=NULL;
    }
  }
  ~Quiet() {
    e->repeatPattern=repeat;
    if (e->output) e->output->midiOut=midi;
  }
  // stop() also ends a sample preview, so it is only called when the song is playing
  static void stopIfPlaying(DivEngine* e) {
    if (e->playing) e->stop();
  }
};

bool DivDAW::canCapture(DivEngine* e, int chan) {
  if (e->song.systemLen<1 || e->song.system[0]!=DIV_SYSTEM_PS1) return false;
  return chan>=0 && chan<24 && chan<e->getTotalChannelCount();
}

bool DivDAW::forward(DivEngine* e, int chan, int order, int row, int ticks, DAWCurve& out) {
  out.pitch.assign(ticks,-1);
  out.volL.assign(ticks,-1);
  out.volR.assign(ticks,-1);
  out.keyOn.assign(ticks,0);
  out.keyOff.assign(ticks,0);
  if (!canCapture(e,chan)) return false;
  if (order<0 || order>=e->curSubSong->ordersLen || ticks<0) return false;

  // the platform writes voice registers at (voice<<4)+reg; channel n is voice n
  const unsigned int base=(unsigned int)chan<<4;
  bool complete=false;
  Quiet::stopIfPlaying(e);
  e->setOrder(order);
  e->synchronizedSoft([&]() {
    Quiet quiet(e);
    e->curOrder=order;
    e->freelance=false;
    e->playing=false;
    e->extValuePresent=false;
    e->remainingLoops=-1;
    DivDispatch* disp=e->disCont[0].dispatch;
    disp->toggleRegisterDump(true);
    disp->getRegisterWrites().clear();
    int pv=-1, lv=-1, rv=-1;
    bool kon=false, koff=false;
    // KON at 18Ah:188h and KOFF at 18Eh:18Ch, one bit per voice
    const unsigned int bitAddr=(chan<16)?0:2;
    const unsigned int bit=1u<<(chan&15);
    auto take=[&]() {
      std::vector<DivRegWrite>& writes=disp->getRegisterWrites();
      for (DivRegWrite& w: writes) {
        if (w.addr==base) lv=w.val&0xffff;
        else if (w.addr==base+2) rv=w.val&0xffff;
        else if (w.addr==base+4) pv=w.val&0xffff;
        else if (w.addr==0x188+bitAddr && (w.val&bit)) kon=true;
        else if (w.addr==0x18c+bitAddr && (w.val&bit)) koff=true;
      }
      writes.clear();
    };
    // seeking to the row plays the order from its start: that state is the span's start
    e->playSub(false,row);
    take();
    kon=false;
    koff=false;
    int t=0;
    // only a stop ends the capture: nextTick() reports the wrap before the last row is over, and
    // playback goes on through jumps and the loop the way tickMap follows it
    for (; t<ticks; t++) {
      e->nextTick();
      take();
      if (!e->playing) break;
      out.pitch[t]=pv;
      out.volL[t]=lv;
      out.volR[t]=rv;
      out.keyOn[t]=kon;
      out.keyOff[t]=koff;
      kon=false;
      koff=false;
    }
    complete=(t==ticks);
    disp->toggleRegisterDump(false);
    e->remainingLoops=-1;
    e->playing=false;
    e->freelance=false;
    e->extValuePresent=false;
    // the silent pass leaves the chips where the span ended (notes held); clear them
    e->reset();
  });
  return complete;
}

bool DivDAW::tickMap(DivEngine* e, int maxTicks, std::vector<DAWTick>& out) {
  out.clear();
  if (e->curSubSong->ordersLen<1 || maxTicks<1) return false;
  Quiet::stopIfPlaying(e);
  e->setOrder(0);
  e->synchronizedSoft([&]() {
    Quiet quiet(e);
    e->curOrder=0;
    e->freelance=false;
    e->playing=false;
    e->extValuePresent=false;
    e->remainingLoops=-1;
    e->playSub(false,0);
    unsigned int rows=e->dawRowCount;
    unsigned int resets=e->dawResetCount;
    // nextTick() reports the wrap a few ticks before the last row ends, so the end is the first
    // row start on a row already played (the loop), or playback stopping (FFxx)
    std::vector<bool> seen((size_t)DIV_MAX_PATTERNS*DIV_MAX_ROWS,false);
    for (int t=0; t<maxTicks; t++) {
      const int speed=e->nextSpeed;
      e->nextTick();
      if (!e->playing) break;
      DAWTick k;
      k.speed=speed;
      k.order=e->prevOrder;
      k.row=e->prevRow;
      k.rowStart=(e->dawRowCount!=rows);
      k.rowSpeed=k.rowStart?e->dawRowSpeed:0;
      k.reset=(e->dawResetCount!=resets);
      resets=e->dawResetCount;
      rows=e->dawRowCount;
      if (k.rowStart) {
        size_t at=(size_t)k.order*DIV_MAX_ROWS+k.row;
        if (seen[at]) break;
        seen[at]=true;
      }
      out.push_back(k);
    }
    e->remainingLoops=-1;
    e->playing=false;
    e->freelance=false;
    e->extValuePresent=false;
    // the silent pass leaves the chips where the span ended (notes held); clear them
    e->reset();
  });
  return !out.empty();
}

void DivDAW::rowLengths(const std::vector<DAWTick>& map, std::vector<int>& out) {
  out.assign(map.size(),0);
  int next=(int)map.size();
  for (int t=(int)map.size()-1; t>=0; t--) {
    if (map[t].rowStart) {
      out[t]=next-t;
      next=t;
    }
  }
}

namespace {
// delayBehavior as playback.cpp applies it, against the speed in force when the row (or the
// delayed row) runs (DAWTick::speed). EDxx: 0 honours values below the speed, 1 up to it, 2 any.
// ECxx: 2 any, else below the speed.
bool dawDelayOk(int policy, int v, int speed) {
  if (v<=0) return false;
  if (policy==0) return v<speed;
  if (policy==1) return v<=speed;
  return true;
}
bool dawCutOk(int policy, int v, int speed) {
  if (v<=0) return false;
  return policy==2 || v<speed;
}
}

void DivDAW::rollNotes(DivEngine* e, const std::vector<DAWTick>& map, int chan, std::vector<DAWNote>& notes, std::vector<DAWMark>& marks) {
  notes.clear();
  marks.clear();
  if (chan<0 || chan>=e->getTotalChannelCount()) return;
  const int total=(int)map.size();
  const int policy=e->song.compatFlags.delayBehavior;
  const int cols=e->curPat[chan].effectCols;
  // channel events in execution order. On one tick a delayed row runs first (phase 0), then a
  // reset from a loop back (1), then the row starting there (2), then the cut timer (3, it is
  // ticked after nextRow).
  struct Ev { int tick, phase, seq; short note; bool cut, dead, reset; int order, row; };
  std::vector<Ev> ev;
  int seq=0, cutAt=-1;
  auto patAt=[&](int order) { return e->curPat[chan].getPattern(e->curOrders->ord[chan][order],false); };
  // a row runs at its start, or when its EDxx expires: note, markers, and ECxx counted from there
  auto exec=[&](int order, int row, int at, int phase) {
    DivPattern* p=patAt(order);
    int cut=0;
    for (int x=0; x<cols; x++) {
      short fx=p->newData[row][DIV_PAT_FX(x)], fv=p->newData[row][DIV_PAT_FXVAL(x)];
      if (fv<0) fv=0;
      if (fx==0xec && dawCutOk(policy,fv,(phase==2)?map[at].rowSpeed:map[at].speed)) cut=fv;
      else if (fx==0x0c || fx==0x90 || fx==0x91 || fx==0x92) marks.push_back({at,fx,fv});
    }
    short n=p->newData[row][DIV_PAT_NOTE];
    if (n>=0 && n!=DIV_NOTE_NULL_PAT && n!=DIV_MACRO_REL) ev.push_back({at,phase,seq++,n,false,false,false,order,row});
    if (cut>0) {
      // one cut timer per channel: a new ECxx replaces one that has not fired yet
      if (cutAt>=0 && ev[cutAt].tick>=at) ev[cutAt].dead=true;
      ev.push_back({at+cut,3,seq++,-1,true,false,false,order,row});
      cutAt=(int)ev.size()-1;
    }
  };
  bool pend=false;
  int pendAt=0, pendOrd=0, pendRow=0;
  for (int t=0; t<total; t++) {
    // the delay countdown runs before nextRow: a delay as long as its row fires ahead of the next
    if (pend && pendAt==t) {
      exec(pendOrd,pendRow,t,0);
      pend=false;
    }
    const DAWTick& k=map[t];
    // a reset (loop back) after the delayed rows of this tick clears the pending delay and
    // cut and silences the channel
    if (k.reset) {
      pend=false;
      if (cutAt>=0 && ev[cutAt].tick>=t) ev[cutAt].dead=true;
      ev.push_back({t,1,seq++,-1,false,false,true,-1,-1});
    }
    if (!k.rowStart) continue;
    // outside lax a delay still pending at the next row never runs
    if (policy!=2) pend=false;
    DivPattern* p=patAt(k.order);
    int delay=0;
    for (int x=0; x<cols; x++) {
      short fx=p->newData[k.row][DIV_PAT_FX(x)], fv=p->newData[k.row][DIV_PAT_FXVAL(x)];
      if (fx==0xed && dawDelayOk(policy,(fv<0)?0:fv,k.rowSpeed)) delay=fv;
    }
    if (delay>0) {
      // replaces a pending delay, whose row then never runs
      pend=true;
      pendAt=t+delay;
      pendOrd=k.order;
      pendRow=k.row;
    } else {
      exec(k.order,k.row,t,2);
    }
  }
  std::stable_sort(ev.begin(),ev.end(),[](const Ev& x, const Ev& y) {
    if (x.tick!=y.tick) return x.tick<y.tick;
    if (x.phase!=y.phase) return x.phase<y.phase;
    return x.seq<y.seq;
  });
  std::stable_sort(marks.begin(),marks.end(),[](const DAWMark& x, const DAWMark& y) { return x.tick<y.tick; });
  int open=-1;
  for (const Ev& v: ev) {
    if (v.dead) continue;
    if (v.tick>=total) break;
    if (open>=0) {
      DAWNote& o=notes[open];
      o.end=v.tick;
      o.endKind=v.reset?DAW_END_RESET:(v.cut?DAW_END_CUT:((v.note<180)?DAW_END_NOTE:DAW_END_OFF));
      o.endOrder=v.order;
      o.endRow=v.row;
      // a note whose time is taken by another event on the same tick never sounds
      if (o.end<=o.start) notes.erase(notes.begin()+open);
      open=-1;
    }
    if (!v.cut && !v.reset && v.note<180) {
      notes.push_back({v.tick,total,v.note,v.order,v.row,DAW_END_SONG,-1,-1});
      open=(int)notes.size()-1;
    }
  }
}

namespace {
// After an edit: playback still walks the same ticks (an edit can move an FFxx/0Bxx/0Dxx with
// the EDxx it removes or adds). Plays the song again silently, so the engine must be stopped.
bool dawSameTiming(DivEngine* e, const std::vector<DAWTick>& map) {
  std::vector<DAWTick> now;
  DivDAW::tickMap(e,(int)map.size()+1,now);
  if (now.size()!=map.size()) return false;
  for (size_t i=0; i<map.size(); i++) {
    if (now[i].order!=map[i].order || now[i].row!=map[i].row || now[i].rowStart!=map[i].rowStart) return false;
    // the speeds decide which EDxx/ECxx playback honours (an added column can expose a hidden 0Fxx)
    if (now[i].speed!=map[i].speed || now[i].rowSpeed!=map[i].rowSpeed || now[i].reset!=map[i].reset) return false;
  }
  return true;
}
// Copies of the patterns an edit touches, put back if the read-back fails.
struct DAWSnap {
  std::vector<std::pair<DivPattern*,std::vector<short>>> pats;
  void add(DivPattern* p) {
    if (p==NULL) return;
    for (auto& x: pats) if (x.first==p) return;
    pats.push_back({p,std::vector<short>(&p->newData[0][0],&p->newData[0][0]+DIV_MAX_ROWS*DIV_MAX_COLS)});
  }
  void restore() {
    for (auto& x: pats) memcpy(&x.first->newData[0][0],x.second.data(),x.second.size()*sizeof(short));
  }
};
bool dawSameNote(const DAWNote& a, const DAWNote& b) {
  return a.start==b.start && a.note==b.note && a.order==b.order && a.row==b.row;
}
}

bool DivDAW::moveNote(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int to, short note) {
  if (chan<0 || chan>=e->getTotalChannelCount()) return false;
  if (to<0 || to>=(int)map.size() || note<0 || note>=180) return false;
  if (n.order<0 || n.order>=e->curSubSong->ordersLen || n.row<0 || n.row>=e->curSubSong->patLen) return false;
  int t0=to;
  while (t0>0 && !map[t0].rowStart) t0--;
  if (!map[t0].rowStart) return false;
  const int delay=to-t0;
  const int policy=e->song.compatFlags.delayBehavior;
  // EDxx holds one byte
  if (delay>0xff) return false;
  if (delay>0 && !dawDelayOk(policy,delay,map[t0].rowSpeed)) return false;
  const int dOrd=map[t0].order, dRow=map[t0].row;
  const int cols=e->curPat[chan].effectCols;
  // the note must still be where the roll saw it (an undo or edit since then moves it)
  DivPattern* srcRead=e->curPat[chan].getPattern(e->curOrders->ord[chan][n.order],false);
  if (srcRead->newData[n.row][DIV_PAT_NOTE]!=n.note) return false;
  DivPattern* src=e->curPat[chan].getPattern(e->curOrders->ord[chan][n.order],true);
  DivPattern* dst=e->curPat[chan].getPattern(e->curOrders->ord[chan][dOrd],true);
  const bool same=(src==dst && n.row==dRow);
  short d=dst->newData[dRow][DIV_PAT_NOTE];
  if (!same && d>=0 && d!=DIV_NOTE_NULL_PAT) return false;
  // the EDxx column: the source's own when the cell stays, else an existing ED or an empty one
  auto edCol=[&](DivPattern* p, int row) {
    for (int x=0; x<cols; x++) if (p->newData[row][DIV_PAT_FX(x)]==0xed) return x;
    return -1;
  };
  // playback runs the last honoured EDxx of a row; more than one in the target row is refused
  int dEds=0;
  for (int x=0; x<cols; x++) if (dst->newData[dRow][DIV_PAT_FX(x)]==0xed) dEds++;
  if (dEds>1) return false;
  int dCol=edCol(dst,dRow);
  if (delay>0 && dCol<0) {
    for (int x=0; x<cols && dCol<0; x++) if (dst->newData[dRow][DIV_PAT_FX(x)]<0) dCol=x;
    // none free: add a column, as the pattern editor would, up to the maximum
    if (dCol<0 && cols<DIV_MAX_EFFECTS) dCol=cols;
    if (dCol<0) return false;
  }
  if (!same && delay==0 && dCol>=0) {
    // a delay already in the target row would move the note off `to`
    return false;
  }
  std::vector<DAWNote> before;
  std::vector<DAWMark> marks;
  rollNotes(e,map,chan,before,marks);
  DAWSnap snap;
  snap.add(src);
  snap.add(dst);
  const unsigned char colsBefore=e->curPat[chan].effectCols;
  short ins=src->newData[n.row][DIV_PAT_INS], vol=src->newData[n.row][DIV_PAT_VOL];
  int sCol=edCol(src,n.row);
  src->newData[n.row][DIV_PAT_NOTE]=-1;
  src->newData[n.row][DIV_PAT_INS]=-1;
  src->newData[n.row][DIV_PAT_VOL]=-1;
  if (sCol>=0) {
    src->newData[n.row][DIV_PAT_FX(sCol)]=-1;
    src->newData[n.row][DIV_PAT_FXVAL(sCol)]=-1;
  }
  dst->newData[dRow][DIV_PAT_NOTE]=note;
  dst->newData[dRow][DIV_PAT_INS]=ins;
  dst->newData[dRow][DIV_PAT_VOL]=vol;
  if (delay>0) {
    if (dCol>=e->curPat[chan].effectCols) e->curPat[chan].effectCols=dCol+1;
    dst->newData[dRow][DIV_PAT_FX(dCol)]=0xed;
    dst->newData[dRow][DIV_PAT_FXVAL(dCol)]=delay;
  }
  // read the result back: same tick map, the note at `to` with `note`, every other note as it was
  bool ok=dawSameTiming(e,map);
  if (ok) {
    std::vector<DAWNote> after;
    rollNotes(e,map,chan,after,marks);
    std::vector<DAWNote> a, b;
    bool found=false;
    for (const DAWNote& x: before) if (!dawSameNote(x,n)) a.push_back(x);
    for (const DAWNote& x: after) {
      if (!found && x.start==to && x.note==note && x.order==dOrd && x.row==dRow) found=true;
      else b.push_back(x);
    }
    ok=found && a.size()==b.size();
    for (size_t i=0; ok && i<a.size(); i++) if (!dawSameNote(a[i],b[i])) ok=false;
  }
  if (!ok) {
    snap.restore();
    e->curPat[chan].effectCols=colsBefore;
    return false;
  }
  return true;
}

bool DivDAW::setNoteEnd(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int end) {
  if (chan<0 || chan>=e->getTotalChannelCount()) return false;
  const int total=(int)map.size();
  if (end<=n.start || end>total) return false;
  if (n.order<0 || n.order>=e->curSubSong->ordersLen || n.row<0 || n.row>=e->curSubSong->patLen) return false;
  std::vector<DAWNote> notes;
  std::vector<DAWMark> marks;
  rollNotes(e,map,chan,notes,marks);
  // the next note on the channel bounds how far the end can go
  int nextStart=total;
  for (const DAWNote& x: notes) if (x.start>n.start && x.start<nextStart) nextStart=x.start;
  if (end>nextStart) return false;
  std::vector<int> len;
  rowLengths(map,len);
  const int policy=e->song.compatFlags.delayBehavior;
  const int cols=e->curPat[chan].effectCols;
  auto patRead=[&](int order) { return e->curPat[chan].getPattern(e->curOrders->ord[chan][order],false); };
  auto patAt=[&](int order) { return e->curPat[chan].getPattern(e->curOrders->ord[chan][order],true); };
  auto rowStartOf=[&](int t) { while (t>0 && !map[t].rowStart) t--; return t; };
  auto fxCol=[&](DivPattern* p, int row, short fx) {
    for (int x=0; x<cols; x++) if (p->newData[row][DIV_PAT_FX(x)]==fx) return x;
    return -1;
  };
  auto freeCol=[&](DivPattern* p, int row, short fx) {
    int c=fxCol(p,row,fx);
    for (int x=0; x<cols && c<0; x++) if (p->newData[row][DIV_PAT_FX(x)]<0) c=x;
    if (c<0 && cols<DIV_MAX_EFFECTS) c=cols;
    return c;
  };
  // the note must still be where the roll saw it
  if (patRead(n.order)->newData[n.row][DIV_PAT_NOTE]!=n.note) return false;
  // the tick its row started (the note itself may start later, after EDxx)
  int ownStart=-1;
  for (int t=std::min(n.start,total-1); t>=0; t--) {
    if (map[t].rowStart && map[t].order==n.order && map[t].row==n.row) {
      ownStart=t;
      break;
    }
  }
  if (ownStart<0) return false;
  DivPattern* own=patAt(n.order);
  // the cell holding what ends the note now; the edit removes exactly that event
  DivPattern* termPat=NULL;
  int termRow=-1;
  if (n.endKind==DAW_END_OFF || n.endKind==DAW_END_CUT) {
    if (n.endOrder<0 || n.endOrder>=e->curSubSong->ordersLen || n.endRow<0) return false;
    termPat=patAt(n.endOrder);
    termRow=n.endRow;
    short d=termPat->newData[termRow][DIV_PAT_NOTE];
    if (n.endKind==DAW_END_OFF && d!=DIV_NOTE_OFF && d!=DIV_NOTE_REL) return false;
    if (n.endKind==DAW_END_CUT) {
      if (fxCol(termPat,termRow,0xec)<0) return false;
      // an ECxx in a row with a note of its own is that note's
      if (!(termPat==own && termRow==n.row) && d>=0 && d<180) return false;
    }
  }
  // plan the new terminator before touching anything
  DivPattern* tp=NULL;
  int tRow=-1, tCol=-1, tVal=0;
  bool useCut=false;
  if (end<nextStart) {
    if (end<ownStart+len[ownStart]) {
      // ECxx in the note's row, counted from when the row runs (its EDxx included)
      useCut=true;
      tp=own;
      tRow=n.row;
      tVal=end-n.start;
      // checked against the speed when the row runs, i.e. at the note's start
      if (tVal>0xff || !dawCutOk(policy,tVal,(n.start==ownStart)?map[n.start].rowSpeed:map[n.start].speed)) return false;
      tCol=freeCol(own,n.row,0xec);
      if (tCol<0) return false;
    } else {
      int rs=rowStartOf(end);
      tp=patAt(map[rs].order);
      tRow=map[rs].row;
      tVal=end-rs;
      const bool ownOff=(n.endKind==DAW_END_OFF && tp==termPat && tRow==termRow);
      short d=tp->newData[tRow][DIV_PAT_NOTE];
      // only the off that ends this note today may sit there
      if (d>=0 && d!=DIV_NOTE_NULL_PAT && !ownOff) return false;
      // any other EDxx in that row would move the off
      if (fxCol(tp,tRow,0xed)>=0 && !ownOff) return false;
      if (tVal>0) {
        if (tVal>0xff || !dawDelayOk(policy,tVal,map[rs].rowSpeed)) return false;
        tCol=freeCol(tp,tRow,0xed);
        if (tCol<0) return false;
      }
    }
  }
  // keep what the edit can touch, to put it back if playback would not end the note at `end`
  DAWSnap snap;
  snap.add(own);
  snap.add(termPat);
  snap.add(tp);
  const unsigned char colsBefore=e->curPat[chan].effectCols;
  // remove the current terminator
  if (termPat!=NULL) {
    if (n.endKind==DAW_END_CUT) {
      for (int x=0; x<cols; x++) if (termPat->newData[termRow][DIV_PAT_FX(x)]==0xec) {
        termPat->newData[termRow][DIV_PAT_FX(x)]=-1;
        termPat->newData[termRow][DIV_PAT_FXVAL(x)]=-1;
      }
    } else {
      termPat->newData[termRow][DIV_PAT_NOTE]=-1;
      for (int x=0; x<cols; x++) if (termPat->newData[termRow][DIV_PAT_FX(x)]==0xed) {
        termPat->newData[termRow][DIV_PAT_FX(x)]=-1;
        termPat->newData[termRow][DIV_PAT_FXVAL(x)]=-1;
      }
    }
  }
  // write the new one
  if (tp!=NULL) {
    if (tCol>=e->curPat[chan].effectCols) e->curPat[chan].effectCols=tCol+1;
    if (useCut) {
      tp->newData[tRow][DIV_PAT_FX(tCol)]=0xec;
      tp->newData[tRow][DIV_PAT_FXVAL(tCol)]=tVal;
    } else {
      tp->newData[tRow][DIV_PAT_NOTE]=DIV_NOTE_OFF;
      if (tVal>0) {
        tp->newData[tRow][DIV_PAT_FX(tCol)]=0xed;
        tp->newData[tRow][DIV_PAT_FXVAL(tCol)]=tVal;
      }
    }
  }
  // read the result back: the note ends at `end` and every other note keeps its cell, tick and
  // pitch. An off left between the note and `end`, or an EDxx that replaces a later row's
  // pending delay, fails this, and the edit is undone.
  std::vector<DAWNote> after;
  rollNotes(e,map,chan,after,marks);
  bool ok=(after.size()==notes.size()) && dawSameTiming(e,map);
  for (size_t i=0; ok && i<after.size(); i++) {
    const DAWNote& x=after[i];
    const DAWNote& y=notes[i];
    if (x.start!=y.start || x.note!=y.note || x.order!=y.order || x.row!=y.row) ok=false;
    else if (x.start==n.start && x.order==n.order && x.row==n.row && x.end!=end) ok=false;
  }
  if (!ok) {
    snap.restore();
    e->curPat[chan].effectCols=colsBefore;
    return false;
  }
  return true;
}

std::vector<DAWCmd> DivDAW::quantise(DivEngine* e, int chan, int order, int row, const DAWCurve& target) {
  (void)e; (void)chan; (void)order; (void)row; (void)target;
  return {};
}

void DivDAW::clearEffects(DivEngine* e, int chan, int order, int row, int rows) {
  DivPattern* pat=e->curPat[chan].getPattern(e->curOrders->ord[chan][order],true);
  int cols=e->curPat[chan].effectCols;
  for (int r=row; r<row+rows && r<e->curSubSong->patLen; r++) {
    for (int c=0; c<cols; c++) {
      pat->newData[r][DIV_PAT_FX(c)]=-1;
      pat->newData[r][DIV_PAT_FXVAL(c)]=-1;
    }
  }
}

void DivDAW::apply(DivEngine* e, int chan, const std::vector<DAWCmd>& cmds) {
  for (const DAWCmd& c: cmds) {
    DivPattern* pat=e->curPat[chan].getPattern(e->curOrders->ord[chan][c.order],true);
    pat->newData[c.row][DIV_PAT_FX(c.col)]=c.fx;
    pat->newData[c.row][DIV_PAT_FXVAL(c.col)]=c.val;
  }
}
