#pragma once

// MassBattle moved its renderer classes between the two supported layouts.
#if __has_include("Rendering/MassBattleAgentRenderer.h")
#define RTS_HAS_RENDERING_HEADERS 1
#include "Rendering/MassBattleAgentRenderer.h"
#include "Rendering/MassBattleFxRenderer.h"
#else
#define RTS_HAS_RENDERING_HEADERS 0
#include "Renderers/MassBattleAgentRenderer.h"
#include "Renderers/MassBattleFxRenderer.h"
#endif
