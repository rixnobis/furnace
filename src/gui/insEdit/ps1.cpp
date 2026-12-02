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

#define PS1_RATE_TOOLTIP \
  if (ImGui::IsItemHovered()) { \
    ImGui::SetTooltip("%s",_("hardware register value: lower = faster")); \
  }

// the envelope curve, run through the SPU core's own envelope code so it cannot disagree with
// playback: key on, hold until the attack and decay have settled (at most 6 s), key off,
// release until silence (at most 4 s). cached per register pair.
static void drawPS1Env(unsigned short a1, unsigned short a2, const ImVec2& size, ImU32 color, ImU32 colorR, ImU32 colorS, float thick) {
  static unsigned short cA1=0xffff, cA2=0xffff;
  static std::vector<unsigned short> lv;
  static size_t keyOffAt=0;
  const size_t rate=PS1SPUBridge::RATE;
  if (a1!=cA1 || a2!=cA2) {
    cA1=a1; cA2=a2;
    // pass 1, held: find when the level stops moving (last change of more than 1/256)
    std::vector<unsigned short> held(rate*6);
    PS1SPUBridge::envelope(a1,a2,held.size(),held.data(),held.size());
    size_t settle=0;
    unsigned short ref=held.back();
    for (size_t i=held.size(); i>0; i--) {
      if (abs((int)held[i-1]-(int)ref)>0x80) { settle=i; break; }
    }
    keyOffAt=MIN(held.size(),MAX(rate/4,settle+settle/4+rate/10));
    lv.resize(keyOffAt+rate*4);
    PS1SPUBridge::envelope(a1,a2,keyOffAt,lv.data(),lv.size());
    size_t end=lv.size();
    while (end>keyOffAt+1 && lv[end-1]==0) end--;
    lv.resize(MIN(lv.size(),end+rate/20));
  }

  ImDrawList* dl=ImGui::GetWindowDrawList();
  ImGuiWindow* window=ImGui::GetCurrentWindow();
  ImGuiStyle& style=ImGui::GetStyle();
  ImVec2 minArea=window->DC.CursorPos;
  ImRect rect=ImRect(minArea,ImVec2(minArea.x+size.x,minArea.y+size.y));
  ImGui::ItemSize(size,style.FramePadding.y);
  if (!ImGui::ItemAdd(rect,ImGui::GetID("ps1Env"))) return;
  ImGui::RenderFrame(rect.Min,rect.Max,ImGui::GetColorU32(ImGuiCol_FrameBg),true,style.FrameRounding);
  if (lv.empty()) return;
  int w=MAX(2,(int)size.x);
  float koX=rect.Min.x+size.x*(float)keyOffAt/(float)lv.size();
  dl->AddLine(ImVec2(koX,rect.Min.y),ImVec2(koX,rect.Max.y),colorS);
  ImVec2 prev;
  for (int x=0; x<w; x++) {
    size_t from=(size_t)x*lv.size()/w, to=MAX(from+1,(size_t)(x+1)*lv.size()/w);
    unsigned short m=0;
    for (size_t i=from; i<to && i<lv.size(); i++) m=MAX(m,lv[i]);
    ImVec2 pt=ImVec2(rect.Min.x+x,rect.Max.y-(size.y-1.0f)*(float)m/32767.0f);
    if (x>0) dl->AddLine(prev,pt,(from>=keyOffAt)?colorR:color,thick);
    prev=pt;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(_("key off at %.2f s, shown %.2f s"),(float)keyOffAt/rate,(float)lv.size()/rate);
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
    ImGui::EndTabItem();
  }

  if (ImGui::BeginTabItem(_("Macros"))) {
    macroList.push_back(FurnaceGUIMacroDesc(_("Volume"),&ins->std.volMacro,0,127,160,uiColors[GUI_COLOR_MACRO_VOLUME]));
    macroList.push_back(FurnaceGUIMacroDesc(_("Arpeggio"),&ins->std.arpMacro,-120,120,160,uiColors[GUI_COLOR_MACRO_PITCH],true,NULL,macroHoverNote,false,NULL,true,ins->std.arpMacro.val));
    macroList.push_back(FurnaceGUIMacroDesc(_("Pitch"),&ins->std.pitchMacro,-2048,2047,160,uiColors[GUI_COLOR_MACRO_PITCH],true,macroRelativeMode));
    macroList.push_back(FurnaceGUIMacroDesc(_("Noise Freq"),&ins->std.dutyMacro,0,63,160,uiColors[GUI_COLOR_MACRO_NOISE],false,NULL,macroHoverPS1Noise));
    macroList.push_back(FurnaceGUIMacroDesc(_("Special"),&ins->std.ex1Macro,0,3,64,uiColors[GUI_COLOR_MACRO_OTHER],false,NULL,NULL,true,ps1ModeBits));

    drawMacros(macroList,macroEditStateMacros,ins);
    ImGui::EndTabItem();
  }
}
