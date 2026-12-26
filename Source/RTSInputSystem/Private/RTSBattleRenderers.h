#pragma once

#include "Fragments/Render.h"

// MassBattle moved its renderer classes between the two supported layouts.
#if __has_include("Rendering/MassBattleAgentRenderer.h")
#define RTS_HAS_RENDERING_HEADERS 1
#include "Subsystems/MassBattleSubsystem.h"
#include "Rendering/MassBattleAgentRenderer.h"
#include "Rendering/MassBattleFxRenderer.h"
#else
#define RTS_HAS_RENDERING_HEADERS 0
#include "Renderers/MassBattleAgentRenderer.h"
#include "Renderers/MassBattleFxRenderer.h"
#endif

// A renderer is identified by its registered class key, independently of the unit subtype.
inline AMassBattleAgentRenderer* ResolveRTSAgentRenderer(const UObject* Context, const FVisualizing* Visual)
{
	if (!Visual) return nullptr;
#if RTS_HAS_RENDERING_HEADERS
	const UMassBattleSubsystem* Battle = UMassBattleSubsystem::GetPtr(Context);
	return Battle ? Battle->AgentRenderers.FindRef(Visual->RendererKey).Get() : nullptr;
#else
	return Cast<AMassBattleAgentRenderer>(Visual->RendererActor.Get());
#endif
}
