// Ours. See daw.h.
#include "daw.h"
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
