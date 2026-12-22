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
// shape behind, the curve on top, sustain level guide lines. every level and every phase length
// comes from the SPU core's own envelope code (PS1SPUBridge::envelopePhases), so neither can
// disagree with playback. each phase is drawn whole, in a width that grows with the log of its
// duration; within a phase the time scale is linear. phases are counted for up to a minute (the
// slowest envelope costs ~40 ms per phase to count): one still moving then gets an arrow at its
// end and reads "> 1:00". cached per register pair.
#define PS1_ENV_LIMIT_S 60
// levels kept per phase, spread over the whole phase
#define PS1_ENV_KEEP 4096
struct PS1EnvGraph {
  std::vector<unsigned short> lvl[4];
  PS1SPUBridge::EnvPhase ph[4];
  unsigned short slLevel;
};

static float ps1EnvWidth(size_t samples) {
  // 0 ms -> 0, 60 s -> 1
  float ms=1000.0f*(float)samples/(float)PS1SPUBridge::RATE;
  return MIN(1.0f,log1pf(ms/2.0f)/log1pf(30000.0f));
}

static String ps1EnvTime(size_t samples) {
  float s=(float)samples/(float)PS1SPUBridge::RATE;
  if (s<0.001f) return fmt::sprintf(_("%.2f ms"),s*1000.0f);
  if (s<0.01f) return fmt::sprintf(_("%.1f ms"),s*1000.0f);
  if (s<1.0f) return fmt::sprintf(_("%.0f ms"),s*1000.0f);
  if (s<60.0f) return fmt::sprintf(_("%.2f s"),s);
  int t=(int)s;
  return fmt::sprintf("%d:%.2d",t/60,t%60);
}

// a phase's length as printed: its time, "> limit" if still moving when counting stopped,
// "holds" if it never moves, "-" if an earlier phase never ended
static String ps1EnvLength(const PS1SPUBridge::EnvPhase& p) {
  if (!p.reached) return "-";
  if (p.ends) return ps1EnvTime(p.len);
  if (!p.moves) return _("holds");
  return String("> ")+ps1EnvTime(p.len);
}

static void drawPS1Env(unsigned short a1, unsigned short a2, const ImVec2& size, ImU32 color, ImU32 colorR, ImU32 colorS, float thick) {
  static unsigned short cA1=0xffff, cA2=0xffff;
  static PS1EnvGraph g;
  const size_t rate=PS1SPUBridge::RATE;
  if (a1!=cA1 || a2!=cA2) {
    cA1=a1; cA2=a2;
    unsigned short* lv[4];
    for (int p=0; p<4; p++) {
      g.lvl[p].resize(PS1_ENV_KEEP);
      lv[p]=g.lvl[p].data();
    }
    PS1SPUBridge::envelopePhases(a1,a2,rate*PS1_ENV_LIMIT_S,PS1_ENV_KEEP,lv,g.ph);
    // the sustain level the decay heads for ((SL+1)*0x800, so SL 15 means no decay)
    g.slLevel=(unsigned short)MIN(0x7fff,((a1&15)+1)*0x800);
  }
  const PS1SPUBridge::EnvPhase* ph=g.ph;
  // samples of a phase on the graph, whether it is still moving where counting stopped, and its
  // level t (0..1) of the way through
  auto shown=[&](int p)->size_t { return ph[p].reached?ph[p].len:0; };
  auto cut=[&](int p)->bool { return ph[p].reached && ph[p].moves && !ph[p].ends; };
  auto levelAt=[&](int p, double t)->unsigned short {
    const PS1SPUBridge::EnvPhase& o=ph[p];
    if (o.kept==0 || t>=1.0) return o.last;
    size_t j=(size_t)(t*(double)(o.len-1))/o.stride;
    return g.lvl[p][MIN(j,o.kept-1)];
  };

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
  // the mark at the end of a phase cut short: an arrow pointing on in time, and the phase's full
  // length beside it, inside the frame
  auto markCut=[&](int p, ImVec2 at, ImU32 c) {
    float a=4.0f*thick;
    at.x=MIN(at.x,rect.Max.x-a*0.5f);
    dl->AddTriangleFilled(ImVec2(at.x-a,at.y-a),ImVec2(at.x-a,at.y+a),ImVec2(at.x+a*0.5f,at.y),c);
    String t=ps1EnvLength(ph[p]);
    ImVec2 ts=ImGui::CalcTextSize(t.c_str());
    ImVec2 tp=ImVec2(at.x-a-2.0f*thick-ts.x,at.y-a-ts.y);
    if (tp.y<rect.Min.y) tp.y=at.y+a;
    if (tp.x<rect.Min.x) tp.x=rect.Min.x+2.0f*thick;
    if (tp.y+ts.y>rect.Max.y) tp.y=rect.Max.y-ts.y;
    dl->AddText(tp,c,t.c_str());
  };

  // release: shaded, from full level at the left edge, behind everything
  size_t nR=shown(3);
  float wR=MAX(1.0f,ps1EnvWidth(nR)*size.x);
  if (nR>0) {
    int cols=MAX(1,(int)wR);
    auto rAt=[&](int x)->unsigned short { return x==0?0x7fff:levelAt(3,(double)x/cols); };
    for (int x=0; x<cols; x++) {
      float x0=rect.Min.x+wR*x/cols, x1=rect.Min.x+wR*(x+1)/cols;
      dl->AddQuadFilled(ImVec2(x0,yOf(rAt(x))),ImVec2(x1,yOf(rAt(x+1))),ImVec2(x1,rect.Max.y),ImVec2(x0,rect.Max.y),colorS);
    }
  }

  // phase boundaries in x: attack, decay and sustain each get up to a third of the width; a
  // sustain still moving after a minute runs to the right edge
  float third=size.x/3.0f;
  float xA=rect.Min.x+ps1EnvWidth(shown(0))*third;
  float xD=xA+ps1EnvWidth(shown(1))*third;
  float xS=cut(2)?rect.Max.x:(xD+ps1EnvWidth(shown(2))*third);

  // sustain level guides, where a decay to the sustain level exists
  if (ph[1].reached && ph[1].ends) {
    float ySL=yOf(g.slLevel);
    addAALine(dl,ImVec2(xD,ySL),ImVec2(rect.Max.x,ySL),colorR);
    addAALine(dl,ImVec2(xD,ySL),ImVec2(xD,rect.Max.y),colorR);
  }

  // the curve, phase by phase, linear in time inside each phase. after a cut phase the next one
  // starts where it really starts, not joined to the cut
  ImVec2 prev=ImVec2(rect.Min.x,yOf(0));
  bool joined=true;
  auto segment=[&](int p, float xFrom, float xTo) {
    size_t n=shown(p);
    if (n==0) return;
    ImVec2 start=ImVec2(xFrom,yOf(levelAt(p,0.0)));
    if (joined) addAALine(dl,prev,start,color,thick);
    prev=start;
    int cols=MAX(1,(int)(xTo-xFrom));
    for (int x=1; x<=cols; x++) {
      ImVec2 pt=ImVec2(xFrom+(xTo-xFrom)*x/cols,yOf(levelAt(p,(double)x/cols)));
      addAALine(dl,prev,pt,color,thick);
      prev=pt;
    }
    joined=!cut(p);
  };
  segment(0,rect.Min.x,xA);
  ImVec2 cutA=prev;
  segment(1,xA,xD);
  ImVec2 cutD=prev;
  segment(2,xD,xS);
  // settled or holding: the level carries on to the right edge
  if (ph[2].reached && !cut(2) && xS<rect.Max.x) addAALine(dl,prev,ImVec2(rect.Max.x,prev.y),color,thick);
  if (cut(0)) markCut(0,cutA,color);
  if (cut(1)) markCut(1,cutD,color);
  if (cut(2)) markCut(2,prev,color);
  if (cut(3)) markCut(3,ImVec2(rect.Min.x+wR,yOf(ph[3].last)),colorR);

  String lA=ps1EnvLength(ph[0]), lD=ps1EnvLength(ph[1]), lS=ps1EnvLength(ph[2]), lR=ps1EnvLength(ph[3]);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(_("attack %s, decay %s, sustain %s, release %s\n(at 44.1 kHz; widths grow with the log of each phase's length)"),
      lA.c_str(),lD.c_str(),lS.c_str(),lR.c_str());
  }
  ImGui::Text(_("A %s, D %s, S %s, R %s"),lA.c_str(),lD.c_str(),lS.c_str(),lR.c_str());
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
    // the register words sit on the same line, at the right
    String adsrWord=fmt::sprintf("ADSR: %.4X %.4X",(int)ins->ps1.getHwADSR1(),(int)ins->ps1.getHwADSR2());
    sameLineMaybe(ImGui::CalcTextSize(adsrWord.c_str()).x);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+MAX(0.0f,ImGui::GetContentRegionAvail().x-ImGui::CalcTextSize(adsrWord.c_str()).x));
    ImGui::TextUnformatted(adsrWord.c_str());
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
      // one line where the window is wide enough
      auto widgetWidth=[](const char* label) {
        return ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x+ImGui::CalcTextSize(label).x;
      };
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(_("Exponential:"));
      sameLineMaybe(widgetWidth(_("Attack")));
      P(ImGui::Checkbox(_("Attack"),&ins->ps1.arExp));
      sameLineMaybe(widgetWidth(_("Sustain")));
      P(ImGui::Checkbox(_("Sustain"),&ins->ps1.srExp));
      sameLineMaybe(widgetWidth(_("Release")));
      P(ImGui::Checkbox(_("Release"),&ins->ps1.rrExp));
      sameLineMaybe(ImGui::CalcTextSize(_("Sustain direction:")).x+widgetWidth(_("Increase"))+widgetWidth(_("Decrease"))+2.0f*ImGui::GetStyle().ItemSpacing.x);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(_("Sustain direction:"));
      ImGui::SameLine();
      if (ImGui::RadioButton(_("Increase"),!ins->ps1.srDec)) { PARAMETER
        ins->ps1.srDec=false;
      }
      ImGui::SameLine();
      if (ImGui::RadioButton(_("Decrease"),ins->ps1.srDec)) { PARAMETER
        ins->ps1.srDec=true;
      }
    }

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
        ImGui::SameLine();
        P(ImGui::Checkbox(_("Phase invert"),&neg));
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
