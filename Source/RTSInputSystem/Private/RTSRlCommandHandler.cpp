#include "RTSRlCommandHandler.h"

#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "RTSCommandSubsystem.h"
#include "RTSOrderEligibility.h"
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

	const bool bStop = Command.Action == FRlActionType::Stop;
	if (!bStop && Command.Action != FRlActionType::Move && Command.Action != FRlActionType::AttackMove)
	{
		return false;
	}
	if (!bStop && Command.TargetXs.IsEmpty() && Command.TargetYs.IsEmpty()) return false;

	// Ordinary XY and Stop are executed by the default handler. Drop the RTS queue
	// only for connected recipients that can actually receive that replacement.
	if (bStop || (!Command.bQueued && !Command.bUseTargetZs))
	{
		TArray<FEntityHandle> Replaced;
		for (const int32 ActorId : Command.ActorIds)
		{
			const FEntityHandle Handle = MB->FindEntityByUID(ActorId);
			if (CanReceiveRTSOrder(*Mass, Handle)) Replaced.Add(Handle);
		}
		if (!Replaced.IsEmpty()) URTSCommandSubsystem::ClearQueuedLocationCommands_S(WorldContextObject, Replaced);
		return false;
	}

	const FGameplayTag CommandTag = GetRlCommandTag(
		Command.Action == FRlActionType::Move ? RlMoveTagName : RlAttackTagName);
	if (!CommandTag.IsValid()) return false;

	// 每个实体单独下发自己的目标点：IssueCommandForEntities 的 Location 是单值，
	// RL 命令里各主体目标可以不同，因此按主体逐条转发。失效 UID 直接跳过
	//（与 ExecuteRlCommand 的失效主体跳过策略一致）。
	for (int32 SubjectIndex = 0; SubjectIndex < Command.ActorIds.Num(); ++SubjectIndex)
	{
		const FEntityHandle Handle = MB->FindEntityByUID(Command.ActorIds[SubjectIndex]);
		if (!CanReceiveRTSOrder(*Mass, Handle))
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
			// A rejected unit keeps its previous order. Returning false would replay
			// already accepted subjects as ordinary XY commands and erase their altitude.
			UE_LOG(LogTemp, Verbose, TEXT("Rejected RTS command for UID %d"), Command.ActorIds[SubjectIndex]);
		}
	}

	return true;
}
#endif
