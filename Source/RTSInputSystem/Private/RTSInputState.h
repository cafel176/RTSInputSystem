#pragma once

#include "GameFramework/PlayerController.h"
#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "MassBattleInputFuncLib.h"
#endif

namespace RTSInputState
{
	inline bool IsShiftDown(const APlayerController* PC)
	{
#if WITH_RTS_MASS_BATTLE_SYSTEM
		if (UMassBattleInputFuncLib::IsShiftDown()) return true;
#endif
		return PC && (PC->IsInputKeyDown(EKeys::LeftShift) || PC->IsInputKeyDown(EKeys::RightShift));
	}

	inline bool IsCtrlDown(const APlayerController* PC)
	{
#if WITH_RTS_MASS_BATTLE_SYSTEM
		if (UMassBattleInputFuncLib::IsCtrlDown()) return true;
#endif
		return PC && (PC->IsInputKeyDown(EKeys::LeftControl) || PC->IsInputKeyDown(EKeys::RightControl));
	}

	inline bool IsAltDown(const APlayerController* PC)
	{
#if WITH_RTS_MASS_BATTLE_SYSTEM
		if (UMassBattleInputFuncLib::IsAltDown()) return true;
#endif
		return PC && (PC->IsInputKeyDown(EKeys::LeftAlt) || PC->IsInputKeyDown(EKeys::RightAlt));
	}

	inline bool IsMouseOverUI(const APlayerController* PC)
	{
#if WITH_RTS_MASS_BATTLE_SYSTEM
		return PC && UMassBattleInputFuncLib::IsMouseOverUI();
#else
		return false;
#endif
	}
}
