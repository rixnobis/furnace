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

#include "insEditCommon.h"
#include "../intConst.h"
#include "../../engine/platform/sound/ps1spu/bridge.h"
#include "imgui_internal.h"

// the platform's fixed volume register maximum (PS1_VOL_MAX in platform/ps1.cpp)
#define PS1_GUI_VOL_MAX 0x3fff

#define PS1_RATE_TOOLTIP \
  if (ImGui::IsItemHovered()) { \
    ImGui::SetTooltip("%s",_("hardware register value: lower = faster")); \
  }

// the envelope graph, drawn the way drawFMEnv draws an FM operator: the release as a shaded
// shape behind, the curve on top, sustain level guide lines. the curve itself is run through
// the SPU core's own envelope code, so its shape cannot disagree with playback. each phase gets
// a width that grows with the log of its duration, so a 1 ms attack and a 5 s sustain are both
// readable; within a phase the time scale is linear. cached per register pair.
struct PS1EnvGraph {
  std::vector<unsigned short> held, rel;
  size_t aEnd, dEnd, sEnd;
  // sMoving: still changing at the end of its 6 s window; rState: 0 reaches silence,
  // 1 still falling after 6 s, 2 never moves
  bool sMoving;
  int rState;
  unsigned short slLevel;
};

static float ps1EnvWidth(size_t samples) {
  // 0 ms -> 0, 6 s -> 1
  float ms=1000.0f*(float)samples/(float)PS1SPUBridge::RATE;
  return MIN(1.0f,log1pf(ms/2.0f)/log1pf(3000.0f));
}

static void drawPS1Env(unsigned short a1, unsigned short a2, const ImVec2& size, ImU32 color, ImU32 colorR, ImU32 colorS, float thick) {
  static unsigned short cA1=0xffff, cA2=0xffff;
  static PS1EnvGraph g;
  const size_t rate=PS1SPUBridge::RATE;
  if (a1!=cA1 || a2!=cA2) {
    cA1=a1; cA2=a2;
    // each phase is watched for up to 6 s of its own, so a slow attack does not eat the
    // decay's window: run the held envelope once per phase, each run 6 s past the last end
    const size_t win=rate*6;
    g.held.resize(win);
    PS1SPUBridge::envelope(a1,a2,g.held.size(),g.held.data(),g.held.size());
    g.aEnd=0;
    while (g.aEnd<g.held.size() && g.held[g.aEnd]<0x7fff) g.aEnd++;
    // the sustain level the decay heads for ((SL+1)*0x800, so SL 15 means no decay)
    g.slLevel=(unsigned short)MIN(0x7fff,((a1&15)+1)*0x800);
    g.held.resize(g.aEnd+win);
    PS1SPUBridge::envelope(a1,a2,g.held.size(),g.held.data(),g.held.size());
    g.dEnd=g.aEnd;
    while (g.dEnd<g.held.size() && g.held[g.dEnd]>g.slLevel) g.dEnd++;
    g.held.resize(MIN(g.dEnd,g.aEnd+win)+win);
    PS1SPUBridge::envelope(a1,a2,g.held.size(),g.held.data(),g.held.size());
    size_t n=g.held.size();
    size_t sFrom=MIN(g.dEnd,n-1);
    // the sustain ends at its terminal level (0 decreasing, full increasing). a level that
    // never changes holds; one still short of its terminal level after 6 s keeps moving (a
    // slow linear rate can sit on one value for hundreds of samples)
    unsigned short term=(a2&0x4000)?0:0x7fff;
    g.sEnd=sFrom;
    while (g.sEnd<n && g.held[g.sEnd]!=term) g.sEnd++;
    bool sChanges=false;
    for (size_t i=sFrom+1; i<n; i++) {
      if (g.held[i]!=g.held[sFrom]) { sChanges=true; break; }
    }
    if (g.sEnd>=n) {
      g.sMoving=sChanges;
      g.sEnd=sChanges?n-1:sFrom;
    } else {
      g.sMoving=false;
    }
    // release from full level: key off on the sample after the attack peak, so the peak step
    // runs and the release starts from it
    size_t pk=MIN(g.aEnd,n-1);
    std::vector<unsigned short> r(pk+1+win);
    PS1SPUBridge::envelope(a1,a2,pk+1,r.data(),r.size());
    size_t rEnd=pk;
    while (rEnd<r.size() && r[rEnd]>0) rEnd++;
    if (rEnd<r.size()) {
      g.rState=0;
    } else {
      g.rState=2;
      for (size_t i=pk+1; i<r.size(); i++) {
        if (r[i]!=r[pk]) { g.rState=1; break; }
      }
    }
    g.rel.assign(r.begin()+pk,r.begin()+MIN(r.size(),rEnd+1));
  }

  ImDrawList* dl=ImGui::GetWindowDrawList();
  ImGuiWindow* window=ImGui::GetCurrentWindow();
  ImGuiStyle& style=ImGui::GetStyle();
  ImVec2 minArea=window->DC.CursorPos;
  ImRect rect=ImRect(minArea,ImVec2(minArea.x+size.x,minArea.y+size.y));
  ImGui::ItemSize(size,style.FramePadding.y);
  if (!ImGui::ItemAdd(rect,ImGui::GetID("ps1Env"))) return;
  ImGui::RenderFrame(rect.Min,rect.Max,ImGui::GetColorU32(ImGuiCol_FrameBg),true,style.FrameRounding);

  auto yOf=[&](unsigned short v)->float {
    return rect.Max.y-(size.y-1.0f)*(float)v/32767.0f;
  };

  // release: shaded, from full level at the left edge to silence, behind everything
  float wR=MAX(1.0f,ps1EnvWidth(g.rel.size())*size.x);
  if (!g.rel.empty()) {
    int cols=MAX(1,(int)wR);
    for (int x=0; x<cols; x++) {
      size_t i0=(size_t)x*(g.rel.size()-1)/cols, i1=(size_t)(x+1)*(g.rel.size()-1)/cols;
      float x0=rect.Min.x+wR*x/cols, x1=rect.Min.x+wR*(x+1)/cols;
      dl->AddQuadFilled(ImVec2(x0,yOf(g.rel[i0])),ImVec2(x1,yOf(g.rel[i1])),ImVec2(x1,rect.Max.y),ImVec2(x0,rect.Max.y),colorS);
    }
  }

  // phase boundaries in x: attack, decay and sustain each get up to a third of the width
  float third=size.x/3.0f;
  float xA=rect.Min.x+ps1EnvWidth(g.aEnd)*third;
  float xD=xA+ps1EnvWidth(g.dEnd-MIN(g.dEnd,g.aEnd))*third;
  float xS=g.sMoving?rect.Max.x:(xD+ps1EnvWidth(g.sEnd-MIN(g.sEnd,g.dEnd))*third);

  // sustain level guides, where a decay to the sustain level exists
  if (g.dEnd>g.aEnd && g.dEnd<g.held.size()) {
    float ySL=yOf(g.slLevel);
    addAALine(dl,ImVec2(xD,ySL),ImVec2(rect.Max.x,ySL),colorR);
    addAALine(dl,ImVec2(xD,ySL),ImVec2(xD,rect.Max.y),colorR);
  }

  // the curve, segment by segment, linear in time inside each segment
  ImVec2 prev=ImVec2(rect.Min.x,yOf(g.held.empty()?0:g.held[0]));
  auto segment=[&](size_t from, size_t to, float xFrom, float xTo) {
    if (to<=from || xTo<=xFrom) return;
    int cols=MAX(1,(int)(xTo-xFrom));
    for (int x=1; x<=cols; x++) {
      size_t i=from+(size_t)((double)(to-from)*x/cols);
      if (i>=g.held.size()) i=g.held.size()-1;
      ImVec2 pt=ImVec2(xFrom+(xTo-xFrom)*x/cols,yOf(g.held[i]));
      addAALine(dl,prev,pt,color,thick);
      prev=pt;
    }
  };
  size_t n=g.held.size();
  segment(0,MIN(g.aEnd,n-1),rect.Min.x,xA);
  segment(MIN(g.aEnd,n-1),MIN(g.dEnd,n-1),xA,xD);
  segment(MIN(g.dEnd,n-1),MIN(g.sEnd,n-1),xD,xS);
  // settled: the level holds to the right edge
  if (!g.sMoving && xS<rect.Max.x) addAALine(dl,prev,ImVec2(rect.Max.x,prev.y),color,thick);

  if (ImGui::IsItemHovered()) {
    auto ms=[&](size_t samples)->float { return 1000.0f*(float)samples/(float)rate; };
    String sus=g.sMoving?String(_("still moving after 6 s")):(g.sEnd==MIN(g.dEnd,n-1) && g.held[g.sEnd]!=((a2&0x4000)?0:0x7fff))?String(_("holds")):fmt::sprintf(_("%.0f ms"),ms(g.sEnd-MIN(g.sEnd,g.dEnd)));
    String rls=(g.rState==2)?String(_("holds")):(g.rState==1)?String(_("still falling after 6 s")):fmt::sprintf(_("%.1f ms"),ms(g.rel.size()?g.rel.size()-1:0));
    ImGui::SetTooltip(_("attack %.1f ms, decay %.0f ms, sustain %s, release %s\n(at 44.1 kHz; widths grow with the log of each phase's length)"),
      ms(MIN(g.aEnd,n)),ms(g.dEnd-MIN(g.dEnd,g.aEnd)),sus.c_str(),rls.c_str());
  }
}

// the volume sweep curve of one side, run through the SPU core's voice volume code: the fixed
// start level, then the sweep word, until the level stops moving (at most 4 s). shown as the
// magnitude (a negative phase only flips the sign). cached per side and register pair.
static void drawPS1Sweep(int side, unsigned short startRaw, unsigned short word, const ImVec2& size, ImU32 color, ImU32 colorS, float thick) {
  static unsigned int cKey[2]={0xffffffff,0xffffffff};
  static std::vector<unsigned short> lv[2];
  const size_t rate=PS1SPUBridge::RATE;
  unsigned int key=((unsigned int)startRaw<<16)|word;
  if (key!=cKey[side]) {
    cKey[side]=key;
    std::vector<short> raw(rate*4);
    PS1SPUBridge::sweep(startRaw,word,raw.size(),raw.data());
    size_t settle=0;
    for (size_t i=raw.size(); i>1; i--) {
      if (raw[i-1]!=raw[i-2]) { settle=i; break; }
    }
    lv[side].resize(MIN(raw.size(),MAX(rate/10,settle+settle/8+rate/20)));
    for (size_t i=0; i<lv[side].size(); i++) lv[side][i]=(unsigned short)MIN(0x7fff,abs((int)raw[i]));
  }
  char id[16];
  snprintf(id,sizeof(id),"ps1Sweep%d",side);
  ImDrawList* dl=ImGui::GetWindowDrawList();
  ImGuiWindow* window=ImGui::GetCurrentWindow();
  ImGuiStyle& style=ImGui::GetStyle();
  ImVec2 minArea=window->DC.CursorPos;
  ImRect rect=ImRect(minArea,ImVec2(minArea.x+size.x,minArea.y+size.y));
  ImGui::ItemSize(size,style.FramePadding.y);
  if (!ImGui::ItemAdd(rect,ImGui::GetID(id))) return;
  ImGui::RenderFrame(rect.Min,rect.Max,ImGui::GetColorU32(ImGuiCol_FrameBg),true,style.FrameRounding);
  const std::vector<unsigned short>& v=lv[side];
  if (v.empty()) return;
  // a level of 0 sits one pixel above the frame edge so it stays visible
  auto yOf=[&](unsigned short l)->float {
    return rect.Max.y-1.0f-(size.y-2.0f)*(float)l/32767.0f;
  };
  int w=MAX(2,(int)size.x);
  ImVec2 prev;
  for (int x=0; x<w; x++) {
    size_t i=(size_t)x*(v.size()-1)/(w-1);
    ImVec2 pt=ImVec2(rect.Min.x+x,yOf(v[i]));
    if (x>0) {
      dl->AddQuadFilled(prev,pt,ImVec2(pt.x,rect.Max.y),ImVec2(prev.x,rect.Max.y),colorS);
      addAALine(dl,prev,pt,color,thick);
    }
    prev=pt;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(_("level %.0f%% to %.0f%% over %.2f s"),100.0f*v.front()/32767.0f,100.0f*v.back()/32767.0f,(float)v.size()/rate);
  }
}

// Special macro bits, SNES order (PS1_SPECIAL_* in instrument.h).
static const char* ps1ModeBits[4]={
  _N("noise"),
  _N("reverb"),
  _N("pitch mod"),
  NULL
};

// the noise clock is shared by all 24 voices: the last value written in a tick wins.
static void macroHoverPS1Noise(int id, float val, void* u) {
  int v=(int)val;
  ImGui::SetTooltip(_("%d: %d (shift %d, step %d)\nthe noise clock is shared by all voices: the last voice to set it wins"),id,v,v>>2,v&3);
}

// Sweep L/R macro value (bit 9 set, bit 8 exponential, bit 7 decrease, bits 0-6 rate)
static void macroHoverPS1Sweep(int id, float val, void* u) {
  int v=(int)val;
  if (v==0) {
    ImGui::SetTooltip(_("%d: no sweep change"),id);
  } else if (!(v&512)) {
    ImGui::SetTooltip(_("%d: ignored (bit 9 must be set, value 512 or more)"),id);
  } else {
    ImGui::SetTooltip(_("%d: sweep %s, %s, rate %d (shift %d, step %d)\nfrom the current level"),id,(v&128)?_("decrease"):_("increase"),(v&256)?_("exponential"):_("linear"),v&127,(v&127)>>2,v&3);
  }
}

void FurnaceGUI::insEditPS1(DivInstrument* ins) {
  std::vector<FurnaceGUIMacroDesc> macroList;

  insTabSample(ins);

  if (ImGui::BeginTabItem("PlayStation")) {
    ImVec2 sliderSize=ImVec2(20.0f*dpiScale,128.0*dpiScale);
    P(ImGui::Checkbox(_("Use envelope"),&ins->ps1.useEnv));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s",_("off: the hardware envelope goes to full and holds, volume comes from the volume macro, and a macro release keeps the voice on"));
    }
    if (ins->ps1.useEnv && ImGui::BeginTable("PS1EnvParams",6,ImGuiTableFlags_NoHostExtendX)) {
      ImGui::TableSetupColumn("c0",ImGuiTableColumnFlags_WidthFixed,sliderSize.x);
      ImGui::TableSetupColumn("c1",ImGuiTableColumnFlags_WidthFixed,sliderSize.x);
      ImGui::TableSetupColumn("c2",ImGuiTableColumnFlags_WidthFixed,sliderSize.x);
      ImGui::TableSetupColumn("c3",ImGuiTableColumnFlags_WidthFixed,sliderSize.x);
      ImGui::TableSetupColumn("c4",ImGuiTableColumnFlags_WidthFixed,sliderSize.x);
      ImGui::TableSetupColumn("c5",ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      CENTER_TEXT("A");
      ImGui::TextUnformatted("A");
      ImGui::TableNextColumn();
      CENTER_TEXT("D");
      ImGui::TextUnformatted("D");
      ImGui::TableNextColumn();
      CENTER_TEXT("SL");
      ImGui::TextUnformatted("SL");
      ImGui::TableNextColumn();
      CENTER_TEXT("SR");
      ImGui::TextUnformatted("SR");
      ImGui::TableNextColumn();
      CENTER_TEXT("R");
      ImGui::TextUnformatted("R");
      ImGui::TableNextColumn();
      CENTER_TEXT(_("Envelope"));
      ImGui::TextUnformatted(_("Envelope"));

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      P(CWVSliderScalar("##Attack",sliderSize,ImGuiDataType_U8,&ins->ps1.ar,&_ZERO,&_ONE_HUNDRED_TWENTY_SEVEN)); rightClickable
      PS1_RATE_TOOLTIP
      ImGui::TableNextColumn();
      P(CWVSliderScalar("##Decay",sliderSize,ImGuiDataType_U8,&ins->ps1.dr,&_ZERO,&_FIFTEEN)); rightClickable
      PS1_RATE_TOOLTIP
      ImGui::TableNextColumn();
      P(CWVSliderScalar("##SusLevel",sliderSize,ImGuiDataType_U8,&ins->ps1.sl,&_ZERO,&_FIFTEEN)); rightClickable
      ImGui::TableNextColumn();
      P(CWVSliderScalar("##SusRate",sliderSize,ImGuiDataType_U8,&ins->ps1.sr,&_ZERO,&_ONE_HUNDRED_TWENTY_SEVEN)); rightClickable
      PS1_RATE_TOOLTIP
      ImGui::TableNextColumn();
      P(CWVSliderScalar("##Release",sliderSize,ImGuiDataType_U8,&ins->ps1.rr,&_ZERO,&_THIRTY_ONE)); rightClickable
      PS1_RATE_TOOLTIP
      ImGui::TableNextColumn();
      drawPS1Env(ins->ps1.getADSR1(),ins->ps1.getADSR2(),ImVec2(MAX(160.0f*dpiScale,ImGui::GetContentRegionAvail().x),sliderSize.y),ImGui::GetColorU32(uiColors[GUI_COLOR_FM_ENVELOPE]),ImGui::GetColorU32(uiColors[GUI_COLOR_FM_ENVELOPE_RELEASE]),ImGui::GetColorU32(uiColors[GUI_COLOR_FM_ENVELOPE_SUS_GUIDE]),dpiScale);

      ImGui::EndTable();
    }

    if (ins->ps1.useEnv) {
      P(ImGui::Checkbox(_("Exponential attack"),&ins->ps1.arExp));
      ImGui::Text(_("Sustain direction:"));
      ImGui::SameLine();
      if (ImGui::RadioButton(_("Increase"),!ins->ps1.srDec)) { PARAMETER
        ins->ps1.srDec=false;
      }
      ImGui::SameLine();
      if (ImGui::RadioButton(_("Decrease"),ins->ps1.srDec)) { PARAMETER
        ins->ps1.srDec=true;
      }
      P(ImGui::Checkbox(_("Exponential sustain"),&ins->ps1.srExp));
      P(ImGui::Checkbox(_("Exponential release"),&ins->ps1.rrExp));
    }


    ImGui::Text("ADSR: %.4X %.4X",ins->ps1.getHwADSR1(),ins->ps1.getHwADSR2());

    ImGui::Separator();
    // Sweep L and R side by side; their settings stay in place, greyed out while the sweep is off
    if (ImGui::BeginTable("PS1Sweep",2,ImGuiTableFlags_SizingStretchSame)) {
      ImGui::TableNextRow();
      for (int side=0; side<2; side++) {
        ImGui::TableNextColumn();
        bool& on=side?ins->ps1.sweepR:ins->ps1.sweepL;
        bool& ex=side?ins->ps1.sweepExpR:ins->ps1.sweepExpL;
        bool& dec=side?ins->ps1.sweepDecR:ins->ps1.sweepDecL;
        bool& neg=side?ins->ps1.sweepNegR:ins->ps1.sweepNegL;
        unsigned char& rate=side?ins->ps1.sweepRateR:ins->ps1.sweepRateL;
        unsigned char& start=side?ins->ps1.sweepStartR:ins->ps1.sweepStartL;
        ImGui::PushID(side);
        P(ImGui::Checkbox(side?_("Sweep R"):_("Sweep L"),&on));
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s",_("the hardware volume sweep: at key on the volume is set to Start, then it moves by itself"));
        }
        ImGui::BeginDisabled(!on);
        if (ImGui::RadioButton(_("Linear"),!ex)) { PARAMETER
          ex=false;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton(_("Exponential"),ex)) { PARAMETER
          ex=true;
        }
        if (ImGui::RadioButton(_("Increase"),!dec)) { PARAMETER
          dec=false;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton(_("Decrease"),dec)) { PARAMETER
          dec=true;
        }
        P(ImGui::Checkbox(_("Phase invert"),&neg));
        P(CWSliderScalar(_("Rate"),ImGuiDataType_U8,&rate,&_ZERO,&_ONE_HUNDRED_TWENTY_SEVEN)); rightClickable
        PS1_RATE_TOOLTIP
        P(CWSliderScalar(_("Start"),ImGuiDataType_U8,&start,&_ZERO,&_ONE_HUNDRED_TWENTY_SEVEN)); rightClickable
        // the fixed level the platform writes at full channel volume and centre pan
        unsigned short startRaw=(unsigned short)(((int)start*PS1_GUI_VOL_MAX)/127);
        drawPS1Sweep(side,startRaw,ins->ps1.getSweepWord(side),ImVec2(MAX(80.0f*dpiScale,ImGui::GetContentRegionAvail().x),64.0f*dpiScale),ImGui::GetColorU32(uiColors[GUI_COLOR_FM_ENVELOPE]),ImGui::GetColorU32(uiColors[GUI_COLOR_FM_ENVELOPE_SUS_GUIDE]),dpiScale);
        ImGui::EndDisabled();
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    ImGui::EndTabItem();
  }

  if (ImGui::BeginTabItem(_("Macros"))) {
    macroList.push_back(FurnaceGUIMacroDesc(_("Volume"),&ins->std.volMacro,0,127,160,uiColors[GUI_COLOR_MACRO_VOLUME]));
    macroList.push_back(FurnaceGUIMacroDesc(_("Arpeggio"),&ins->std.arpMacro,-120,120,160,uiColors[GUI_COLOR_MACRO_PITCH],true,NULL,macroHoverNote,false,NULL,true,ins->std.arpMacro.val));
    macroList.push_back(FurnaceGUIMacroDesc(_("Pitch"),&ins->std.pitchMacro,-2048,2047,160,uiColors[GUI_COLOR_MACRO_PITCH],true,macroRelativeMode));
    macroList.push_back(FurnaceGUIMacroDesc(_("Noise Freq"),&ins->std.dutyMacro,0,63,160,uiColors[GUI_COLOR_MACRO_NOISE],false,NULL,macroHoverPS1Noise));
    macroList.push_back(FurnaceGUIMacroDesc(_("Special"),&ins->std.ex1Macro,0,3,64,uiColors[GUI_COLOR_MACRO_OTHER],false,NULL,NULL,true,ps1ModeBits));

    macroList.push_back(FurnaceGUIMacroDesc(_("Sweep L"),&ins->std.ex2Macro,0,1023,160,uiColors[GUI_COLOR_MACRO_OTHER],false,NULL,macroHoverPS1Sweep));
    macroList.push_back(FurnaceGUIMacroDesc(_("Sweep R"),&ins->std.ex3Macro,0,1023,160,uiColors[GUI_COLOR_MACRO_OTHER],false,NULL,macroHoverPS1Sweep));

    drawMacros(macroList,macroEditStateMacros,ins);
    ImGui::EndTabItem();
  }
}
