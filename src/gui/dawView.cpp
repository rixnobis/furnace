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

// Ours. DAW view, read-only first cut: the order list as a timeline of pattern clips per
// channel, and one channel's notes on a tick grid. Positions come from DivDAW::tickMap, i.e.
// from playback, so speed changes and grooves land where the replayer puts them.

#include "gui.h"
#include "../engine/daw.h"
#include <imgui.h>
#include <math.h>

namespace {
  struct DAWViewState {
    std::vector<DAWTick> map;
    // first tick of each order as played, -1 = not reached
    std::vector<int> orderStart, orderEnd;
    // for a row-start tick: how many ticks that row plays
    std::vector<int> rowLen;
    DivSubSong* builtFor=NULL;
    int builtOrders=-1;
    // 0 = fit the whole song to the window on the next frame
    float pxPerTick=0.0f;
    int chan=0;
    bool stale=true;
    // selected channel's register curve over the whole song (PS1 only), -1 = not built
    DAWCurve curve;
    int curveChan=-1;
    // a note being dragged in the roll
    bool dragging=false;
    // true: the drag started on the note's right edge and sets its end
    bool resizing=false;
    DAWNote dragFrom;
    // content hash of every channel's patterns in the order list, checked every few frames, so
    // edits made elsewhere (pattern editor, undo) rebuild the map and the lanes
    unsigned long long songHash=0;
    int hashCountdown=0;
  };
  DAWViewState dv;

  unsigned long long patternHash(DivEngine* e) {
    unsigned long long h=1469598103934665603ULL;
    int chans=e->getTotalChannelCount();
    for (int c=0; c<chans; c++) {
      h^=(unsigned long long)e->curPat[c].effectCols; h*=1099511628211ULL;
      for (int o=0; o<e->curSubSong->ordersLen; o++) {
        int pat=e->curOrders->ord[c][o];
        h^=(unsigned long long)pat; h*=1099511628211ULL;
        DivPattern* p=e->curPat[c].data[pat];
        if (p==NULL) continue;
        const short* d=&p->newData[0][0];
        for (int i=0; i<e->curSubSong->patLen*DIV_MAX_COLS; i++) { h^=(unsigned short)d[i]; h*=1099511628211ULL; }
      }
    }
    return h;
  }

  ImU32 clipColor(int pat) {
    float h=(float)((pat*37)%256)/256.0f;
    ImVec4 c;
    ImGui::ColorConvertHSVtoRGB(h,0.45f,0.75f,c.x,c.y,c.z);
    c.w=1.0f;
    return ImGui::GetColorU32(c);
  }
}

void FurnaceGUI::drawDAWView() {
  if (nextWindow==GUI_WINDOW_DAW_VIEW) {
    dawViewOpen=true;
    ImGui::SetNextWindowFocus();
    nextWindow=GUI_WINDOW_NOTHING;
  }
  if (!dawViewOpen) return;
  ImGui::SetNextWindowSize(ImVec2(900.0f*dpiScale,520.0f*dpiScale),ImGuiCond_FirstUseEver);
  if (ImGui::Begin("DAW View",&dawViewOpen,globalWinFlags,_("DAW View"))) {
    if (dv.builtFor!=e->curSubSong || dv.builtOrders!=e->curSubSong->ordersLen) dv.stale=true;
    if (--dv.hashCountdown<=0) {
      dv.hashCountdown=15;
      unsigned long long hh=patternHash(e);
      if (hh!=dv.songHash) {
        dv.songHash=hh;
        dv.stale=true;
      }
    }
    bool playing=e->isPlaying();
    if (dv.stale && !playing) {
      // tickMap plays the song from the top without audio; put the position back afterwards
      unsigned char ord=e->getOrder();
      DivDAW::tickMap(e,1<<22,dv.map);
      e->setOrder(ord);
      int n=e->curSubSong->ordersLen;
      dv.orderStart.assign(n,-1);
      dv.orderEnd.assign(n,-1);
      DivDAW::rowLengths(dv.map,dv.rowLen);
      for (int t=0; t<(int)dv.map.size(); t++) {
        int o=dv.map[t].order;
        if (o<0 || o>=n) continue;
        if (dv.orderStart[o]<0) dv.orderStart[o]=t;
        dv.orderEnd[o]=t+1;
      }
      dv.builtFor=e->curSubSong;
      dv.builtOrders=n;
      dv.stale=false;
      dv.curveChan=-1;
      dv.songHash=patternHash(e);
      logD("DAW view: tick map rebuilt, %d ticks",(int)dv.map.size());
    }
    int chans=e->getTotalChannelCount();
    if (dv.chan>=chans) dv.chan=0;

    if (ImGui::Button(_("Refresh"))) dv.stale=true;
    if (playing) {
      ImGui::SameLine();
      ImGui::TextUnformatted(_("(stop playback to refresh)"));
    }
    ImGui::SameLine();
    if (ImGui::Button(_("Fit"))) dv.pxPerTick=0.0f;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f*dpiScale);
    ImGui::SliderFloat(_("Zoom"),&dv.pxPerTick,0.01f,16.0f,"%.2f px/tick",ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::Text(_("%d ticks"),(int)dv.map.size());

    const float laneH=ImGui::GetFrameHeight();
    const float nameW=ImGui::CalcTextSize("WWWWWW").x;
    if (dv.pxPerTick<=0.0f && !dv.map.empty()) {
      float avail=ImGui::GetContentRegionAvail().x-nameW-ImGui::GetStyle().ScrollbarSize-16.0f*dpiScale;
      dv.pxPerTick=CLAMP(avail/((float)dv.map.size()*dpiScale),0.01f,16.0f);
    }
    const float px=dv.pxPerTick*dpiScale;
    const float width=nameW+px*(float)dv.map.size()+8.0f*dpiScale;
    ImU32 textCol=ImGui::GetColorU32(ImGuiCol_Text);
    ImU32 gridCol=ImGui::GetColorU32(ImGuiCol_Border);
    ImU32 selCol=ImGui::GetColorU32(ImGuiCol_Header);

    // timeline: one lane per channel, one clip per order the song reaches
    float timelineH=MIN(laneH*(float)chans+4.0f,ImGui::GetContentRegionAvail().y*0.45f);
    if (ImGui::BeginChild("DAWTimeline",ImVec2(0,timelineH),true,ImGuiWindowFlags_HorizontalScrollbar)) {
      ImDrawList* dl=ImGui::GetWindowDrawList();
      ImVec2 origin=ImGui::GetCursorScreenPos();
      const float markH=ImGui::GetTextLineHeight();
      ImGui::Dummy(ImVec2(width,markH+laneH*(float)chans));
      // song-flow effects on any channel: 0Bxx jump, 0Dxx break, FFxx stop
      for (int t=0; t<(int)dv.map.size(); t++) {
        const DAWTick& k=dv.map[t];
        if (!k.rowStart) continue;
        String what;
        for (int c=0; c<chans; c++) {
          DivPattern* p=e->curPat[c].getPattern(e->curOrders->ord[c][k.order],false);
          for (int x=0; x<e->curPat[c].effectCols; x++) {
            short fx=p->newData[k.row][DIV_PAT_FX(x)], fv=p->newData[k.row][DIV_PAT_FXVAL(x)];
            if (fx==0x0b || fx==0x0d || fx==0xff) what+=fmt::sprintf("%s%.2X%.2X",what.empty()?"":" ",fx,fv<0?0:fv);
          }
        }
        if (what.empty()) continue;
        // the marker sits at the end of the row, where the jump takes effect
        float x=origin.x+nameW+px*(float)(t+dv.rowLen[t]);
        dl->AddTriangleFilled(ImVec2(x-4.0f*dpiScale,origin.y),ImVec2(x+4.0f*dpiScale,origin.y),ImVec2(x,origin.y+markH),textCol);
        if (ImGui::IsMouseHoveringRect(ImVec2(x-5.0f*dpiScale,origin.y),ImVec2(x+5.0f*dpiScale,origin.y+markH)) && ImGui::IsWindowHovered()) {
          ImGui::SetTooltip(_("%.2X:%.2X %s"),k.order,k.row,what.c_str());
        }
      }
      origin.y+=markH;
      for (int c=0; c<chans; c++) {
        float y0=origin.y+laneH*(float)c;
        if (c==dv.chan) dl->AddRectFilled(ImVec2(origin.x,y0),ImVec2(origin.x+width,y0+laneH),selCol);
        dl->AddText(ImVec2(origin.x,y0),textCol,e->getChannelShortName(c));
        for (int o=0; o<(int)dv.orderStart.size(); o++) {
          if (dv.orderStart[o]<0) continue;
          int pat=e->curOrders->ord[c][o];
          ImVec2 a(origin.x+nameW+px*(float)dv.orderStart[o],y0+1.0f);
          ImVec2 b(origin.x+nameW+px*(float)dv.orderEnd[o],y0+laneH-1.0f);
          dl->AddRectFilled(a,b,clipColor(pat),2.0f);
          dl->AddRect(a,b,gridCol,2.0f);
          char label[16];
          snprintf(label,15,"%.2X",pat);
          if (b.x-a.x>ImGui::CalcTextSize(label).x+4.0f) dl->AddText(ImVec2(a.x+2.0f,a.y),IM_COL32(0,0,0,255),label);
          if (ImGui::IsMouseHoveringRect(a,b) && ImGui::IsWindowHovered()) {
            ImGui::SetTooltip(_("%s, order %.2X: pattern %.2X"),e->getChannelShortName(c),o,pat);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dv.chan=c;
          }
        }
      }
    }
    ImGui::EndChild();

    // roll: the selected channel's notes on the tick grid. A note runs until the next note,
    // off or release on that channel in play order.
    if (ImGui::BeginChild("DAWRoll",ImVec2(0,0),true,ImGuiWindowFlags_HorizontalScrollbar)) {
      ImDrawList* dl=ImGui::GetWindowDrawList();
      std::vector<DAWNote> notes;
      std::vector<DAWMark> marks;
      DivDAW::rollNotes(e,dv.map,dv.chan,notes,marks);
      short lo=179, hi=0;
      for (const DAWNote& rn: notes) { lo=MIN(lo,rn.note); hi=MAX(hi,rn.note); }
      if (notes.empty()) {
        ImGui::Text(_("%s has no notes."),e->getChannelShortName(dv.chan));
      } else {
        lo=MAX(0,lo-2); hi=MIN(179,hi+2);
        const float noteH=MAX(3.0f*dpiScale,ImGui::GetTextLineHeight()*0.35f);
        ImVec2 origin=ImGui::GetCursorScreenPos();
        float h=noteH*(float)(hi-lo+1);
        ImGui::Dummy(ImVec2(width,h));
        for (short n=lo; n<=hi; n++) {
          float y=origin.y+h-noteH*(float)(n-lo+1);
          if ((n%12)==0) {
            dl->AddLine(ImVec2(origin.x,y+noteH),ImVec2(origin.x+width,y+noteH),gridCol);
            dl->AddText(ImVec2(origin.x,y+noteH-ImGui::GetTextLineHeight()),textCol,noteName(n));
          }
        }
        // row starts, darker at each order start
        float lastX=-1e9f;
        for (int t=0; t<(int)dv.map.size(); t++) {
          if (!dv.map[t].rowStart) continue;
          float x=origin.x+nameW+px*(float)t;
          bool ordStart=(t==dv.orderStart[dv.map[t].order]);
          // skip row lines closer than 4 px to the last one drawn
          if (!ordStart && x-lastX<4.0f*dpiScale) continue;
          lastX=x;
          dl->AddLine(ImVec2(x,origin.y),ImVec2(x,origin.y+h),ordStart?textCol:gridCol,ordStart?1.5f:1.0f);
        }
        for (const DAWNote& rn: notes) {
          float y=origin.y+h-noteH*(float)(rn.note-lo+1);
          ImVec2 a(origin.x+nameW+px*(float)rn.start,y);
          ImVec2 b(origin.x+nameW+px*(float)rn.end,y+noteH);
          dl->AddRectFilled(a,b,clipColor(rn.note),1.0f);
          if (ImGui::IsMouseHoveringRect(a,b) && ImGui::IsWindowHovered()) {
            ImGui::SetTooltip(_("%s at %.2X:%.2X, %d ticks"),noteName(rn.note),rn.order,rn.row,rn.end-rn.start);
            // click: put the pattern cursor on the cell that wrote this note
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
              setOrder(rn.order);
              cursor.xCoarse=dv.chan;
              cursor.xFine=0;
              cursor.y=rn.row;
              cursor.order=rn.order;
              selStart=cursor;
              selEnd=cursor;
              updateScroll(rn.row);
              if (!playing) {
                dv.dragging=true;
                dv.dragFrom=rn;
                dv.resizing=(ImGui::GetMousePos().x>=b.x-4.0f*dpiScale);
              }
            }
          }
        }
        // drag: the note follows the mouse on the tick grid; release writes it back through
        // DivDAW::moveNote, which refuses an occupied cell or a delay the song would ignore
        if (dv.dragging) {
          // relative to where the button went down, so a click without a drag moves nothing
          ImVec2 mp=ImGui::GetMousePos();
          ImVec2 down=ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left];
          const int dTicks=(int)floorf((mp.x-down.x)/px+0.5f);
          int to=dv.dragFrom.start+dTicks;
          int nn=dv.dragFrom.note+(int)floorf((down.y-mp.y)/noteH+0.5f);
          to=CLAMP(to,0,(int)dv.map.size()-1);
          nn=CLAMP(nn,0,179);
          int dur=dv.dragFrom.end-dv.dragFrom.start;
          int newEnd=CLAMP(dv.dragFrom.end+dTicks,dv.dragFrom.start+1,(int)dv.map.size());
          if (dv.resizing) {
            float y=origin.y+h-noteH*(float)(dv.dragFrom.note-lo+1);
            dl->AddRect(ImVec2(origin.x+nameW+px*(float)dv.dragFrom.start,y),ImVec2(origin.x+nameW+px*(float)newEnd,y+noteH),textCol,1.0f,0,2.0f);
            ImGui::SetTooltip(_("%s, %d ticks"),noteName(dv.dragFrom.note),newEnd-dv.dragFrom.start);
          } else {
            float y=origin.y+h-noteH*(float)(nn-lo+1);
            dl->AddRect(ImVec2(origin.x+nameW+px*(float)to,y),ImVec2(origin.x+nameW+px*(float)(to+dur),y+noteH),textCol,1.0f,0,2.0f);
            ImGui::SetTooltip(_("%s at tick %d"),noteName(nn),to);
          }
          if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && dv.resizing) {
            dv.dragging=false;
            if (!playing && newEnd!=dv.dragFrom.end) {
              prepareUndo(GUI_UNDO_PATTERN_EDIT);
              if (DivDAW::setNoteEnd(e,dv.map,dv.chan,dv.dragFrom,newEnd)) {
                makeUndo(GUI_UNDO_PATTERN_EDIT);
                MARK_MODIFIED;
                dv.stale=true;
              } else {
                showError(_("can't end the note there: past the next note, on an occupied cell, or a cut/delay the song would ignore"));
              }
            }
          } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            dv.dragging=false;
            if (!playing && (to!=dv.dragFrom.start || nn!=dv.dragFrom.note)) {
              prepareUndo(GUI_UNDO_PATTERN_EDIT);
              if (DivDAW::moveNote(e,dv.map,dv.chan,dv.dragFrom,to,(short)nn)) {
                makeUndo(GUI_UNDO_PATTERN_EDIT);
                MARK_MODIFIED;
                dv.stale=true;
              } else {
                showError(_("can't move the note there: the cell holds a note, the delay would be ignored, or no effect column is free"));
              }
            }
          }
        }

        // per-channel markers along the bottom: 0Cxx retrigger, 90xx-92xx sample offset
        for (const DAWMark& m: marks) {
          float x=origin.x+nameW+px*(float)m.tick;
          dl->AddTriangleFilled(ImVec2(x,origin.y+h-6.0f*dpiScale),ImVec2(x-3.0f*dpiScale,origin.y+h),ImVec2(x+3.0f*dpiScale,origin.y+h),textCol);
          if (ImGui::IsMouseHoveringRect(ImVec2(x-4.0f*dpiScale,origin.y+h-7.0f*dpiScale),ImVec2(x+4.0f*dpiScale,origin.y+h)) && ImGui::IsWindowHovered()) {
            ImGui::SetTooltip("%.2X%.2X",m.fx,m.val);
          }
        }

        // automation lanes: what playback wrote to this channel's voice, tick by tick
        if (dv.curveChan!=dv.chan && !playing) {
          unsigned char ord=e->getOrder();
          DivDAW::forward(e,dv.chan,0,0,(int)dv.map.size(),dv.curve);
          e->setOrder(ord);
          dv.curveChan=dv.chan;
        }
        if (dv.curveChan==dv.chan) {
          const float laneHt=ImGui::GetTextLineHeight()*2.5f;
          // lane 0: pitch register; lane 1: volume, (L+R)/2 of fixed-mode values (bit 15 clear),
          // sweep-mode writes left as gaps
          auto vol=[&](int t) {
            int l=dv.curve.volL[t], r=dv.curve.volR[t];
            if (l<0 || r<0 || (l&0x8000) || (r&0x8000)) return -1;
            l&=0x7fff; r&=0x7fff;
            if (l&0x4000) l=0x8000-l;
            if (r&0x4000) r=0x8000-r;
            return (l+r)/2;
          };
          for (int lane=0; lane<2; lane++) {
            int vmin=0x7fffffff, vmax=-1;
            for (int t=0; t<dv.curve.ticks(); t++) {
              int v=lane?vol(t):dv.curve.pitch[t];
              if (v<0) continue;
              vmin=MIN(vmin,v); vmax=MAX(vmax,v);
            }
            ImVec2 lo=ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(width,laneHt));
            dl->AddRect(ImVec2(lo.x+nameW,lo.y),ImVec2(lo.x+width,lo.y+laneHt),gridCol);
            dl->AddText(lo,textCol,lane?_("volume"):_("pitch"));
            if (vmax<0) continue;
            if (vmax==vmin) vmax=vmin+1;
            float prevX=0, prevY=0;
            bool have=false;
            for (int t=0; t<dv.curve.ticks(); t++) {
              int v=lane?vol(t):dv.curve.pitch[t];
              if (v<0) { have=false; continue; }
              float x=lo.x+nameW+px*(float)t;
              float y=lo.y+laneHt-1.0f-(laneHt-2.0f)*(float)(v-vmin)/(float)(vmax-vmin);
              // steps: hold the previous value until this tick, then move
              if (have) {
                dl->AddLine(ImVec2(prevX,prevY),ImVec2(x,prevY),textCol);
                if (y!=prevY) dl->AddLine(ImVec2(x,prevY),ImVec2(x,y),textCol);
              }
              prevX=x; prevY=y; have=true;
            }
            if (ImGui::IsMouseHoveringRect(ImVec2(lo.x+nameW,lo.y),ImVec2(lo.x+width,lo.y+laneHt)) && ImGui::IsWindowHovered()) {
              int t=(int)((ImGui::GetMousePos().x-lo.x-nameW)/px);
              if (t>=0 && t<dv.curve.ticks() && t<(int)dv.map.size()) {
                int v=lane?vol(t):dv.curve.pitch[t];
                if (v>=0) ImGui::SetTooltip(_("%.2X:%.2X tick %d: %.4X"),dv.map[t].order,dv.map[t].row,t,v);
              }
            }
          }
        }
      }
    }
    ImGui::EndChild();
  }
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) curWindow=GUI_WINDOW_DAW_VIEW;
  ImGui::End();
}
