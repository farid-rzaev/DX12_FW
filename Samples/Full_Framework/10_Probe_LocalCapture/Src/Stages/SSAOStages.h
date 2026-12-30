#pragma once

#include "FullscreenStage.h"

// SSAO pipeline stages. Only non-deducible state is listed here; root signature,
// binding slots and static samplers come from shader reflection.
// To tweak per sample: copy the returned desc and mutate fields before PipelineStage::Create.

inline GraphicsStageDesc MakeSSAOStageDesc(const RenderTarget& output)
{
    return MakeFullscreenStageDesc(L"SSAO", L"SSAO_PS.hlsl", output);
}

inline GraphicsStageDesc MakeSSAOBlurStageDesc(const RenderTarget& output)
{
    return MakeFullscreenStageDesc(L"SSAO Blur", L"SSAOBlur_PS.hlsl", output);
}
