// Copyright 2024 Jesus Bracho All Rights Reserved.

#pragma once

#include <CoreMinimal.h>
#include "Modules/ModuleManager.h"

class FRTSInputSystemModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	/** 创建 FRTSRlCommandHandler 并注入 UMassBattleSystemSubsystem（子系统未就绪时挂世界初始化回调兜底）。 */
	static void HandleRlCommandHandlerInjection();
};

DECLARE_LOG_CATEGORY_EXTERN(LogRTSInputSystem, Log, All);
