// Copyright 2024 Winy unq All Rights Reserved.

#include "RTSCommandSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/GameInstance.h"
#include "MassAPISubsystem.h"
#include "MassAPIFuncLib.h"
#include "MassBattleStructs.h"
#include "RTSAgentOrderTasks.h"
#include "Tasks/MassBattleBPTaskAgentsChaseAttack.h"
#include "FuncLibs/MassBattleFuncLib.h"
#include "FuncLibs/MassBattleFormationAlgorithms.h"
#include "Components/MassBattleAgentComponent.h"
#include "Fragments/Attack.h"
#include "RTSOrderEligibility.h"
#include "Fragments/Move.h"
#include "Fragments/Trace.h"
#include "Fragments/Select.h"
#include "Fragments/SubType.h"
#include "Fragments/Network.h"
#include "Fragments/Transform.h"
#include "GameplayTagsManager.h"
#include "GameFramework/PlayerController.h"
#include "MassBattleEnums.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "RTSInputPanelSettings.h"
#include "RTSMoveNavigationProvider.h"
#include "RTSSelectionSubsystem.h"
#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "MassBattleSystemFuncLib.h"
#include "Commands/RTSCommandParamPicker.h"
#include "VarSystem/MassBattleGlobalVarFunctionLibrary.h"
#endif

#include "Subsystems/MassBattleSubsystem.h"
#include "Subsystems/MassBattleNetworkSubsystem.h"
#include "Network/MassBattleNetworkPlayerControllerBase.h"
#include "Network/MassBattleNetworkGameModeBase.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerState.h"
#include "GenericTeamAgentInterface.h"
#include "Fragments/Team.h"

DEFINE_LOG_CATEGORY_STATIC(LogRTSCommand, Log, All);

namespace
{
	// Preserve v1 values 0 and 1 for ordinary orders. | 普通命令沿用 0 / 1，额外标志传递绝对高度与循环队列。
	constexpr int32 OrderQueued = 1;
	constexpr int32 OrderAbsoluteZ = 2;
	constexpr int32 OrderLoop = 4;
	constexpr int32 OrderReplaceQueue = 8;
	constexpr int32 OrderFlagsMask = OrderQueued | OrderAbsoluteZ | OrderLoop | OrderReplaceQueue;

	int32 EncodeOrderFlags(bool bQueue, bool bAbsolutePos, bool bLoop, bool bReplaceQueue)
	{
		return (bQueue ? OrderQueued : 0)
			| (bAbsolutePos ? OrderAbsoluteZ : 0)
			| (bQueue && bLoop ? OrderLoop : 0)
			| (bQueue && bReplaceQueue ? OrderReplaceQueue : 0);
	}

	bool ValidateOrderFlags(int32 Flags, bool bHasPosition)
	{
		if ((Flags & ~OrderFlagsMask) != 0) return false;
		if ((Flags & (OrderLoop | OrderReplaceQueue)) != 0 && (Flags & OrderQueued) == 0) return false;
		return bHasPosition || (Flags & (OrderAbsoluteZ | OrderLoop | OrderReplaceQueue)) == 0;
	}

	template <typename TNetwork>
	bool CanExecuteRTSOrder(const TNetwork& Network)
	{
		if (Network.IsInCommandExecution()) return true;
		// The initialization window exists only in some framework versions. | 仅部分框架允许在关卡初始化阶段直接发令。
		if constexpr (requires { Network.IsInLevelInitialization(); })
		{
			return Network.IsInLevelInitialization();
		}
		return false;
	}

#if WITH_RTS_MASS_BATTLE_SYSTEM
	FAgentTaskVisualizationConfig MakeOrderVisualization(UObject* WorldContext, FColor Color, float Radius)
	{
		FAgentTaskVisualizationConfig Viz;
		Viz.bEnabled = UMassBattleGlobalVarFunctionLibrary::GetEnableRlVisualization(WorldContext);
		Viz.bDrawAgentMarker = false;
		Viz.bDrawConnection = true;
		Viz.bDrawGoalMarker = true;
		Viz.Color = Color;
		Viz.Duration = 1.f;
		Viz.LineThickness = 0.f;
		Viz.GoalMarkerRadius = Radius;
		return Viz;
	}
#endif

	const FName MoveTagName(TEXT("RTS.Command.Move"));
	const FName AttackTagName(TEXT("RTS.Command.Attack"));
	const FName StopTagName(TEXT("RTS.Command.Stop"));
	const FName HoldTagName(TEXT("RTS.Command.Hold"));
	const FName PatrolTagName(TEXT("RTS.Command.Patrol"));

	FGameplayTag GetCommandTag(const FName TagName)
	{
		return FGameplayTag::RequestGameplayTag(TagName, false);
	}

	const TCHAR* GetNavigationModeName(ENavMode Mode)
	{
		switch (Mode)
		{
		case ENavMode::Individual: return TEXT("Individual/AStar");
		case ENavMode::Direct: return TEXT("Direct");
		case ENavMode::FlowField: return TEXT("FlowField");
		case ENavMode::Custom: return TEXT("Custom");
		default: return TEXT("None");
		}
	}

}

void URTSCommandSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	UGameplayTagsManager::Get().AddNativeGameplayTag(MoveTagName, TEXT("Default RTS unit move command"));
	UGameplayTagsManager::Get().AddNativeGameplayTag(AttackTagName, TEXT("Default RTS unit attack command"));
	UGameplayTagsManager::Get().AddNativeGameplayTag(StopTagName, TEXT("Default RTS unit stop command"));
	UGameplayTagsManager::Get().AddNativeGameplayTag(HoldTagName, TEXT("Default RTS unit hold command"));
	UGameplayTagsManager::Get().AddNativeGameplayTag(PatrolTagName, TEXT("Default RTS unit patrol command"));
}

void URTSCommandSubsystem::Deinitialize()
{
	OwnedMoveTaskIds.Reset();
	CommandGenerations.Reset();
	PendingAdvances.Reset();
	QueuedLocationCommands.Reset();
	ActiveLoopCommands.Reset();
	ActiveQueuedLocationEntities.Reset();
	ActiveCommandTags.Reset();
	Super::Deinitialize();
}

void URTSCommandSubsystem::IssueCommand(FGameplayTag Tag, AActor* /*Context*/)
{
	ExecuteCommand(Tag, GetSelectedMassEntities(), nullptr, FEntityHandle(), false);
}

void URTSCommandSubsystem::IssueCommandWithLocation(
	FGameplayTag Tag,
	const FVector& Location,
	bool bQueue,
	bool bForceStrategicNavigation)
{
	ExecuteCommand(
		Tag,
		GetSelectedMassEntities(),
		&Location,
		FEntityHandle(),
		bQueue,
		bForceStrategicNavigation
			? ERTSMoveNavigationScale::Strategic
			: ERTSMoveNavigationScale::Auto);
}

void URTSCommandSubsystem::IssueCommandWithTarget(FGameplayTag Tag, const FEntityHandle& TargetEntity)
{
	IssueCommandWithEntityTarget(Tag, TargetEntity);
}

TArray<FEntityHandle> URTSCommandSubsystem::GetSelectedMassEntities() const
{
	if (ULocalPlayer* LP = const_cast<URTSCommandSubsystem*>(this)->GetLocalPlayer())
	{
		if (URTSSelectionSubsystem* Selection = LP->GetSubsystem<URTSSelectionSubsystem>())
		{
			// Context commands are capability-composed across the whole selection.
			// Tab focus still controls the visible command card, but must not make a
			// selected building swallow a simultaneous infantry move.
			return Selection->GetControllableSelectedEntities();
		}
	}

	FMassBattleQuery Query;
	Query.BattleAllFlagsList.Reset();
	Query.BattleAllFlagsList.Add(EBattleFlags::Selected);

	const FEntityQuery EntityQuery = Query.ToEntityQuery();
	return UMassAPIFuncLib::GetMatchingEntities(this, EntityQuery);
}

FName URTSCommandSubsystem::GetInputCommandTag() { return TEXT("RTS.Input.UnitOrder"); }
FName URTSCommandSubsystem::GetAdvanceCommandTag() { return TEXT("RTS.Internal.AdvanceOrder"); }
bool URTSCommandSubsystem::IsRTSLockstepCommand(FName Tag)
{
    return Tag == GetInputCommandTag() || Tag == GetAdvanceCommandTag();
}

bool URTSCommandSubsystem::SubmitLockstepCommand(FGameplayTag Tag,
    const TArray<FEntityHandle>& Entities, const FVector* Location,
    FEntityHandle Target, bool bQueue, ERTSMoveNavigationScale Scale,
    bool bAbsolutePos, bool bLoop, bool bReplaceQueue)
{
    ULocalPlayer* LocalPlayer = GetLocalPlayer();
    APlayerController* Controller = LocalPlayer ? LocalPlayer->GetPlayerController(GetWorld()) : nullptr;
    auto* NetworkController = Cast<AMassBattleNetworkPlayerControllerBase>(Controller);
    auto* Network = UMassBattleNetworkSubsystem::GetPtr(this);
    if (!NetworkController || !Network || !Tag.IsValid() || (Location && Location->ContainsNaN())) return false;
    const int32 TargetId = UMassAPIFuncLib::IsValid(this, Target)
        ? Network->LookupUniqueIDByEntity(Target) : INDEX_NONE;
    TArray<int32> Ids;
    for (const FEntityHandle& Entity : Entities)
    {
        const int32 Id = Network->LookupUniqueIDByEntity(Entity);
        if (Id >= 0) Ids.AddUnique(Id);
    }
    if (Ids.IsEmpty()) return false;
    Ids.Sort();
    // 受令句柄 → 网络 UID 去重与排序 → 锁步载荷
    // 整数载荷依次记录版本、命令标志、导航尺度、目标 UID 与受令单位 UID。
    const int32 OrderFlags = EncodeOrderFlags(bQueue, Location && bAbsolutePos, Location && bLoop, bReplaceQueue);
    TArray<int32> Payload{1, OrderFlags, static_cast<int32>(Scale), TargetId};
    Payload.Append(Ids);
    TArray<float> Coordinates;
    if (Location) Coordinates = {static_cast<float>(Location->X), static_cast<float>(Location->Y), static_cast<float>(Location->Z)};
    // The uplink is broadcast at the next flush boundary. Reserve that boundary
    // so even a zero-ping player's order arrives before its execution tick.
    NetworkController->SendLockstepCommandToServer(GetInputCommandTag(), {Tag.GetTagName()},
        Payload, Coordinates, FMath::Max(1, Network->NetworkFlushIntervalTicks));
    UE_LOG(LogRTSCommand, Log, TEXT("RTS order submitted: Tag=%s Units=%d"), *Tag.ToString(), Ids.Num());
    return true;
}

void URTSCommandSubsystem::ExecuteLockstepCommand(const FMassBattleNetCommand& Command)
{
    auto* Network = UMassBattleNetworkSubsystem::GetPtr(this);
    if (!Network || !Network->IsInCommandExecution() || Command.DataBlockId >= 0) return;
    if (Command.CommandTag == GetAdvanceCommandTag())
    {
        // Server-generated commands have the framework's default player index.
        // This internal tag is deliberately absent from the client allow list.
        if (Command.PlayerIndex != 0 || Command.IntPayload.Num() % 2 != 0) return;
        for (int32 Index = 0; Index < Command.IntPayload.Num(); Index += 2)
        {
            const FEntityHandle Entity = Network->LookupEntityByUniqueID(Command.IntPayload[Index]);
            if (CommandGenerations.FindRef(Entity) == Command.IntPayload[Index + 1])
            {
                PendingAdvances.Remove(Entity);
                AdvanceQueuedLocationCommands({Entity});
            }
        }
        return;
    }
    if (Command.CommandTag != GetInputCommandTag() || Command.NamePayload.Num() != 1
        || Command.IntPayload.Num() < 5 || Command.IntPayload[0] != 1
        || !ValidateOrderFlags(Command.IntPayload[1], Command.FloatPayload.Num() == 3)
        || Command.IntPayload[2] < static_cast<int32>(ERTSMoveNavigationScale::Auto)
        || Command.IntPayload[2] > static_cast<int32>(ERTSMoveNavigationScale::Strategic)
        || (Command.FloatPayload.Num() != 0 && Command.FloatPayload.Num() != 3)) return;
    const int32 OrderFlags = Command.IntPayload[1];
    const bool bQueue = (OrderFlags & OrderQueued) != 0;
    const bool bAbsolutePos = (OrderFlags & OrderAbsoluteZ) != 0;
    const bool bLoop = (OrderFlags & OrderLoop) != 0;
    const bool bReplaceQueue = (OrderFlags & OrderReplaceQueue) != 0;
    const FGameplayTag Tag = GetCommandTag(Command.NamePayload[0]);
    if (Tag != GetCommandTag(MoveTagName) && Tag != GetCommandTag(AttackTagName)
        && Tag != GetCommandTag(StopTagName) && Tag != GetCommandTag(HoldTagName)
        && Tag != GetCommandTag(PatrolTagName)) return;
    int32 TeamId = INDEX_NONE;
    if (const AGameStateBase* State = GetWorld()->GetGameState())
    {
        for (const APlayerState* Player : State->PlayerArray)
        {
            if (!Player || Player->GetPlayerId() != Command.PlayerIndex) continue;
            if (const auto* Team = Cast<IGenericTeamAgentInterface>(Player))
            {
                if (Team->GetGenericTeamId() != FGenericTeamId::NoTeam)
                    TeamId = Team->GetGenericTeamId().GetId();
            }
            break;
        }
    }
    auto* Mass = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
    if (TeamId == INDEX_NONE || !Mass) return;
    const FMassEntityManager& Manager = Mass->GetEntityManager();
    TArray<FEntityHandle> Entities;
    for (int32 Index = 4; Index < Command.IntPayload.Num(); ++Index)
    {
        const FEntityHandle Entity = Network->LookupEntityByUniqueID(Command.IntPayload[Index]);
        if (!Manager.IsEntityActive(Entity)) continue;
        const FTeam* Team = Manager.GetFragmentDataPtr<FTeam>(Entity);
        const FSelect* Select = Manager.GetFragmentDataPtr<FSelect>(Entity);
        if (Team && Team->index == TeamId && (!Select || Select->bEnable)) Entities.AddUnique(Entity);
    }
    FVector Location = FVector::ZeroVector;
    if (Command.FloatPayload.Num() == 3)
    {
        Location = FVector(Command.FloatPayload[0], Command.FloatPayload[1], Command.FloatPayload[2]);
        if (Location.ContainsNaN()) return;
    }
    const FEntityHandle Target = Network->LookupEntityByUniqueID(Command.IntPayload[3]);
    UE_LOG(LogRTSCommand, Log, TEXT("RTS order executing: Tick=%d Tag=%s Units=%d"),
        Command.ExecuteTick, *Tag.ToString(), Entities.Num());
    IssueCommandForEntities(this, Tag, Entities, Command.FloatPayload.Num() == 3 ? &Location : nullptr,
        Target, bQueue, static_cast<ERTSMoveNavigationScale>(Command.IntPayload[2]),
        {}, false, 0.f, nullptr, bAbsolutePos, bLoop, bReplaceQueue);
}

TArray<URTSCommandSubsystem*> URTSCommandSubsystem::GetWorldCommandOwners(UObject* WorldContext)
{
	TArray<URTSCommandSubsystem*> Owners;
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
	if (GameInstance)
	{
		for (ULocalPlayer* LocalPlayer : GameInstance->GetLocalPlayers())
		{
			if (URTSCommandSubsystem* Commands = LocalPlayer->GetSubsystem<URTSCommandSubsystem>())
			{
				Owners.Add(Commands);
			}
		}
	}
	if (URTSCommandSubsystem* Commands = Cast<URTSCommandSubsystem>(WorldContext))
	{
		Owners.AddUnique(Commands);
	}
	return Owners;
}



/**
 * @brief 解析选中实体的公共当前命令标签（事件驱动调用，禁止在每帧 Tick 中调用）。
 * @warning 严禁在实体循环内部重复调用 RequestGameplayTag() 或 GetSubsystem<UMassEntitySubsystem>()。
 */
FGameplayTag URTSCommandSubsystem::GetActiveCommandTag(const TArray<FEntityHandle>& Entities) const
{
	if (Entities.IsEmpty())
	{
		return FGameplayTag::EmptyTag;
	}

	const UWorld* World = GetWorld();
	const UMassEntitySubsystem* MassSubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!MassSubsystem)
	{
		return FGameplayTag::EmptyTag;
	}

	static const FGameplayTag MoveTag = GetCommandTag(MoveTagName);
	static const FGameplayTag AttackTag = GetCommandTag(AttackTagName);
	static const FGameplayTag StopTag = GetCommandTag(StopTagName);
	static const FGameplayTag PatrolTag = GetCommandTag(PatrolTagName);
	const FMassEntityManager& EntityManager = MassSubsystem->GetEntityManager();

	FGameplayTag CommonTag;
	bool bHasCommonTag = false;

	for (const FEntityHandle& Entity : Entities)
	{
		const FMassEntityHandle NativeEntity = Entity;
		if (!EntityManager.IsEntityActive(NativeEntity))
		{
			continue;
		}
		const FEntityFlagFragment* Flags = EntityManager.GetFragmentDataPtr<FEntityFlagFragment>(NativeEntity);
		const FMoving* Moving = EntityManager.GetFragmentDataPtr<FMoving>(NativeEntity);
		const bool bMoving = Moving && Moving->bMovingToGoal;
		const bool bAttacking = Flags
			&& (Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Attacking))
				|| Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Chasing))
				|| Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::BPTask_ChaseAttack)));
		const bool bPatrolling = Flags
			&& Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Patrolling));

		FGameplayTag EntityTag;
		if (bAttacking) EntityTag = AttackTag;
		else if (bPatrolling) EntityTag = PatrolTag;
		else if (const FGameplayTag* RecordedTag = ActiveCommandTags.Find(Entity))
		{
			EntityTag = (*RecordedTag == MoveTag || *RecordedTag == AttackTag || *RecordedTag == PatrolTag)
				? (bMoving ? *RecordedTag : StopTag)
				: *RecordedTag;
		}
		else
		{
			EntityTag = bMoving ? MoveTag : StopTag;
		}


		if (!bHasCommonTag)
		{
			CommonTag = EntityTag;
			bHasCommonTag = true;
		}
		else if (CommonTag != EntityTag)
		{
			return FGameplayTag::EmptyTag;
		}
	}

	return bHasCommonTag ? CommonTag : FGameplayTag::EmptyTag;
}

FGameplayTag URTSCommandSubsystem::ResolveEntityCommandTag(const FEntityHandle& Entity) const
{
	const FGameplayTag MoveTag = GetCommandTag(MoveTagName);
	const FGameplayTag AttackTag = GetCommandTag(AttackTagName);
	const FGameplayTag StopTag = GetCommandTag(StopTagName);
	const FGameplayTag PatrolTag = GetCommandTag(PatrolTagName);

	const UWorld* World = GetWorld();
	const UMassEntitySubsystem* MassSubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!MassSubsystem)
	{
		return FGameplayTag::EmptyTag;
	}

	const FMassEntityManager& EntityManager = MassSubsystem->GetEntityManager();
	const FMassEntityHandle NativeEntity = Entity;
	if (!EntityManager.IsEntityActive(NativeEntity))
	{
		return FGameplayTag::EmptyTag;
	}

	const FEntityFlagFragment* Flags = EntityManager.GetFragmentDataPtr<FEntityFlagFragment>(NativeEntity);
	const FMoving* Moving = EntityManager.GetFragmentDataPtr<FMoving>(NativeEntity);
	const bool bMoving = Moving && Moving->bMovingToGoal;
	const bool bAttacking = Flags
		&& (Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Attacking))
			|| Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Chasing))
			|| Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::BPTask_ChaseAttack)));
	const bool bPatrolling = Flags
		&& Flags->HasFlag(static_cast<EEntityFlags>(EBattleFlags::Patrolling));

	if (bAttacking)
	{
		return AttackTag;
	}
	if (bPatrolling)
	{
		return PatrolTag;
	}

	if (const FGameplayTag* RecordedTag = ActiveCommandTags.Find(Entity))
	{
		if (*RecordedTag == MoveTag || *RecordedTag == AttackTag || *RecordedTag == PatrolTag)
		{
			return bMoving ? *RecordedTag : StopTag;
		}
		return *RecordedTag;
	}

	return bMoving ? MoveTag : StopTag;
}

void URTSCommandSubsystem::RecordCommandTag(const TArray<FEntityHandle>& Entities, FGameplayTag Tag)
{
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(this);
	if (!Mass)
	{
		return;
	}
#if __has_include("Fragments/Communication.h")
	const UMassBattleSubsystem* Battle = UMassBattleSubsystem::GetPtr(this);
	const float Now = Battle ? static_cast<float>(Battle->GetSimulationTime()) : 0.f;
#endif
	for (const FEntityHandle& Entity : Entities)
	{
		if (Mass->IsValid(Entity))
		{
			ActiveCommandTags.FindOrAdd(Entity) = Tag;
#if __has_include("Fragments/Communication.h")
			if (Battle)
			{
				if (FCommunication* Communication = Mass->GetFragmentPtr<FCommunication>(Entity))
				{
					Communication->RecordCommand(Now);
				}
			}
#endif
		}
	}

}

void URTSCommandSubsystem::ExecuteCommand(
	FGameplayTag Tag,
	const TArray<FEntityHandle>& SelectedEntities,
	const FVector* Location,
	FEntityHandle TargetHandle,
	bool bQueue,
	ERTSMoveNavigationScale NavigationScale)
{
	IssueCommandForEntities(this, Tag, SelectedEntities, Location, TargetHandle, bQueue, NavigationScale);
}

bool URTSCommandSubsystem::IssueCommandForEntities(UObject* WorldContext, FGameplayTag Tag,
	const TArray<FEntityHandle>& Entities, const FVector* Location, FEntityHandle Target,
	bool bQueue, ERTSMoveNavigationScale NavigationScale,
	const FRTSCommandTasksPrepared& TasksPrepared, bool bTargetBehaviorsCanInterrupt,
	float AcceptanceRadiusOverride, bool* bNavigationRejected, bool bAbsolutePos, bool bLoop, bool bReplaceQueue)
{
	if (bNavigationRejected) *bNavigationRejected = false;
	if (!WorldContext || !WorldContext->GetWorld() || !Tag.IsValid() || Entities.IsEmpty()
		|| (bReplaceQueue && (!Location || !bQueue || Target.IsSet()))
		|| (Location && Location->ContainsNaN()))
	{
		return false;
	}

	const TArray<URTSCommandSubsystem*> Owners = GetWorldCommandOwners(WorldContext);
	URTSCommandSubsystem* InputOwner = Cast<URTSCommandSubsystem>(WorldContext);
	if (!InputOwner && !Owners.IsEmpty()) InputOwner = Owners[0];
	const auto* Battle = UMassBattleSubsystem::GetPtr(WorldContext);
	const auto* Network = UMassBattleNetworkSubsystem::GetPtr(WorldContext);
	if (Battle && Battle->bNetworkedMode && (!Network || !CanExecuteRTSOrder(*Network)))
	{
		// A native observer belongs to the already accepted execution. Strategic
		// records supply it when their existing lockstep command is consumed.
		if (!InputOwner || TasksPrepared || bTargetBehaviorsCanInterrupt || AcceptanceRadiusOverride > 0.0f)
		{
			return false;
		}
		return InputOwner->SubmitLockstepCommand(Tag, Entities, Location, Target, bQueue, NavigationScale, bAbsolutePos, bLoop, bReplaceQueue);
	}

	const FGameplayTag MoveTag = GetCommandTag(MoveTagName);
	const FGameplayTag AttackTag = GetCommandTag(AttackTagName);
	const FGameplayTag StopTag = GetCommandTag(StopTagName);
	const FGameplayTag HoldTag = GetCommandTag(HoldTagName);
	const FGameplayTag PatrolTag = GetCommandTag(PatrolTagName);
	if (Tag != MoveTag && Tag != PatrolTag && Tag != AttackTag && Tag != StopTag && Tag != HoldTag)
	{
		return false;
	}
	const bool bHasTarget = UMassAPIFuncLib::IsValid(WorldContext, Target);
	// Check links before replacing orders. | 在替换队列之前排除失联单位。
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(WorldContext);
	if (!Mass) return false;
	const URTSInputPanelSettings* CommandSettings = nullptr;
#if WITH_RTS_MASS_BATTLE_SYSTEM
	// Picker and RL orders bypass the selection's command groups. | 拾取器和 RL 可绕过命令组，需独立校验卡片能力。
	if (!WorldContext->IsA<URTSSelectionSubsystem>() && !FRTSMoveNavigationProviderRegistry::HasProvider(WorldContext))
	{
		CommandSettings = RTSUnitTypeProtocol::GetSettings();
	}
#endif
	const TArray<FEntityHandle> CompatibleEntities = Entities.FilterByPredicate([&](const FEntityHandle& Entity)
	{
		if (!CanReceiveRTSOrder(*Mass, Entity)) return false;
		if (!CommandSettings) return true;

		const FSubType* SubType = Mass->GetFragmentPtr<FSubType>(Entity);
		const FNetworking* Networking = Mass->GetFragmentPtr<FNetworking>(Entity);
		const FRTSMassUnitTypeProtocol* Protocol = RTSUnitTypeProtocol::FindByNetworkKeyOrSubType(
			CommandSettings, Networking ? Networking->Key : NAME_None, SubType ? SubType->Index : INDEX_NONE);
		if (Protocol && !RTSUnitTypeProtocol::ExposesCommandButton(CommandSettings, *Protocol, Tag)) return false;

		const FMove* Move = Mass->GetFragmentPtr<FMove>(Entity);
		const bool bCanMove = Move && Move->bEnable;
		if (Tag == MoveTag || Tag == PatrolTag) return bCanMove;
		if (Tag == StopTag || Tag == HoldTag) return true;

		const FAttack* Attack = Mass->GetFragmentPtr<FAttack>(Entity);
		const bool bCanAttack = (Attack && Attack->bEnable)
			|| (Protocol && RTSUnitTypeProtocol::ExposesCommandButton(CommandSettings, *Protocol, AttackTag));
		if (Tag == AttackTag) return bCanAttack && (bHasTarget || bCanMove);
		return bCanMove || bCanAttack;
	});
	if (CompatibleEntities.IsEmpty()) return false;

	const auto ClearReplacedOrders = [&Owners, &CompatibleEntities, bQueue]()
	{
		if (!bQueue)
		{
			for (URTSCommandSubsystem* Owner : Owners)
			{
				Owner->ClearQueuedLocationCommands(CompatibleEntities);
			}
		}
	};
	const FRTSCommandTasksPrepared PrepareAcceptedTasks = [&ClearReplacedOrders, &TasksPrepared](
		const TArray<UMassBattleBPTaskAgentsMoveTo*>& MoveTasks, UMassBattleBPTaskAgentsChaseAttack* ChaseTask)
	{
		// Navigation and task creation have succeeded. Replace the previous order
		// before activation can transfer or resolve any of its native tasks.
		ClearReplacedOrders();
		if (TasksPrepared) TasksPrepared(MoveTasks, ChaseTask);
	};
	const auto RecordAccepted = [&Owners, &CompatibleEntities, Tag](bool bAccepted)
	{
		if (bAccepted)
		{
			for (URTSCommandSubsystem* Owner : Owners)
			{
				Owner->RecordCommandTag(CompatibleEntities, Tag);
			}
		}
		return bAccepted;
	};

	if (Tag == StopTag || Tag == HoldTag)
	{
		ClearReplacedOrders();
		URTSAgentOrderState::Stop(WorldContext, CompatibleEntities);
#if WITH_RTS_MASS_BATTLE_SYSTEM
		if (Tag == StopTag && !FRTSMoveNavigationProviderRegistry::HasProvider(WorldContext))
		{
			for (const FEntityHandle& Agent : CompatibleEntities)
			{
				// A hard chase would otherwise rewrite the target on the next trace tick.
				if (!UMassBattleFuncLib::SwitchAgentBehavior(WorldContext, Agent, EBehaviorState::Idle)) continue;
				if (FTracing* Tracing = Mass->GetFragmentPtr<FTracing>(Agent))
				{
					Tracing->ActiveChaseAttackTaskID = 0;
					Tracing->bChaseAttackInterruptible = false;
					Tracing->LockedTarget.Reset();
					Tracing->ClearTarget();
					Mass->ClearFlag(Agent, static_cast<EEntityFlags>(EBattleFlags::BPTask_ChaseAttack));
				}
				if (FMoving* Moving = Mass->GetFragmentPtr<FMoving>(Agent))
				{
					if (const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent))
					{
						Moving->Goal = Locating->Location;
					}
				}
			}
		}
#endif
		return RecordAccepted(true);
	}
	if (Tag == AttackTag && bHasTarget)
	{
		return RecordAccepted(IssueAttackTarget(WorldContext, CompatibleEntities, Target,
			PrepareAcceptedTasks, bTargetBehaviorsCanInterrupt));
	}
	if (Tag == MoveTag && !Location && bHasTarget && !bQueue)
	{
		FMBMoveGoal Goal;
		Goal.GoalType = EMBMoveGoalType::Entity;
		Goal.GoalEntities.Add(Target);
		FMBMoveFailCondition FailCondition;
		FailCondition.StuckTimeLimit = 0.0f;
		UMassBattleBPTaskAgentsMoveTo* MoveTask = UMassBattleBPTaskAgentsMoveTo::AgentsMoveTo(
			WorldContext, CompatibleEntities, MoveTemp(Goal), FMBMoveNavigation(), FailCondition, false);
		if (!MoveTask) return false;
		PrepareAcceptedTasks({MoveTask}, nullptr);
		MoveTask->Activate();
		return RecordAccepted(true);
	}
	if (!Location) return false;
	if (bQueue)
	{
		if (!InputOwner || TasksPrepared) return false;
		return InputOwner->QueueLocationCommand(Tag, CompatibleEntities, *Location, Tag == AttackTag,
			NavigationScale, bAbsolutePos, bLoop, bReplaceQueue);
	}
	return RecordAccepted(IssueMoveTo(WorldContext, CompatibleEntities, *Location,
		Tag == AttackTag, NavigationScale, PrepareAcceptedTasks, AcceptanceRadiusOverride, bNavigationRejected, bAbsolutePos));
}

bool URTSCommandSubsystem::QueueLocationCommand(
	FGameplayTag Tag,
	const TArray<FEntityHandle>& SelectedEntities,
	const FVector& Location,
	bool bCanInterrupt,
	ERTSMoveNavigationScale NavigationScale,
	bool bAbsolutePos, bool bLoop, bool bReplaceQueue)
{
	constexpr int32 MaxQueuedCommandsPerEntity = 64;
	FQueuedLocationCommand Order;
	Order.Tag = Tag;
	Order.Location = Location;
	Order.bCanInterrupt = bCanInterrupt;
	Order.NavigationScale = NavigationScale;
	Order.bAbsolutePos = bAbsolutePos;
	Order.bLoop = bLoop;

	bool bAccepted = false;
	TArray<FEntityHandle> ImmediateEntities;
	ImmediateEntities.Reserve(SelectedEntities.Num());
	for (const FEntityHandle& Entity : SelectedEntities)
	{
		// Only an RTS-owned task has a completion callback to advance this queue.
		if (!bReplaceQueue && ActiveQueuedLocationEntities.Contains(Entity))
		{
			TArray<FQueuedLocationCommand>& Queue = QueuedLocationCommands.FindOrAdd(Entity);
			const int32 Reserved = ActiveLoopCommands.Contains(Entity) ? 1 : 0;
			if (Queue.Num() + Reserved < MaxQueuedCommandsPerEntity)
			{
				Queue.Add(Order);
				bAccepted = true;
			}
			ActiveQueuedLocationEntities.Add(Entity);
			continue;
		}

		ImmediateEntities.Add(Entity);
	}

	if (ImmediateEntities.IsEmpty()) return bAccepted;
	// Queue replacement is committed on the execution peer after task creation, before Activate.
	const FRTSCommandTasksPrepared Prepare = [&](const auto&, UMassBattleBPTaskAgentsChaseAttack*)
	{
		if (bReplaceQueue) ClearQueuedLocationCommands_S(this, ImmediateEntities);
		if (bLoop)
		{
			for (const FEntityHandle& Entity : ImmediateEntities) ActiveLoopCommands.Add(Entity, Order);
		}
	};
	if (!IssueMoveTo(this, ImmediateEntities, Location, bCanInterrupt, NavigationScale, Prepare, 0.f, nullptr, bAbsolutePos))
	{
		return bAccepted;
	}
	for (URTSCommandSubsystem* Owner : GetWorldCommandOwners(this))
	{
		Owner->RecordCommandTag(ImmediateEntities, Tag);
	}
	return true;
}

void URTSCommandSubsystem::ClearQueuedLocationCommands(const TArray<FEntityHandle>& Entities)
{
	for (const FEntityHandle& Entity : Entities)
	{
		++CommandGenerations.FindOrAdd(Entity);
		PendingAdvances.Remove(Entity);
		ActiveLoopCommands.Remove(Entity);
		QueuedLocationCommands.Remove(Entity);
		ActiveQueuedLocationEntities.Remove(Entity);
	}

}

void URTSCommandSubsystem::ClearQueuedLocationCommands_S(UObject* WorldContext, const TArray<FEntityHandle>& Entities)
{
	const TArray<URTSCommandSubsystem*> Owners = GetWorldCommandOwners(WorldContext);
	for (URTSCommandSubsystem* Owner : Owners)
	{
		Owner->ClearQueuedLocationCommands(Entities);
	}
}

void URTSCommandSubsystem::AdvanceQueuedLocationCommands(
	const TArray<FEntityHandle>& Entities)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RTS_AdvanceQueuedLocationCommands);
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(this);
	struct FPendingOrderBatch
	{
		FQueuedLocationCommand Order;
		TArray<FEntityHandle> Entities;
	};
	TArray<FPendingOrderBatch> Batches;

	for (const FEntityHandle& Entity : Entities)
	{
		ActiveQueuedLocationEntities.Remove(Entity);
		if (!Mass || !CanReceiveRTSOrder(*Mass, Entity))
		{
			ActiveLoopCommands.Remove(Entity);
			QueuedLocationCommands.Remove(Entity);
			ActiveCommandTags.Remove(Entity);
			if (Mass && Mass->IsValid(Entity)) OnLocationOrderQueueIdle.Broadcast(Entity);
			continue;
		}

		FQueuedLocationCommand CompletedLoop;
		if (ActiveLoopCommands.RemoveAndCopyValue(Entity, CompletedLoop))
		{
			QueuedLocationCommands.FindOrAdd(Entity).Add(MoveTemp(CompletedLoop));
		}
		TArray<FQueuedLocationCommand>* Queue = QueuedLocationCommands.Find(Entity);
		if (!Queue || Queue->IsEmpty())
		{
			QueuedLocationCommands.Remove(Entity);
			OnLocationOrderQueueIdle.Broadcast(Entity);
			continue;
		}

		const FQueuedLocationCommand NextOrder = (*Queue)[0];
		Queue->RemoveAt(0);
		if (Queue->IsEmpty())
		{
			QueuedLocationCommands.Remove(Entity);
		}

		FPendingOrderBatch* TargetBatch = Batches.FindByPredicate(
			[&NextOrder](const FPendingOrderBatch& Candidate)
			{
				return Candidate.Order.Tag == NextOrder.Tag
					&& Candidate.Order.bCanInterrupt == NextOrder.bCanInterrupt
					&& Candidate.Order.NavigationScale == NextOrder.NavigationScale
					&& Candidate.Order.bAbsolutePos == NextOrder.bAbsolutePos
					&& Candidate.Order.bLoop == NextOrder.bLoop
					&& Candidate.Order.Location.Equals(NextOrder.Location, 1.0);
			});
		if (!TargetBatch)
		{
			TargetBatch = &Batches.AddDefaulted_GetRef();
			TargetBatch->Order = NextOrder;
		}
		TargetBatch->Entities.Add(Entity);
	}

	if (Batches.IsEmpty())
	{
		return;
	}

	const TArray<URTSCommandSubsystem*> Owners = GetWorldCommandOwners(this);
	for (const FPendingOrderBatch& Batch : Batches)
	{
		if (IssueMoveTo(
			this,
			Batch.Entities,
			Batch.Order.Location,
			Batch.Order.bCanInterrupt,
			Batch.Order.NavigationScale, {}, 0.f, nullptr,
			Batch.Order.bAbsolutePos))
		{
			if (Batch.Order.bLoop)
			{
				for (const FEntityHandle& Entity : Batch.Entities)
				{
					ActiveLoopCommands.Add(Entity, Batch.Order);
				}
			}
			for (URTSCommandSubsystem* Owner : Owners)
			{
				Owner->RecordCommandTag(Batch.Entities, Batch.Order.Tag);
			}
		}
		else
		{
			for (const FEntityHandle& Entity : Batch.Entities)
			{
				ActiveQueuedLocationEntities.Remove(Entity);
			}
		}
	}
}

void URTSCommandSubsystem::HandleMoveTaskResolved(
	const TArray<FEntityHandle>& Entities)
{
	const UMassBattleSubsystem* Battle = UMassBattleSubsystem::GetPtr(this);
	if (!Battle || !Battle->bNetworkedMode)
	{
		AdvanceQueuedLocationCommands(Entities);
		return;
	}
	// Completion callbacks run outside command execution. Authority schedules the
	// next order; each peer pops its queue only when that command executes.
	AMassBattleNetworkGameModeBase* Mode = GetWorld()->GetAuthGameMode<AMassBattleNetworkGameModeBase>();
	UMassBattleNetworkSubsystem* Network = UMassBattleNetworkSubsystem::GetPtr(this);
	if (!Mode || !Network) return;
	TArray<int32> Payload;
	for (const FEntityHandle& Entity : Entities)
	{
		if (PendingAdvances.Contains(Entity)) continue;
		const int32 Id = Network->LookupUniqueIDByEntity(Entity);
		if (Id < 0) continue;
		PendingAdvances.Add(Entity);
		Payload.Add(Id);
		Payload.Add(CommandGenerations.FindRef(Entity));
	}
	if (!Payload.IsEmpty())
	{
		Mode->SendLockstepCommandToClients(GetAdvanceCommandTag(), {}, Payload, {});
	}
}

void URTSCommandSubsystem::HandleMoveTaskTransferred(
	const TArray<FEntityHandle>& Entities)
{
	const auto* Mass = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!Mass) return;
	const FMassEntityManager& Manager = Mass->GetEntityManager();
	for (const FEntityHandle& Entity : Entities)
	{
		const FMoving* Moving = Manager.IsEntityActive(Entity)
			? Manager.GetFragmentDataPtr<FMoving>(Entity) : nullptr;
		const uint32* OwnedId = OwnedMoveTaskIds.Find(Entity);
		// Old tasks report transfer after a replacement has already activated.
		// Preserve the replacement's queue when it is another order we own.
		if (Moving && OwnedId && Moving->ActiveMoveToTaskID == *OwnedId) continue;
		ClearQueuedLocationCommands({Entity});
	}
}

bool URTSCommandSubsystem::IssueMoveTo(UObject* WorldContext,
	const TArray<FEntityHandle>& SelectedEntities,
	const FVector& Location,
	bool bCanInterrupt,
	ERTSMoveNavigationScale NavigationScale,
	const FRTSCommandTasksPrepared& TasksPrepared, float AcceptanceRadiusOverride,
	bool* bNavigationRejected, bool bAbsolutePos)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RTS_IssueMoveTo);
	// Preserve explicit strategic orders and the default tactical routing. | 保留显式战略命令与默认战术导航。
	TArray<FRTSMoveNavigationBatch> Batches;
	if (!FRTSMoveNavigationProviderRegistry::BuildBatches(
		WorldContext, SelectedEntities, Location, Batches,
			NavigationScale == ERTSMoveNavigationScale::Auto
				? ERTSMoveNavigationScale::Tactical : NavigationScale) || Batches.IsEmpty())
	{
		if (bNavigationRejected) *bNavigationRejected = true;
		UE_LOG(LogRTSCommand, Warning,
			TEXT("Move command rejected: no navigation batch for %d units."), SelectedEntities.Num());
		return false;
	}
	if (AcceptanceRadiusOverride > 0.0f)
	{
		if (UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(WorldContext))
		{
			for (const FEntityHandle& Entity : SelectedEntities)
			{
				if (FMove* Move = Mass->GetFragmentPtr<FMove>(Entity))
				{
					Move->XY.AcceptanceRadius = AcceptanceRadiusOverride;
				}
			}
		}
	}

	const TArray<URTSCommandSubsystem*> Owners = GetWorldCommandOwners(WorldContext);
	URTSCommandSubsystem* QueueOwner = Cast<URTSCommandSubsystem>(WorldContext);
	if (!QueueOwner && !Owners.IsEmpty()) QueueOwner = Owners[0];
	// ── Move-order formation: one deterministic slot per unit ────────────────
	// Ordering a group to a single point is a normal RTS request (right-click a
	// squad, rally to a flag). Sharing one goal point makes the Move layer's
	// fixed arrival circle the only acceptance test, so once it is full the
	// outer units can never enter it and orbit instead. Generating slots here
	// removes the capacity problem at its source: each unit gets its own goal.
	//
	// Synchronous generation (GenerateCircularFormation → GenerateCircularSlotPositions
	// + AssignPositionsFromData). The async variant is deliberately not used: the
	// command has to have Goal.Locations ready in the same frame it dispatches
	// AgentsMoveTo. Determinism: no random offset and no ground/obstacle traces,
	// so slots are a pure function of the selection's current state, the batch
	// goal and these settings — peers replaying the command derive the same slots.
	const URTSInputPanelSettings* FormationSettings = RTSUnitTypeProtocol::GetSettings();
	// Resolve provider-authored slots once. | 先采用项目导航提供的槽位，只有未分配目标的批次参与自动编队。
	TArray<FEntityHandle> FormationEntities;
	for (FRTSMoveNavigationBatch& Batch : Batches)
	{
		if (Batch.Entities.IsEmpty()) continue;
		if (Batch.BuildGoalLocations)
		{
			TArray<FVector> Goals = Batch.BuildGoalLocations(Batch.Entities, Batch.Goal);
			if (!Goals.IsEmpty()) Batch.GoalLocations = MoveTemp(Goals);
		}
		if (Batch.GoalLocations.IsEmpty()) FormationEntities.Append(Batch.Entities);
	}
	bool bUseFormation = FormationSettings && FormationSettings->bEnableMoveFormation
		&& FormationEntities.Num() > 1;

	// Formation center is the batch goal. When every batch shares one center
	// (the stock provider's behavior) a single global formation is generated:
	// generating per batch would lay one ring per batch on the same center and
	// overlap them. Distinct centers (custom providers) fall back to per-batch.
	const FVector* FormationCenter = nullptr;
	bool bSharedFormationCenter = true;
	if (bUseFormation)
	{
		for (const FRTSMoveNavigationBatch& Batch : Batches)
		{
			if (Batch.Entities.IsEmpty() || !Batch.GoalLocations.IsEmpty()) continue;
			if (!FormationCenter) { FormationCenter = &Batch.Goal; continue; }
			if (!Batch.Goal.Equals(*FormationCenter, 1.0f))
			{
				bSharedFormationCenter = false;
				break;
			}
		}
		if (!FormationCenter) bUseFormation = false;
	}

	auto BuildFormationLocations = [&](const TArray<FEntityHandle>& Agents, const FVector& Center, TArray<FVector>& OutLocations) -> bool
	{
		OutLocations.Reset();
		if (!FormationSettings || Agents.IsEmpty()) return false;

		// Slot pitch comes from unit radius (same source as the Move layer's
		// SelfRadius: Collider.Radius * Scale). Average rather than maximum: a
		// couple of oversized units must not inflate the whole ring.
		float RadiusSum = 0.f;
		int32 RadiusCount = 0;
		if (UMassAPISubsystem* FormationMA = UMassAPISubsystem::GetPtr(WorldContext))
		{
			for (const FEntityHandle& Agent : Agents)
			{
				const float Radius = UMassBattleFormationAlgorithms::ComputeAgentFormationRadius(
					FormationMA, Agent, EAgentBoundMode::FromCollider, 1.f);
				if (Radius > KINDA_SMALL_NUMBER)
				{
					RadiusSum += Radius;
					RadiusCount++;
				}
			}
		}
		// No sampled radius (every handle stale) falls back to the framework's own
		// default agent radius, so the pitch can never collapse to 0 — which would
		// stack every slot on one point.
		const float AverageRadius = RadiusCount > 0
			? RadiusSum / static_cast<float>(RadiusCount)
			: 34.f;

		FAgentSpawnPolygonShapeData ShapeData;
		// The polar lattice's tightest pair distance is the INNER ring's chord, not
		// the pitch: ring radius = pitch*k with n = round(2*pi*k) points, so the
		// chord is 2*pitch*k*sin(pi/n). At the default k = 0.5 that is 0.866*pitch
		// (3 points) — the only place slots end up closer than the pitch; at
		// k = 1.0 it becomes 6 points at radius = pitch and the dip disappears.
		const float InnerRadiusScale = FMath::Clamp(FormationSettings->MoveFormationInnerRadiusScale, 0.5f, 3.f);
		const int32 InnerRingPoints = FMath::Max(1, FMath::RoundToInt(2.f * UE_PI * InnerRadiusScale));
		const float InnerChordFactor = InnerRingPoints > 1
			? 2.f * InnerRadiusScale * FMath::Sin(UE_PI / static_cast<float>(InnerRingPoints))
			: 1.f;
		// Outer rings quantize their point count (round), which can shave ~2.5% off
		// the chord, so the factor carries a safety margin.
		constexpr float RingChordSafety = 0.97f;

		float SlotPitch = 2.f * AverageRadius * FMath::Max(FormationSettings->MoveFormationSlotPitchScale, 1.f);
		if (FormationSettings->MoveFormationMinSlotSpacing > 0.f)
		{
			// Invert the geometry: solve the pitch whose tightest chord equals the
			// requested spacing, so the setting is a real lower bound rather than a
			// nominal one.
			const float RequiredPitch = FormationSettings->MoveFormationMinSlotSpacing
				/ FMath::Max(InnerChordFactor * RingChordSafety, KINDA_SMALL_NUMBER);
			SlotPitch = FMath::Max(SlotPitch, RequiredPitch);
		}
		ShapeData.InnerRadius = SlotPitch * InnerRadiusScale;
		ShapeData.Spacing = FVector2D(SlotPitch, SlotPitch);
		ShapeData.SectorAngle = 360.f;
		ShapeData.Segments = 0;               // < 3 means circle
		ShapeData.ShapeDirection = FVector::ForwardVector;
		ShapeData.SlotCountMargin = FormationSettings->MoveFormationSlotCountMargin;
		ShapeData.Offset = 0.f;               // determinism: no random offset
		// Ground/obstacle types stay empty on purpose: the command path performs
		// no traces, so terrain handling remains the Move layer's business.

		UMassBattleFuncLib::GenerateCircularFormation(
			WorldContext, Agents, Center, ShapeData,
			FormationSettings->MoveFormationAssignmentMode, OutLocations,
			EAgentBoundMode::FromCollider, 1.f);

		// 1:1 contract: OutLocations is index-aligned with Agents, dropped ghosts
		// scatter to the center. A mismatch means generation failed and the
		// caller falls back to the shared batch goal.
		return OutLocations.Num() == Agents.Num();
	};

	TArray<FVector> SharedFormationLocations;
	TMap<FEntityHandle, FVector> SharedFormationByEntity;
	if (bUseFormation && bSharedFormationCenter)
	{
		if (BuildFormationLocations(FormationEntities, *FormationCenter, SharedFormationLocations))
		{
			SharedFormationByEntity.Reserve(FormationEntities.Num());
			for (int32 Index = 0; Index < FormationEntities.Num(); ++Index)
			{
				SharedFormationByEntity.Add(FormationEntities[Index], SharedFormationLocations[Index]);
			}
		}
		else
		{
			bUseFormation = false;
			UE_LOG(LogRTSCommand, Warning,
				TEXT("Move formation generation failed for %d units; falling back to a shared goal."),
				FormationEntities.Num());
		}
	}

	TArray<UMassBattleBPTaskAgentsMoveTo*> MoveTasks;
	TArray<const FRTSMoveNavigationBatch*> TaskBatches;
	MoveTasks.Reserve(Batches.Num());
	TaskBatches.Reserve(Batches.Num());
#if WITH_RTS_MASS_BATTLE_SYSTEM
	const bool bHasProvider = FRTSMoveNavigationProviderRegistry::HasProvider(WorldContext);
	TArray<FEntityHandle> ArrowEntities;
	TArray<FVector> ArrowLocations;
	ArrowEntities.Reserve(SelectedEntities.Num());
	ArrowLocations.Reserve(SelectedEntities.Num());
	const FAgentTaskVisualizationConfig Viz = MakeOrderVisualization(
		WorldContext, bCanInterrupt ? FColor::Blue : FColor::Green, 100.f);
#endif
	FMBMoveFailCondition MoveFailCondition;
	// Normal terrain speeds can be below the native stuck threshold. Keep the
	// original player/strategic order until arrival or replacement.
	MoveFailCondition.StuckTimeLimit = 0.0f;


	for (const FRTSMoveNavigationBatch& Batch : Batches)
	{
		if (Batch.Entities.IsEmpty()) continue;
		FMBMoveGoal Goal;
		Goal.GoalType = EMBMoveGoalType::Location;
		if (bAbsolutePos)
		{
			Goal.GoalZMode = EMBGoalZMode::Absolute;
		}
		if (!Batch.GoalLocations.IsEmpty())
		{
			Goal.Locations = Batch.GoalLocations;
			// Native tasks reuse the last slot when fewer goals are supplied. | 对齐原生任务的末点复用规则。
			Goal.Locations.SetNum(FMath::Min(Goal.Locations.Num(), Batch.Entities.Num()));
			const FVector LastGoal = Goal.Locations.Last();
			while (Goal.Locations.Num() < Batch.Entities.Num()) Goal.Locations.Add(LastGoal);
		}
		else if (bUseFormation && bSharedFormationCenter)
		{
			Goal.Locations.Reserve(Batch.Entities.Num());
			for (const FEntityHandle& Entity : Batch.Entities)
			{
				const FVector* Slot = SharedFormationByEntity.Find(Entity);
				Goal.Locations.Add(Slot ? *Slot : Batch.Goal);
			}
		}
		else if (!bUseFormation || !BuildFormationLocations(Batch.Entities, Batch.Goal, Goal.Locations))
		{
			Goal.Locations.Init(Batch.Goal, Batch.Entities.Num());
		}

		UE_LOG(LogRTSCommand, Verbose, TEXT("Move command batch: Units=%d Navigation=%s Layer=%d Goals=%d"),
			Batch.Entities.Num(), GetNavigationModeName(Batch.Navigation.Mode), Batch.Navigation.FlowFieldLayer.LayerID,
			Goal.Locations.Num());

		// Direct project tasks rely on the project's movement processor. Absolute Z and
		// other navigation modes require the native task. | 项目 Direct 任务依赖项目处理器，绝对高度及其他导航模式用原生任务。
		UMassBattleBPTaskAgentsMoveTo* MoveTask = nullptr;
		bool bUseProjectTask = Batch.Navigation.Mode == ENavMode::Direct && !bAbsolutePos;
#if WITH_RTS_MASS_BATTLE_SYSTEM
		bUseProjectTask &= bHasProvider;
#endif
		if (bUseProjectTask)
		{
			MoveTask = URTSAgentsMoveToTask::Create(
				WorldContext, Batch.Entities, Goal, Batch.Navigation, MoveFailCondition, bCanInterrupt);
		}
		else
		{
#if WITH_RTS_MASS_BATTLE_SYSTEM
			MoveTask = UMassBattleBPTaskAgentsMoveTo::AgentsMoveTo(
				WorldContext, Batch.Entities, Goal, Batch.Navigation, MoveFailCondition, bCanInterrupt, Viz);
#else
			MoveTask = UMassBattleBPTaskAgentsMoveTo::AgentsMoveTo(
				WorldContext, Batch.Entities, MoveTemp(Goal), Batch.Navigation, MoveFailCondition, bCanInterrupt);
#endif
		}
		if (MoveTask)
		{
#if WITH_RTS_MASS_BATTLE_SYSTEM
			// Only successful batches contribute to the HUD target. | 只登记已创建任务的批次。
			ArrowEntities.Append(Batch.Entities);
			ArrowLocations.Append(Goal.Locations);
#endif
			if (QueueOwner)
			{
				MoveTask->OnAgentSuccess.AddDynamic(QueueOwner, &URTSCommandSubsystem::HandleMoveTaskResolved);
				MoveTask->OnAgentFail.AddDynamic(QueueOwner, &URTSCommandSubsystem::HandleMoveTaskResolved);
				MoveTask->OnAgentTransfer.AddDynamic(QueueOwner, &URTSCommandSubsystem::HandleMoveTaskTransferred);
			}
			MoveTasks.Add(MoveTask);
			TaskBatches.Add(&Batch);
		}
	}
	if (MoveTasks.IsEmpty()) return false;
#if WITH_RTS_MASS_BATTLE_SYSTEM
	UMassBattleSystemFuncLib::RecordGroupMoveTargetsByEntity(WorldContext, ArrowEntities, ArrowLocations);
#endif
	// The whole accepted batch is known before binding a business observer,
	// including tasks that can finish synchronously during Activate.
	if (TasksPrepared) TasksPrepared(MoveTasks, nullptr);
	for (int32 TaskIndex = 0; TaskIndex < MoveTasks.Num(); ++TaskIndex)
	{
		UMassBattleBPTaskAgentsMoveTo* MoveTask = MoveTasks[TaskIndex];
		const FRTSMoveNavigationBatch& Batch = *TaskBatches[TaskIndex];
		if (QueueOwner)
		{
			for (const FEntityHandle& Entity : Batch.Entities)
			{
				QueueOwner->OwnedMoveTaskIds.Add(Entity, MoveTask->GetTaskID());
				QueueOwner->ActiveQueuedLocationEntities.Add(Entity);
			}
		}
		MoveTask->Activate();
		FRTSMoveNavigationProviderRegistry::NotifyBatchActivated(WorldContext, Batch);
	}
	return true;
}

bool URTSCommandSubsystem::IssueAttackTarget(UObject* WorldContext,
	const TArray<FEntityHandle>& SelectedEntities, FEntityHandle TargetHandle,
	const FRTSCommandTasksPrepared& TasksPrepared, bool bTargetBehaviorsCanInterrupt)
{
	if (!UMassAPIFuncLib::IsValid(WorldContext, TargetHandle)) return false;
	UMassBattleBPTaskAgentsChaseAttack* ChaseTask = nullptr;
#if WITH_RTS_MASS_BATTLE_SYSTEM
	if (!FRTSMoveNavigationProviderRegistry::HasProvider(WorldContext))
	{
		// Keep the right-click chase timeout and its larger reticle. | 保留右键追击的超时与较大目标环。
		const bool bSelectionOrder = WorldContext->IsA<URTSSelectionSubsystem>()
			|| WorldContext->IsA<URTSCommandParamPicker>();
		FMBMoveFailCondition ChaseFailCondition;
		ChaseFailCondition.StuckTimeLimit = bSelectionOrder ? 6.f : 0.f;
		if (bSelectionOrder) ChaseFailCondition.StuckVelocityThreshold = 100.f;
		const FAgentTaskVisualizationConfig Viz = MakeOrderVisualization(
			WorldContext, FColor::Red, bSelectionOrder ? 200.f : 100.f);
		ChaseTask = UMassBattleBPTaskAgentsChaseAttack::AgentsChaseAttack(
			WorldContext, SelectedEntities, TargetHandle, bTargetBehaviorsCanInterrupt, ChaseFailCondition, Viz);
	}
	else
#endif
	{
		ChaseTask = URTSAgentsChaseAttackTask::Create(
			WorldContext, SelectedEntities, TargetHandle, bTargetBehaviorsCanInterrupt);
	}
	if (ChaseTask)
	{
		if (TasksPrepared) TasksPrepared({}, ChaseTask);
		ChaseTask->Activate();
		FRTSMoveNavigationProviderRegistry::BindChaseTaskNavigation(
			WorldContext, SelectedEntities, TargetHandle, ChaseTask->GetTaskID());
		return true;
	}
	return false;
}

void URTSCommandSubsystem::IssueCommandWithEntityTarget(FGameplayTag Tag, const FEntityHandle& TargetEntity)
{
	ExecuteCommand(Tag, GetSelectedMassEntities(), nullptr, TargetEntity, false);
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSOrderFlagsTest, "Winyunq.RTSInputSystem.Orders.QueueFlags",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRTSOrderFlagsTest::RunTest(const FString&)
{
	TestEqual(TEXT("Ordinary orders keep their wire value"), EncodeOrderFlags(false, false, false, false), 0);
	TestEqual(TEXT("Append keeps its wire value"), EncodeOrderFlags(true, false, false, false), 1);
	for (const bool bAbsolute : {false, true})
	{
		for (const bool bLoop : {false, true})
		{
			const int32 First = EncodeOrderFlags(true, bAbsolute, bLoop, true);
			TestTrue(TEXT("A fresh route is valid"), ValidateOrderFlags(First, true));
			TestEqual(TEXT("Following points append"), First & ~OrderReplaceQueue, EncodeOrderFlags(true, bAbsolute, bLoop, false));
			TestFalse(TEXT("No replacement without a destination"), ValidateOrderFlags(First, false));
			TestFalse(TEXT("No replacement outside a queue"), ValidateOrderFlags(First & ~OrderQueued, true));
		}
	}
	TestFalse(TEXT("Unknown flags remain rejected"), ValidateOrderFlags(OrderFlagsMask + 1, true));
	return true;
}
#endif
