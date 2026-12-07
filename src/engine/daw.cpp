// Ours. See daw.h.
#include "daw.h"
#include <algorithm>
#include "engine.h"

bool DivDAW::forward(DivEngine* e, int chan, int order, int row, int ticks, DAWCurve& out) {
  out.pitch.assign(ticks,-1);
  out.volL.assign(ticks,-1);
  out.volR.assign(ticks,-1);
  if (e->song.systemLen<1 || e->song.system[0]!=DIV_SYSTEM_PS1) return false;
  if (chan<0 || chan>=24 || chan>=e->getTotalChannelCount()) return false;
  if (order<0 || order>=e->curSubSong->ordersLen || ticks<0) return false;

  // the platform writes voice registers at (voice<<4)+reg; channel n is voice n
  const unsigned int base=(unsigned int)chan<<4;
  bool complete=false;
  e->stop();
  e->repeatPattern=false;
  e->setOrder(order);
  e->synchronizedSoft([&]() {
    e->curOrder=order;
    e->freelance=false;
    e->playing=false;
    e->extValuePresent=false;
    e->remainingLoops=-1;
    DivDispatch* disp=e->disCont[0].dispatch;
    disp->toggleRegisterDump(true);
    disp->getRegisterWrites().clear();
    int pv=-1, lv=-1, rv=-1;
    auto take=[&]() {
      std::vector<DivRegWrite>& writes=disp->getRegisterWrites();
      for (DivRegWrite& w: writes) {
        if (w.addr==base) lv=w.val&0xffff;
        else if (w.addr==base+2) rv=w.val&0xffff;
        else if (w.addr==base+4) pv=w.val&0xffff;
      }
      writes.clear();
    };
    // seeking to the row plays the order from its start: that state is the span's start
    e->playSub(false,row);
    take();
    int t=0;
    for (; t<ticks; t++) {
      bool wrapped=e->nextTick();
      take();
      if (wrapped || !e->playing) break;
      out.pitch[t]=pv;
      out.volL[t]=lv;
      out.volR[t]=rv;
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
  e->stop();
  e->repeatPattern=false;
  e->setOrder(0);
  e->synchronizedSoft([&]() {
    e->curOrder=0;
    e->freelance=false;
    e->playing=false;
    e->extValuePresent=false;
    e->remainingLoops=-1;
    e->playSub(false,0);
    unsigned int rows=e->dawRowCount;
    // nextTick() reports the wrap a few ticks before the last row ends, so the end is the first
    // row start on a row already played (the loop), or playback stopping (FFxx)
    std::vector<bool> seen((size_t)DIV_MAX_PATTERNS*DIV_MAX_ROWS,false);
    for (int t=0; t<maxTicks; t++) {
      e->nextTick();
      if (!e->playing) break;
      DAWTick k;
      k.order=e->prevOrder;
      k.row=e->prevRow;
      k.rowStart=(e->dawRowCount!=rows);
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

void DivDAW::rollNotes(DivEngine* e, const std::vector<DAWTick>& map, int chan, std::vector<DAWNote>& notes, std::vector<DAWMark>& marks) {
  notes.clear();
  marks.clear();
  if (chan<0 || chan>=e->getTotalChannelCount()) return;
  std::vector<int> len;
  rowLengths(map,len);
  const int total=(int)map.size();
  const int policy=e->song.compatFlags.delayBehavior;
  auto honoured=[&](int v, int rowTicks) {
    if (v<=0) return false;
    if (policy==0) return v<rowTicks;
    if (policy==1) return v<=rowTicks;
    return true;
  };
  // events in play order: a delayed note can land after the next row's own note
  struct Ev { int tick; short note; bool cut; int order, row; };
  std::vector<Ev> ev;
  for (int t=0; t<total; t++) {
    const DAWTick& k=map[t];
    if (!k.rowStart) continue;
    DivPattern* p=e->curPat[chan].getPattern(e->curOrders->ord[chan][k.order],false);
    int delay=0, cut=-1;
    for (int x=0; x<e->curPat[chan].effectCols; x++) {
      short fx=p->newData[k.row][DIV_PAT_FX(x)], fv=p->newData[k.row][DIV_PAT_FXVAL(x)];
      if (fv<0) fv=0;
      if (fx==0xed && honoured(fv,len[t])) delay=fv;
      else if (fx==0xec && honoured(fv,len[t])) cut=fv;
      else if (fx==0x0c || fx==0x90 || fx==0x91 || fx==0x92) marks.push_back({t,fx,fv});
    }
    short n=p->newData[k.row][DIV_PAT_NOTE];
    if (n>=0 && n!=DIV_NOTE_NULL_PAT && n!=DIV_MACRO_REL) ev.push_back({t+delay,n,false,k.order,k.row});
    if (cut>=0) ev.push_back({t+cut,-1,true,k.order,k.row});
  }
  // same tick: the later row wins, so it sorts last (stable sort keeps row order)
  std::stable_sort(ev.begin(),ev.end(),[](const Ev& x, const Ev& y) { return x.tick<y.tick; });
  int open=-1;
  for (const Ev& v: ev) {
    if (v.tick>=total) break;
    if (open>=0) {
      notes[open].end=v.tick;
      // a note whose time is taken by another event on the same tick never sounds
      if (notes[open].end<=notes[open].start) notes.erase(notes.begin()+open);
      open=-1;
    }
    if (!v.cut && v.note<180) {
      notes.push_back({v.tick,total,v.note,v.order,v.row});
      open=(int)notes.size()-1;
    }
  }
}

bool DivDAW::moveNote(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int to, short note) {
  if (chan<0 || chan>=e->getTotalChannelCount()) return false;
  if (to<0 || to>=(int)map.size() || note<0 || note>=180) return false;
  int t0=to;
  while (t0>0 && !map[t0].rowStart) t0--;
  if (!map[t0].rowStart) return false;
  std::vector<int> len;
  rowLengths(map,len);
  const int delay=to-t0;
  const int policy=e->song.compatFlags.delayBehavior;
  if (delay>0 && ((policy==0 && delay>=len[t0]) || (policy==1 && delay>len[t0]))) return false;
  const int dOrd=map[t0].order, dRow=map[t0].row;
  const int cols=e->curPat[chan].effectCols;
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
