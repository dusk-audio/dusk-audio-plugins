// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).

#pragma once

#include "TapeMachineParams.hpp"
#include "TapeMachineDSP.hpp"

// Shared by the plugin and the core preset test so both exercise the same routing.
inline void tmApplyDspParameter(duskaudio::TapeMachineSettings& dsp, uint32_t index, float v) noexcept
{
    const auto choice = [v] { return static_cast<int>(v + 0.5f); };
    switch (index)
    {
    case kParamTapeMachine:   dsp.setTapeMachine(choice());       break;
    case kParamTapeSpeed:     dsp.setTapeSpeed(choice());         break;
    case kParamTapeType:      dsp.setTapeType(choice());          break;
    case kParamSignalPath:    dsp.setSignalPath(choice());        break;
    case kParamEqStandard:    dsp.setEqStandard(choice());        break;
    case kParamInputGain:     dsp.setInputGainDb(v);              break;
    case kParamBias:          dsp.setBias(v);                     break;
    case kParamCalibration:   dsp.setCalibration(choice());      break;
    case kParamAutoCal:       dsp.setAutoCal(v > 0.5f);           break;
    case kParamHighpassFreq:  dsp.setHighpassHz(v);               break;
    case kParamLowpassFreq:   dsp.setLowpassHz(v);                break;
    case kParamNoiseAmount:   dsp.setNoiseAmount(v);              break;
    case kParamNoiseEnabled:  dsp.setNoiseEnabled(v > 0.5f);      break;
    case kParamWow:           dsp.setWow(v);                      break;
    case kParamFlutter:       dsp.setFlutter(v);                  break;
    case kParamOutputGain:    dsp.setOutputGainDb(v);             break;
    case kParamAutoComp:      dsp.setAutoComp(v > 0.5f);          break;
    case kParamOversampling:  dsp.setOversampling(choice());     break;
    case kParamHeadWidth:     dsp.setHeadWidth(choice());         break;
    case kParamCrosstalk:     dsp.setCrosstalk(v > 0.5f);         break;
    case kParamWowFlutterOn:  dsp.setWowFlutterEnabled(v > 0.5f); break;
    case kParamTransformer:   dsp.setTransformer(v > 0.5f);      break;
    case kParamBypass:        dsp.setBypass(v > 0.5f);            break;
    case kParamReproLF:       dsp.setReproLf(v);                  break;
    case kParamReproLMF:      dsp.setReproLmf(v);                 break;
    case kParamReproHMF:      dsp.setReproHmf(v);                 break;
    case kParamReproHF:       dsp.setReproHf(v);                  break;
    case kParamLevelHmfTrim:  dsp.setLevelHmfTrim(v);             break;
    case kParamLevelHfTrim:   dsp.setLevelHfTrim(v);              break;
    case kParamLpQ:           dsp.setLpQ(v);                     break;
    case kParamProgHmfTrim:   dsp.setProgHmfTrim(v);              break;
    case kParamProgHfTrim:    dsp.setProgHfTrim(v);               break;
    case kParamReproSubBell:  dsp.setReproSubBell(v);             break;
    case kParamProgLfTrim:    dsp.setProgLfTrim(v);               break;
    case kParamPlaybackTrim:  dsp.setPlaybackTrim(v);             break;
    case kParamSustainPresence: dsp.setSustainPresence(v);        break;
    case kParamSustainUpperMid: dsp.setSustainUpperMid(v);        break;
    case kParamSustainAir:    dsp.setSustainAir(v);               break;
    }
}
