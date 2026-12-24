#include "RTSRlCommandHandler.h"

#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "RTSCommandSubsystem.h"
#include "MassAPISubsystem.h"
#include "Fragments/Move.h"
#include "Engine/World.h"
#include "GameplayTagContainer.h"
#include "MassAPIStructs.h"          // FEntityHandle：IssueCommandForEntities 的实体入参
#include "Subsystems/MassBattleSubsystem.h" // UMassBattleSubsystem::FindEntityByUID（UID -> 实体句柄）

namespace
{
	const FName RlMoveTagName(TEXT("RTS.Command.Move"));
	const FName RlAttackTagName(TEXT("RTS.Command.Attack"));

	FGameplayTag GetRlCommandTag(const FName TagName)
	{
		return FGameplayTag::RequestGameplayTag(TagName, false);
	}
}

bool FRTSRlCommandHandler::HandleRlCommand(UObject* WorldContextObject, const FRlCommand& Command, int32 Team)
{
	if (!WorldContextObject || !WorldContextObject->GetWorld())
	{
		return false;
	}

	// RL 命令以全局 UID 指向主体，转换成 Mass 实体句柄后再下发；
	// 找不到对应实体的 UID 直接跳过（与 ExecuteRlCommand 的失效主体跳过策略一致）。
	const UMassBattleSubsystem* MB = UMassBattleSubsystem::GetPtr(WorldContextObject);
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(WorldContextObject);
	if (!MB || !Mass)
	{
		return false;
	}

	// 只接管移动类命令：Move → RTS.Command.Move，AttackMove → RTS.Command.Attack。
	// Attack（指定目标攻击）、Stop 等其余命令不在本处理器职责内，交回默认执行。
	FGameplayTag CommandTag;
	switch (Command.Action)
	{
	case FRlActionType::Move:
		CommandTag = GetRlCommandTag(RlMoveTagName);
		break;
	case FRlActionType::AttackMove:
		CommandTag = GetRlCommandTag(RlAttackTagName);
		break;
	case FRlActionType::Stop:
	{
		//停止指令，清除指令队列
		for (const int32 ActorId : Command.ActorIds)
		{
			const FEntityHandle Handle = MB->FindEntityByUID(ActorId);
			if (!Handle.IsSet())
			{
				continue;
			}
			URTSCommandSubsystem::ClearQueuedLocationCommands_S(WorldContextObject, { Handle });
		}
	}
		return false;
	default:
		return false;
	}
	if (!CommandTag.IsValid())
	{
		return false;
	}
	if (!Command.bQueued)
	{
		//非队列指令，清楚指令队列，
		for (const int32 ActorId : Command.ActorIds)
		{
			const FEntityHandle Handle = MB->FindEntityByUID(ActorId);
			if (!Handle.IsSet())
			{
				continue;
			}
			URTSCommandSubsystem::ClearQueuedLocationCommands_S(WorldContextObject, { Handle });
		}
	}
	//非队列指令，也非Z轴机动，则不处理
	if (!Command.bQueued && !Command.bUseTargetZs)
	{
		return false;
	}


	// 位置目标按下标与主体一一对应（GetTargetXY 的取值规则）；无位置目标的命令
	// 无法表达为移动指令，交回默认执行。
	if (Command.TargetXs.Num() == 0 && Command.TargetYs.Num() == 0)
	{
		return false;
	}

	// 每个实体单独下发自己的目标点：IssueCommandForEntities 的 Location 是单值，
	// RL 命令里各主体目标可以不同，因此按主体逐条转发。失效 UID 直接跳过
	//（与 ExecuteRlCommand 的失效主体跳过策略一致）。
	for (int32 SubjectIndex = 0; SubjectIndex < Command.ActorIds.Num(); ++SubjectIndex)
	{
		const FEntityHandle Handle = MB->FindEntityByUID(Command.ActorIds[SubjectIndex]);
		if (!Handle.IsSet())
		{
			continue;
		}
		const FMove* Move = Mass->GetFragmentPtr<FMove>(Handle);
		// 飞行单位的高度偏移叠加在目标 Z 上，且走绝对 Z 语义。
		bool EntityCanFly = Move && Move->Z.bCanFly;

		const FVector2D TargetXY = Command.GetTargetXY(SubjectIndex);
		FVector Location(TargetXY.X, TargetXY.Y, 0.0);
		if (Command.bUseTargetZs && EntityCanFly)
		{
			Location.Z = Command.GetTargetZ(SubjectIndex);
		}

		// bQueued：在当前活动后排队；bUseLoopQueue：循环指令队列（透传给 RTS 排队系统）。
		if (!URTSCommandSubsystem::IssueCommandForEntities(
			WorldContextObject, CommandTag, TArray<FEntityHandle>{Handle}, &Location,
			FEntityHandle(), Command.bQueued,
			ERTSMoveNavigationScale::Auto, FRTSCommandTasksPrepared(),
			false, 0.0f, nullptr, Command.bUseTargetZs && EntityCanFly, Command.bUseLoopQueue))
		{
			// 任一主体下发失败则视为未处理，整体交回默认执行路径。
			return false;
		}
	}

	return true;
}
#endif
