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

namespace {
  struct DAWViewState {
    std::vector<DAWTick> map;
    // first tick of each order as played, -1 = not reached
    std::vector<int> orderStart, orderEnd;
    DivSubSong* builtFor=NULL;
    int builtOrders=-1;
    // 0 = fit the whole song to the window on the next frame
    float pxPerTick=0.0f;
    int chan=0;
    bool stale=true;
  };
  DAWViewState dv;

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
    bool playing=e->isPlaying();
    if (dv.stale && !playing) {
      // tickMap plays the song from the top without audio; put the position back afterwards
      unsigned char ord=e->getOrder();
      DivDAW::tickMap(e,1<<22,dv.map);
      e->setOrder(ord);
      int n=e->curSubSong->ordersLen;
      dv.orderStart.assign(n,-1);
      dv.orderEnd.assign(n,-1);
      for (int t=0; t<(int)dv.map.size(); t++) {
        int o=dv.map[t].order;
        if (o<0 || o>=n) continue;
        if (dv.orderStart[o]<0) dv.orderStart[o]=t;
        dv.orderEnd[o]=t+1;
      }
      dv.builtFor=e->curSubSong;
      dv.builtOrders=n;
      dv.stale=false;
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
      ImGui::Dummy(ImVec2(width,laneH*(float)chans));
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
      struct RollNote { int start, end; short note; };
      std::vector<RollNote> notes;
      short lo=179, hi=0;
      int open=-1;
      for (int t=0; t<(int)dv.map.size(); t++) {
        const DAWTick& k=dv.map[t];
        if (!k.rowStart) continue;
        DivPattern* p=e->curPat[dv.chan].getPattern(e->curOrders->ord[dv.chan][k.order],false);
        short n=p->newData[k.row][DIV_PAT_NOTE];
        if (n<0 || n==DIV_NOTE_NULL_PAT || n==DIV_MACRO_REL) continue;
        if (open>=0) { notes[open].end=t; open=-1; }
        if (n<180) {
          notes.push_back({t,(int)dv.map.size(),n});
          open=(int)notes.size()-1;
          lo=MIN(lo,n);
          hi=MAX(hi,n);
        }
      }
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
        for (const RollNote& rn: notes) {
          float y=origin.y+h-noteH*(float)(rn.note-lo+1);
          ImVec2 a(origin.x+nameW+px*(float)rn.start,y);
          ImVec2 b(origin.x+nameW+px*(float)rn.end,y+noteH);
          dl->AddRectFilled(a,b,clipColor(rn.note),1.0f);
          if (ImGui::IsMouseHoveringRect(a,b) && ImGui::IsWindowHovered()) {
            const DAWTick& k=dv.map[rn.start];
            ImGui::SetTooltip(_("%s at %.2X:%.2X, %d ticks"),noteName(rn.note),k.order,k.row,rn.end-rn.start);
          }
        }
      }
    }
    ImGui::EndChild();
  }
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) curWindow=GUI_WINDOW_DAW_VIEW;
  ImGui::End();
}
