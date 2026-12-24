#pragma once

#include "CoreMinimal.h"
#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "RlCommandHandler.h" // FRlCommandHandler：MassBattleSystem 提供的 RL 命令处理虚基类

/**
 * RTSInputSystem 侧的 RL 命令处理器。
 *
 * 把 Move / AttackMove 两类命令转交给 URTSCommandSubsystem::IssueCommandForEntities 执行
 * （走 RTS 输入侧统一的移动/攻击移动任务链路），其余命令返回 false 交回
 * UMassBattleAgentFuncLib::ExecuteRlCommand 的默认执行路径。
 */
class RTSINPUTSYSTEM_API FRTSRlCommandHandler : public FRlCommandHandler
{
public:
	virtual bool HandleRlCommand(UObject* WorldContextObject, const FRlCommand& Command, int32 Team) override;
};
#endif
