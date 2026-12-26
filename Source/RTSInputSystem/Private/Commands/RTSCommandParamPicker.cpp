// Copyright Winyunq, 2026. All Rights Reserved.

#include "Commands/RTSCommandParamPicker.h"

#include "Engine/World.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/PlayerController.h"
#include "RTSInputRouter.h"
#include "RTSSelectionSubsystem.h"
#include "MassAPISubsystem.h"
#include "FuncLibs/MassBattleFuncLib.h"
#include "Fragments/Patrol.h"
#include "Fragments/Scatter.h"
#include "Fragments/Move.h"
#include "Fragments/Transform.h"
#include "Fragments/Reinforce.h"
#include "Subsystems/MassBattleNetworkSubsystem.h"
#include "Subsystems/MassBattleSubsystem.h"
#include "RTSOrderEligibility.h"
#include "RTSInputPanelSettings.h"
#include "RTSCommandSubsystem.h"
#include "RTSInputState.h"
#include "FuncLibs/MassBattleFormationAlgorithms.h"
#if WITH_RTS_MASS_BATTLE_SYSTEM
#include "VarSystem/MassBattleGlobalVarFunctionLibrary.h"
#endif

uint32 URTSCommandParamPicker::PreviewBatchIdCounter = 0;

namespace
{
	void RecordPickerCommand(UWorld* World, UMassAPISubsystem& Mass, const FEntityHandle& Agent)
	{
#if __has_include("Fragments/Communication.h")
		if (const auto* Battle = UMassBattleSubsystem::GetPtr(World))
		{
			if (auto* Radio = Mass.GetFragmentPtr<FCommunication>(Agent))
			{
				Radio->RecordCommand(static_cast<float>(Battle->GetSimulationTime()));
			}
		}
#endif
	}
}



/** 拖动阈值：超过该屏幕像素距离视为拖拽定范围。 */
#define SCREEN_MOVE_THRES_HOLD_PIXELS 5.0f

URTSCommandParamPicker::URTSCommandParamPicker()
{
	// 追击/攻击/机动/机动攻击的预览线每帧刷新（TickComponent 里 RebuildPreview），
	// 不依赖鼠标移动事件——选中实体自身在移动时连线也能跟着动。
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
}

void URTSCommandParamPicker::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (bPicking)
	{
		switch (PickingCommandType)
		{
		case EBehaviorState::Chase:
		case EBehaviorState::Attack:
		case EBehaviorState::Move:
		case EBehaviorState::MoveAttack:
			RebuildPreview();
			break;
		default:
			break;
		}
	}
	m_LastCheckTime += DeltaTime;
	if (bPicking && m_LastCheckTime > 1)
	{
		m_LastCheckTime = 0;
		if (GetSelectedEntities().IsEmpty())
		{
			EndPick(false);
		}
	}
}

void URTSCommandParamPicker::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ClearPreview();
	Super::EndPlay(EndPlayReason);
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 开始 / 停止拾取
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

bool URTSCommandParamPicker::BeginPick(EBehaviorState CommandType)
{
	if (bQueueEnabled && CommandType != EBehaviorState::Move && CommandType != EBehaviorState::MoveAttack && CommandType != EBehaviorState::Idle)
	{
		return false;
	}
	if (bPicking && CommandType == PickingCommandType)
	{
		EndPick(false);
		return false;
	}

	// 没有任何选中实体时指令无处下发，直接拒绝进入拾取。
	if (GetSelectedEntities().IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Cannot start picking command %d: no selected entities."),
			static_cast<int32>(CommandType));
		return false;
	}

	// Radius and autonomous support are fragment edits, not location commands.
	// A network client must never apply these edits outside command execution.
	if ((CommandType == EBehaviorState::Patrol || CommandType == EBehaviorState::Scatter
		|| CommandType == EBehaviorState::Reinforce) && UMassBattleNetworkSubsystem::IsOffLockstep(this)) return false;

	if (CommandType == EBehaviorState::Idle || CommandType == EBehaviorState::Reinforce)
	{
		// Neither action needs a cursor target. Clear the previous gesture, including all waypoints.
		if (bPicking) EndPick(false);
		if (CommandType == EBehaviorState::Idle) return IssueStopToSelection() > 0;

		UWorld* World = GetWorld();
		UMassAPISubsystem* Mass = World ? UMassAPISubsystem::GetPtr(World) : nullptr;
		if (!Mass) return false;
		TArray<FEntityHandle> Accepted;
		for (const FEntityHandle& Agent : GetSelectedEntities())
		{
			if (!CanReceiveRTSOrder(*Mass, Agent)) continue;
			const FReinforce* Config = Mass->GetFragmentPtr<FReinforce>(Agent);
			if (Config && Config->bEnable && Mass->HasFragment<FReinforcing>(Agent)
				&& UMassBattleFuncLib::SwitchAgentBehavior(World, Agent, EBehaviorState::Reinforce))
			{
				Accepted.Add(Agent);
				RecordPickerCommand(World, *Mass, Agent);
			}
		}
		if (!Accepted.IsEmpty()) URTSCommandSubsystem::ClearQueuedLocationCommands_S(this, Accepted);
		return !Accepted.IsEmpty();
	}

	bPicking = true;
	switch (CommandType)
	{
	case EBehaviorState::Patrol:
		PatrolPick.Reset();
		break;
	case EBehaviorState::Scatter:
		ScatterPick.Reset();
		break;
	case EBehaviorState::Chase:
	case EBehaviorState::Attack:
		// Attack 与 Chase 同构：点选敌方实体后走同一条 ChaseAttack 流水线，
		// 任务在进入攻击范围后由行为处理器自动切入 Attack 状态。
		ChasePick.Reset();
		break;
	case EBehaviorState::Move:
	case EBehaviorState::MoveAttack:
		// 队列模式使用另一套多次拾取 + 双击下发的逻辑。
		if (bQueueEnabled)
		{
			if (PickingCommandType != EBehaviorState::Move && PickingCommandType != EBehaviorState::MoveAttack)
			{
				MoveQueuePick.Reset();		//队列模式允许在移动和移动攻击之间切换
			}
			SampleMoveQueueAirAltitude();
		}

		break;
	default:
		break;
	}
	PickingCommandType = CommandType;

	OnPickingStateChanged.Broadcast(PickingCommandType);

	ClearPreview();

	return true;
}

void URTSCommandParamPicker::EndPick(bool bCompleted)
{
	if (!bPicking)
	{
		return;
	}

	if (!bCompleted)
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Picking canceled (%d)."),
			static_cast<int32>(PickingCommandType));
	}

	ClearPreview();

	bPicking = false;
	PickingCommandType = EBehaviorState::Idle;
	PatrolPick.Reset();
	ScatterPick.Reset();
	ChasePick.Reset();
	MoveQueuePick.Reset();

	OnPickingStateChanged.Broadcast(PickingCommandType);
}

bool URTSCommandParamPicker::StopPicking()
{
	if (!bPicking)
	{
		return false;
	}
	EndPick(false);
	return true;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 队列 / 循环开关
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

bool URTSCommandParamPicker::SetQueueEnabled(bool bEnabled)
{
	bQueueEnabled = bEnabled;

	if (bQueueEnabled && bPicking && PickingCommandType != EBehaviorState::Move && PickingCommandType != EBehaviorState::MoveAttack)
	{
		EndPick(false);
	}
	else
	{
		SampleMoveQueueAirAltitude();
	}

	// 循环依赖队列：队列关掉时循环没有承载对象，连带清掉，两个开关保持一致的下限。
	if (!bQueueEnabled)
	{
		bLoopEnabled = false;
		MoveQueuePick.Reset();
	}
	return bQueueEnabled;
}

bool URTSCommandParamPicker::SetLoopEnabled(bool bEnabled)
{
	// 队列未开启时循环不可用：拒绝写入而不是静默改成 false——调用方（面板）在
	// 队列未开启时本来就该禁用这个开关，真传进来属于异常路径，返回 false 暴露它。
	if (!bQueueEnabled)
	{
		return false;
	}
	bLoopEnabled = bEnabled;
	return bLoopEnabled;
}

bool URTSCommandParamPicker::StartPickingPatrol()   { return BeginPick(EBehaviorState::Patrol); }
bool URTSCommandParamPicker::StartPickingChase()    { return BeginPick(EBehaviorState::Chase); }
bool URTSCommandParamPicker::StartPickingAttack()   { return BeginPick(EBehaviorState::Attack); }
bool URTSCommandParamPicker::StartPickingReinforce(){ return BeginPick(EBehaviorState::Reinforce); }
bool URTSCommandParamPicker::StartPickingScatter()  { return BeginPick(EBehaviorState::Scatter); }
bool URTSCommandParamPicker::StartPickingMove()     { return BeginPick(EBehaviorState::Move); }
bool URTSCommandParamPicker::StartPickingMoveAttack(){ return BeginPick(EBehaviorState::MoveAttack); }
bool URTSCommandParamPicker::StartPickingStop() { return BeginPick(EBehaviorState::Idle); }

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 光标查询与选中实体
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

bool URTSCommandParamPicker::QueryCursorWorldLocation(FVector& OutLocation) const
{
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC)
	{
		return false;
	}

	FHitResult Hit;
	PC->GetHitResultUnderCursor(ECC_Visibility, /*bTraceComplex=*/false, Hit);
	if (!Hit.bBlockingHit)
	{
		return false;
	}

	OutLocation = Hit.Location;
	return true;
}

bool URTSCommandParamPicker::QueryCursorScreenPosition(FVector2D& OutScreenPosition) const
{
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC)
	{
		return false;
	}
	float X = 0.0f;
	float Y = 0.0f;
	if (!PC->GetMousePosition(X, Y))
	{
		return false;
	}
	OutScreenPosition = FVector2D(X, Y);
	return true;
}

TArray<FEntityHandle> URTSCommandParamPicker::GetSelectedEntities() const
{
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	const ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
	if (URTSSelectionSubsystem* Selection = LocalPlayer
		? LocalPlayer->GetSubsystem<URTSSelectionSubsystem>()
		: nullptr)
	{
#if WITH_RTS_MASS_BATTLE_SYSTEM
		const URTSInputRouter* Router = PC->FindComponentByClass<URTSInputRouter>();
		if (Router && Router->UsesExternalInputSetup()
			&& !UMassBattleGlobalVarFunctionLibrary::GetCanAcceptOrder(this)) return {};
#endif
		return Selection->GetControllableSelectedEntities();
	}
	return {};
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 输入入口
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSCommandParamPicker::HandlePointerMoved()
{
	if (!bPicking)
	{
		return ;
	}
	switch (PickingCommandType)
	{
	case EBehaviorState::Patrol:
		HandlePatrolPointerMoved();
		break;
	case EBehaviorState::Scatter:
		HandleScatterPointerMoved();
		break;
	case EBehaviorState::Chase:
	case EBehaviorState::Attack:
		HandleChasePointerMoved();
		break;
	case EBehaviorState::Move:
	case EBehaviorState::MoveAttack:
		// 队列模式走多次拾取 + 双击下发的另一套输入逻辑。
		if (bQueueEnabled)
		{
			if (MoveQueuePick.AltitudeAdjustingIndex >= 0)
			{
				// 高度调整模式：光标移动只改被调整球的高度。
				HandleMoveQueueAltitudeAdjusting();
			}
			else
			{
				// 常规拾取：先做空中球悬停命中（驱动高亮），再刷新预览。
				UpdateMoveQueueAirHover();
				HandleMoveQueuePointerMoved();
			}
		}
		else
		{
			HandleMovePointerMoved();
		}
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandleLeftPressed()
{
	if (!bPicking)
	{
		return ;
	}

	// 以下为专属拾取流程，按指令类型分发。
	switch (PickingCommandType)
	{
	case EBehaviorState::Patrol:
		HandlePatrolLeftPressed();
		break;
	case EBehaviorState::Scatter:
		HandleScatterLeftPressed();
		break;
	case EBehaviorState::Chase:
	case EBehaviorState::Attack:
		HandleChaseLeftPressed();
		break;
	case EBehaviorState::Move:
	case EBehaviorState::MoveAttack:
		// 队列模式走多次拾取 + 双击下发的另一套输入逻辑。
		if (bQueueEnabled)
		{
			// 高度调整模式中：左键按下不产生新点 / 不触发双击，直接消费。
			if (MoveQueuePick.AltitudeAdjustingIndex >= 0)
			{
				break;
			}
			// 先刷新悬停命中（PointerMoved 可能晚于本次按下位置），点到空中球则
			// 拦截本次左键，进入该球的高度调整模式。
			UpdateMoveQueueAirHover();
			if (MoveQueuePick.HoveredAirPointIndex >= 0)
			{
				MoveQueuePick.AltitudeAdjustingIndex = MoveQueuePick.HoveredAirPointIndex;
				FVector2D CursorScreen = FVector2D::ZeroVector;
				QueryCursorScreenPosition(CursorScreen);
				MoveQueuePick.AltitudeAdjustStartCursorY = CursorScreen.Y;
				MoveQueuePick.AltitudeAdjustStartAltitude =
					MoveQueuePick.TargetPoints[MoveQueuePick.AltitudeAdjustingIndex].AirAltitude;
				break;
			}
			HandleMoveQueueLeftPressed();
		}
		else
		{
			HandleMoveLeftPressed();
		}
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandleLeftTriggered()
{
	if (!bPicking)
	{
		return;
	}

	switch (PickingCommandType)
	{
	case EBehaviorState::Patrol:
		HandlePatrolLeftTriggered();
		break;
	case EBehaviorState::Scatter:
		HandleScatterLeftTriggered();
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandleLeftReleased()
{
	if (!bPicking)
	{
		return;
	}

	switch (PickingCommandType)
	{
	case EBehaviorState::Move:
	case EBehaviorState::MoveAttack:
		// 队列模式：高度调整中左键抬起 = 定稿新高度并退出调整模式。
		if (bQueueEnabled && MoveQueuePick.AltitudeAdjustingIndex >= 0)
		{
			HandleMoveQueueAltitudeAdjustEnd();
			break;
		}
		break;
	case EBehaviorState::Patrol:
		HandlePatrolLeftReleased();
		break;
	case EBehaviorState::Scatter:
		HandleScatterLeftReleased();
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandleRightPressed()
{
	if (!bPicking)
	{
		return ;
	}
	// 右键约定为取消（含巡逻第二次点击前的取消）。
	EndPick(false);
}

bool URTSCommandParamPicker::HandleKeyDown(FKey Key, bool bIsRepeat)
{
	if (!bPicking)
	{
		return false;
	}
	if (Key == EKeys::Escape)
	{
		// Esc 取消拾取。
		(void)bIsRepeat;
		EndPick(false);
		return true;
	}
	return false;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 巡逻拾取状态机
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSCommandParamPicker::HandlePatrolPointerMoved()
{
	if (PatrolPick.Stage == 1)
	{
		FVector CursorWorld;
		if (QueryCursorWorldLocation(CursorWorld))
		{
			PatrolPick.Radius = FVector::Dist2D(CursorWorld, PatrolPick.Center);
			RebuildPreview();
		}
	}
}

void URTSCommandParamPicker::HandlePatrolLeftPressed()
{
	FVector CursorWorld;
	if (!QueryCursorWorldLocation(CursorWorld))
	{
		return ;
	}

	QueryCursorScreenPosition(PatrolPick.PressScreenPosition);
	PatrolPick.bMovedBeyondThreshold = false;

	switch (PatrolPick.Stage)
	{
	case 0:
		// 第一次点击：录入巡逻圆心。
		PatrolPick.Center = CursorWorld;
		PatrolPick.Stage = 1;
		RebuildPreview();
		break;
	case 1:
		// 第二次点击（纯点击路径）：以点击位置与圆心确定范围并下发。
		PatrolPick.Radius = FVector::Dist2D(CursorWorld, PatrolPick.Center);
		IssuePatrolToSelection(PatrolPick.Center, PatrolPick.Radius);
		EndPick(true);
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandlePatrolLeftTriggered()
{
	if (PatrolPick.Stage != 1)
	{
		return ;
	}

	FVector2D CursorScreen;
	if (!PatrolPick.bMovedBeyondThreshold && QueryCursorScreenPosition(CursorScreen)
		&& FVector2D::Distance(CursorScreen, PatrolPick.PressScreenPosition) > SCREEN_MOVE_THRES_HOLD_PIXELS )
	{
		PatrolPick.bMovedBeyondThreshold = true;
	}
	if (PatrolPick.bMovedBeyondThreshold)
	{
		// 拖拽中：实时以光标定半径预览。
		HandlePointerMoved();
	}
}

void URTSCommandParamPicker::HandlePatrolLeftReleased()
{
	if (PatrolPick.Stage != 1 || !PatrolPick.bMovedBeyondThreshold)
	{
		return ;
	}

	// 拖拽路径：抬起时以当前光标与圆心定范围并下发。
	FVector CursorWorld;
	if (QueryCursorWorldLocation(CursorWorld))
	{
		PatrolPick.Radius = FVector::Dist2D(CursorWorld, PatrolPick.Center);
	}
	IssuePatrolToSelection(PatrolPick.Center, PatrolPick.Radius);
	EndPick(true);
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 巡逻下发
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

int32 URTSCommandParamPicker::IssuePatrolToSelection(const FVector& Center, float Radius)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}

	const TArray<FEntityHandle> Agents = GetSelectedEntities();
	if (Agents.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Patrol issued with empty selection; nothing to do."));
		return 0;
	}

	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(World);
	if (!Mass)
	{
		return 0;
	}

	// 巡逻范围 X=最小值 Y=最大值；拾取只给一个半径，两点都取它。
	const FVector2f PatrolRange(FMath::Max(1.0f, Radius), FMath::Max(1.0f, Radius));

	if (UMassBattleNetworkSubsystem::IsOffLockstep(World)) return 0;
	TArray<FEntityHandle> Accepted;
	for (const FEntityHandle& Agent : Agents)
	{
		if (!CanReceiveRTSOrder(*Mass, Agent)) continue;
		FPatrol* Patrol = Mass->GetFragmentPtr<FPatrol>(Agent);
		const FMove* Move = Mass->GetFragmentPtr<FMove>(Agent);
		// 1.20 can omit the patrol pair entirely. An unsupported switch falls back to Idle.
		if (!Patrol || !Patrol->bEnable || !Move || !Move->bEnable || !Mass->HasFragment<FPatrolling>(Agent)) continue;
		const FPatrol Previous = *Patrol;
		Patrol->OriginMode = EPatrolOriginMode::Custom;
		Patrol->Origin = Center;
		Patrol->PatrolRange = PatrolRange;
		if (!UMassBattleFuncLib::SwitchAgentBehavior(World, Agent, EBehaviorState::Patrol))
		{
			if (FPatrol* Restored = Mass->GetFragmentPtr<FPatrol>(Agent)) *Restored = Previous;
			continue;
		}
		if (FBehavior* Behavior = Mass->GetFragmentPtr<FBehavior>(Agent))
		{
			Behavior->OnPatrolRoundEnd = EBehaviorChoice::Patrol;
			Behavior->OnLostTarget = EBehaviorChoice::Patrol;
			Behavior->OnReturnFinish = EBehaviorChoice::Patrol;
		}
		Accepted.Add(Agent);
		RecordPickerCommand(World, *Mass, Agent);
	}
	if (!Accepted.IsEmpty()) URTSCommandSubsystem::ClearQueuedLocationCommands_S(this, Accepted);
	const int32 IssuedCount = Accepted.Num();
	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Patrol issued to %d/%d units (center %s, radius %.1f)."),
		IssuedCount, Agents.Num(), *Center.ToString(), Radius);
	return IssuedCount;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 散开拾取状态机
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSCommandParamPicker::HandleScatterPointerMoved()
{
	if (ScatterPick.Stage == 1)
	{
		FVector CursorWorld;
		if (QueryCursorWorldLocation(CursorWorld))
		{
			ScatterPick.Radius = FVector::Dist2D(CursorWorld, ScatterPick.Center);
			RebuildPreview();
		}
	}
}

void URTSCommandParamPicker::HandleScatterLeftPressed()
{
	FVector CursorWorld;
	if (!QueryCursorWorldLocation(CursorWorld))
	{
		return ;
	}

	QueryCursorScreenPosition(ScatterPick.PressScreenPosition);
	ScatterPick.bMovedBeyondThreshold = false;

	switch (ScatterPick.Stage)
	{
	case 0:
		// 第一次点击：录入散开圆心。
		ScatterPick.Center = CursorWorld;
		ScatterPick.Stage = 1;
		RebuildPreview();
		break;
	case 1:
		// 第二次点击（纯点击路径）：以点击位置与圆心确定范围并下发。
		ScatterPick.Radius = FVector::Dist2D(CursorWorld, ScatterPick.Center);
		IssueScatterToSelection(ScatterPick.Center, ScatterPick.Radius);
		EndPick(true);
		break;
	default:
		break;
	}
}

void URTSCommandParamPicker::HandleScatterLeftTriggered()
{
	if (ScatterPick.Stage != 1)
	{
		return ;
	}

	FVector2D CursorScreen;
	if (!ScatterPick.bMovedBeyondThreshold && QueryCursorScreenPosition(CursorScreen)
		&& FVector2D::Distance(CursorScreen, ScatterPick.PressScreenPosition) > SCREEN_MOVE_THRES_HOLD_PIXELS )
	{
		ScatterPick.bMovedBeyondThreshold = true;
	}
	if (ScatterPick.bMovedBeyondThreshold)
	{
		// 拖拽中：实时以光标定半径预览。
		HandlePointerMoved();
	}
}

void URTSCommandParamPicker::HandleScatterLeftReleased()
{
	if (ScatterPick.Stage != 1 || !ScatterPick.bMovedBeyondThreshold)
	{
		return ;
	}

	// 拖拽路径：抬起时以当前光标与圆心定范围并下发。
	FVector CursorWorld;
	if (QueryCursorWorldLocation(CursorWorld))
	{
		ScatterPick.Radius = FVector::Dist2D(CursorWorld, ScatterPick.Center);
	}
	IssueScatterToSelection(ScatterPick.Center, ScatterPick.Radius);
	EndPick(true);
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 散开下发
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

int32 URTSCommandParamPicker::IssueScatterToSelection(const FVector& Center, float Radius)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}

	const TArray<FEntityHandle> Agents = GetSelectedEntities();
	if (Agents.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Scatter issued with empty selection; nothing to do."));
		return 0;
	}
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(World);
	if (!Mass)
	{
		return 0;
	}

	// 以拾取的圆心为散开基准点（XY 有效，Z 由各单位自身高度决定），并把拾取半径写入
	// 各单位的 FScatter::ScatterRadius —— 拾取范围同时表达"以哪里为中心散"和"散多远"。
	// 超时按公式「(当前位置到圆心的直线距离 + 散开半径) / 移动速度 * 2」逐单位估算，
	// 只放大不缩小（半径变大后老的 MaxScatterTime 会把半路单位强制切回 Idle）。
	// 配置写入不依赖行为状态，先写后下发均可；散开到位 / 超时后行为层自动回 Idle。
	const float ScatterRadius = FMath::Max(1.0f, Radius);
	if (UMassBattleNetworkSubsystem::IsOffLockstep(World)) return 0;
	TArray<FEntityHandle> Eligible;
	for (const FEntityHandle& Agent : Agents)
	{
		if (!CanReceiveRTSOrder(*Mass, Agent)) continue;
		const FScatter* Scatter = Mass->GetFragmentPtr<FScatter>(Agent);
		const FMove* Move = Mass->GetFragmentPtr<FMove>(Agent);
		if (Scatter && Scatter->bEnable && Move && Move->bEnable && Mass->HasFragment<FScattering>(Agent))
		{
			Eligible.Add(Agent);
		}
	}

	const int32 Switched = UMassBattleFuncLib::ScatterAgentsAround(World, Eligible, Center);
	if (Switched == 0) return 0;
	for (const FEntityHandle& Agent : Eligible)
	{
		if (!Mass->HasFlag(Agent, static_cast<EEntityFlags>(EBattleFlags::Scattering))) continue;
		FScatter& Scatter = Mass->GetFragmentRef<FScatter>(Agent);
		Scatter.ScatterRadius = ScatterRadius;
		const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent);
		const float Distance = Locating ? FVector::Dist(Locating->Location, Center) : ScatterRadius;
		const float Speed = FMath::Max(1.0f, Mass->GetFragmentRef<FMove>(Agent).XY.MoveSpeed);
		Scatter.MaxScatterTime = FMath::Max(Scatter.MaxScatterTime, (Distance + ScatterRadius) / Speed * 2.0f);
	}
	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Scatter issued to %d/%d units (center %s, picked radius %.1f)."),
		Switched, Agents.Num(), *Center.ToString(), Radius);
	return Switched;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 停止下发
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

int32 URTSCommandParamPicker::IssueStopToSelection()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return 0;
	}

	const TArray<FEntityHandle> Agents = GetSelectedEntities();
	if (Agents.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Stop issued with empty selection; nothing to do."));
		return 0;
	}

	// 与 RL 命令层的 Stop 语义保持一致（MassBattleAgentFuncLib::ExecuteRlCommand 的 Stop 分支）：
	// StopAgentsAllMovement 清速度/旗标/任务占用并停所有移动，再把 FMoving.Goal 钉到当前位置，
	// 避免启用了 FReturn 的单位被残留目标拉回"停止无效、继续走完旧目标"的状态。
	const auto Stop = FGameplayTag::RequestGameplayTag(TEXT("RTS.Command.Stop"), false);
	const int32 StoppedCount = URTSCommandSubsystem::IssueCommandForEntities(this, Stop, Agents) ? Agents.Num() : 0;
	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Stop issued to %d/%d units."), StoppedCount, Agents.Num());
	return StoppedCount;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 追击拾取状态机
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSCommandParamPicker::HandleChasePointerMoved()
{
	// 悬停探测 + 实时预览：从所有选中实体到光标的连线，悬停敌方实体时变绿。
	FEntityHandle Hostile;
	ChasePick.bHoveringHostile = QueryHostileEntityUnderCursor(Hostile);
	if (ChasePick.bHoveringHostile)
	{
		ChasePick.HoveredEntity = Hostile;
	}
	ChasePick.PreviewLineColor = ChasePick.bHoveringHostile
		? FLinearColor(0.2f, 1.0f, 0.3f, 1.0f)
		: FLinearColor(1.0f, 0.2f, 0.2f, 1.0f);
	RebuildPreview();
}

void URTSCommandParamPicker::HandleChaseLeftPressed()
{
	// 左键只认敌方实体：未点到则继续等待，不结束拾取。
	FEntityHandle Hostile;
	if (!QueryHostileEntityUnderCursor(Hostile))
	{
		return;
	}

	IssueChaseToSelection(Hostile);
	EndPick(true);
}

bool URTSCommandParamPicker::QueryHostileEntityUnderCursor(FEntityHandle& OutEntity) const
{
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	const ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
	const URTSSelectionSubsystem* Selection = LocalPlayer
		? LocalPlayer->GetSubsystem<URTSSelectionSubsystem>()
		: nullptr;
	if (!PC || !PC->PlayerCameraManager || !Selection)
	{
		return false;
	}

	FVector2D Mouse = FVector2D::ZeroVector;
	if (!PC->GetMousePosition(Mouse.X, Mouse.Y))
	{
		return false;
	}

	// 与 RTSSelector 的敌方实体探测同套路：光标一小片方形区域反投影成视野射线，
	// 用 ViewTraceForAgents 查询 Mass 实体；命中的实体不可控（非己方）即视为敌方。
	const URTSInputPanelSettings* Settings = GetDefault<URTSInputPanelSettings>();
	const float Half = FMath::Clamp(
		Settings ? Settings->SelectionClickHalfSizePixels : 3.f,
		1.f, 12.f);
	const FVector2D Corners[4] =
	{
		Mouse + FVector2D(-Half, -Half),
		Mouse + FVector2D(-Half, Half),
		Mouse + FVector2D(Half, Half),
		Mouse + FVector2D(Half, -Half)
	};

	FViewTracePoints TP;
	TP.ViewPoint = PC->PlayerCameraManager->GetCameraLocation();
	for (const FVector2D& Corner : Corners)
	{
		FVector Origin = FVector::ZeroVector;
		FVector Direction = FVector::ForwardVector;
		if (PC->DeprojectScreenPositionToWorld(Corner.X, Corner.Y, Origin, Direction))
		{
			TP.SelectionPoints.Add(Origin + Direction * 100000.f);
		}
	}
	if (TP.SelectionPoints.Num() != 4)
	{
		return false;
	}

	bool bHit = false;
	TArray<FTraceResult> Results;
	UMassBattleFuncLib::ViewTraceForAgents(
		this, bHit, Results, /*KeepCount=*/1, TP, /*bCheckObstacle=*/false,
		FVector::ZeroVector, 1.f, ESortMode::NearToFar, TP.ViewPoint);
	if (!bHit || Results.IsEmpty())
	{
		return false;
	}

	const FEntityHandle& HitEntity = Results[0].Entity;
	if (!HitEntity.IsSet() || Selection->IsEntityControllable(HitEntity))
	{
		return false;
	}

	OutEntity = HitEntity;
	return true;
}

int32 URTSCommandParamPicker::IssueChaseToSelection(const FEntityHandle& Target)
{
	UWorld* World = GetWorld();
	if (!World || !Target.IsSet())
	{
		return 0;
	}

	const TArray<FEntityHandle> Attackers = GetSelectedEntities();
	if (Attackers.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Chase issued with empty selection; nothing to do."));
		return 0;
	}

	const auto Attack = FGameplayTag::RequestGameplayTag(TEXT("RTS.Command.Attack"), false);
	const int32 IssuedCount = URTSCommandSubsystem::IssueCommandForEntities(this, Attack, Attackers, nullptr, Target)
		? Attackers.Num() : 0;
	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] %hs issued to %d units targeting entity %d/%d."),
		PickingCommandType == EBehaviorState::Attack ? "Attack" : "Chase",
		IssuedCount, Target.Index, Target.Serial);
	return IssuedCount;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 机动拾取状态机
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSCommandParamPicker::HandleMovePointerMoved()
{
	// 光标每动一次就重建预览：连线终点与球心都跟着光标走。
	RebuildPreview();
}

void URTSCommandParamPicker::HandleMoveLeftPressed()
{
	// 左键定目标点：点不到地面（天空等）时继续等待，不结束拾取。
	FVector Target;
	if (!QueryCursorWorldLocation(Target))
	{
		return;
	}

	IssueMoveToSelection(Target);
	EndPick(true);
}

int32 URTSCommandParamPicker::IssueMoveToSelection(const FVector& Target)
{
	const TArray<FEntityHandle> Agents = GetSelectedEntities();
	if (Agents.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Move issued with empty selection; nothing to do."));
		return 0;
	}

	// 下发路径与 RTSSelector 的右键移动一致（IssueCommandWithLocation → 命令层）。
	// 多个实体时逐实体随机偏移目标点，防止共享一个点挤在一起；单实体保持原点。
	// 下发走逐实体 IssueCommandForEntities（Move/MoveAttack 共用命令层流水线，
	// MoveAttack 命中 AttackTag 的地面分支即为可中断移动）。
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	const ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
	URTSSelectionSubsystem* Selection = LocalPlayer
		? LocalPlayer->GetSubsystem<URTSSelectionSubsystem>()
		: nullptr;
	if (!Selection)
	{
		return 0;
	}

	const FGameplayTag CommandTag = FGameplayTag::RequestGameplayTag(
		PickingCommandType == EBehaviorState::MoveAttack
			? FName(TEXT("RTS.Command.Attack"))
			: FName(TEXT("RTS.Command.Move")),
		/*ErrorIfNotFound=*/false);
	if (!CommandTag.IsValid())
	{
		return 0;
	}

	const bool bQueue = RTSInputState::IsShiftDown(PC);
	const bool bOffsetTargets = Agents.Num() > 1;

	// 偏移量按实体类型缩放：与右键编队路径（IssueMoveTo 的 BuildFormationLocations）同源，
	// 用每个实体自身碰撞体半径（ComputeAgentFormationRadius，FromCollider）决定散布圈大小——
	// 人（半径小）偏移小，坦克（半径大）偏移大。散布半径取编队槽距 2×半径×槽距系数，
	// 保证任意两个单位不会落在同一个点附近，与右键编队的间距一致。
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(GetWorld());
	const URTSInputPanelSettings* FormationSettings = RTSUnitTypeProtocol::GetSettings();
	const float PitchScale = FormationSettings
		? FMath::Max(FormationSettings->MoveFormationSlotPitchScale, 1.f)
		: 1.5f;

	int32 IssuedCount = 0;
	for (const FEntityHandle& Agent : Agents)
	{
		FVector AgentTarget = Target;
		if (bOffsetTargets)
		{
			float AgentRadius = 0.0f;
			if (Mass)
			{
				AgentRadius = UMassBattleFormationAlgorithms::ComputeAgentFormationRadius(
					Mass, Agent, EAgentBoundMode::FromCollider, 1.f);
			}
			// 半径取不到（句柄失效等）时退回编队路径的默认身位 34。
			const float ScatterRadius = 2.0f * FMath::Max(AgentRadius, 34.0f) * PitchScale;
			const FVector2D Offset = FMath::RandPointInCircle(ScatterRadius);
			AgentTarget += FVector(Offset.X, Offset.Y, 0.0f);
		}

		if (URTSCommandSubsystem::IssueCommandForEntities(
			this,
			CommandTag,
			{Agent},
			&AgentTarget,
			FEntityHandle(),
			bQueue))
		{
			++IssuedCount;
		}
	}

	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Move issued to %d/%d units (target %s, offset %d)."),
		IssuedCount, Agents.Num(), *Target.ToString(), bOffsetTargets ? 1 : 0);
	return IssuedCount;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 机动队列拾取状态机（bQueueEnabled == true 时的另一套逻辑）
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

namespace
{
	/** 双击判定：两次左键按下间隔小于该秒数且屏幕位置接近即视为双击。 */
	constexpr double MoveQueueDoubleClickSeconds = 0.35;
	/** 双击判定的屏幕位置容差（像素）。 */
	constexpr float MoveQueueDoubleClickScreenPixels = 24.0f;
}

void URTSCommandParamPicker::HandleMoveQueuePointerMoved()
{
	// 与单点模式一致：光标每动一次重建预览，连线终点跟光标走。
	RebuildPreview();
}

void URTSCommandParamPicker::HandleMoveQueueLeftPressed()
{
	// 点不到地面（天空等）时本次输入忽略，继续等待。
	FVector Target;
	if (!QueryCursorWorldLocation(Target))
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();
	FVector2D CursorScreen = FVector2D::ZeroVector;
	QueryCursorScreenPosition(CursorScreen);

	const bool bNearLastClick =
		FVector2D::Distance(CursorScreen, MoveQueuePick.LastClickScreenPosition) <= MoveQueueDoubleClickScreenPixels;
	const bool bDoubleClick =
		MoveQueuePick.LastClickTime > 0.0
		&& (Now - MoveQueuePick.LastClickTime) <= MoveQueueDoubleClickSeconds
		&& bNearLastClick;

	MoveQueuePick.LastClickTime = Now;
	MoveQueuePick.LastClickScreenPosition = CursorScreen;

	if (bDoubleClick)
	{
		if (MoveQueuePick.TargetPoints.Num() > 1)
		{
			MoveQueuePick.TargetPoints.Pop();		//移除最后一个元素，即排除双击的点位
			// 双击下发：只把双击之前已拾取的点位依次下发，双击点位本身不入队。
			IssueMoveQueueToSelection(MoveQueuePick.TargetPoints);
		}
		EndPick(true);
		return;
	}
	FMoveQueueTargetPoint targetPoint;
	targetPoint.Point = Target;
	targetPoint.Behaviors = PickingCommandType;
	targetPoint.AirAltitude = MoveQueuePick.MeanAltitude;
	// 非双击：录入一个新点位并刷新预览。
	MoveQueuePick.TargetPoints.Add(targetPoint);
	RebuildPreview();
}

/**
 * 每次录入点位时采样一次空中高度：统计选中实体中的飞行单位（FMove::bCanFly），
 * 取它们当前离地高度（FLocating::Location.Z - FMoving::CachedGroundZ）的平均值。
 * 没有飞行单位时清除空中层标记。飞行单位在空中持续移动，所以每次点击都重新采样，
 * 空中预览层始终反映最近一次采样时的空中高度。
 */
void URTSCommandParamPicker::SampleMoveQueueAirAltitude()
{
	MoveQueuePick.bHasAirLayer = false;
	MoveQueuePick.MeanAltitude = 0.0f;

	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(GetWorld());
	if (!Mass)
	{
		return;
	}

	float AltitudeSum = 0.0f;
	int32 FlyingCount = 0;
	for (const FEntityHandle& Agent : GetSelectedEntities())
	{
		const FMove* Move = Mass->GetFragmentPtr<FMove>(Agent);
		if (!Move || !Move->Z.bCanFly)
		{
			continue;
		}
		const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent);
		const FMoving* Moving = Mass->GetFragmentPtr<FMoving>(Agent);
		if (!Locating || !Moving)
		{
			continue;
		}
		AltitudeSum += FMath::Max(0.0f, Locating->Location.Z - Moving->CachedGroundZ);
		++FlyingCount;
	}

	if (FlyingCount > 0)
	{
		MoveQueuePick.bHasAirLayer = true;
		MoveQueuePick.MeanAltitude = AltitudeSum / static_cast<float>(FlyingCount);
	}
}

void URTSCommandParamPicker::UpdateMoveQueueAirHover()
{
	MoveQueuePick.HoveredAirPointIndex = -1;

	if (!MoveQueuePick.bHasAirLayer || MoveQueuePick.TargetPoints.IsEmpty())
	{
		return;
	}

	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC || !PC->PlayerCameraManager)
	{
		return;
	}

	FVector2D CursorScreen = FVector2D::ZeroVector;
	if (!PC->GetMousePosition(CursorScreen.X, CursorScreen.Y))
	{
		return;
	}

	// 空中球世界半径 40，与预览渲染的球体半径一致；按相机距离投影成屏幕像素容差。
	const float AirSphereRadius = 40.0f;
	const FVector CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
	float BestPixelDist = TNumericLimits<float>::Max();
	int32 BestIndex = -1;

	for (int32 Index = 0; Index < MoveQueuePick.TargetPoints.Num(); ++Index)
	{
		const FMoveQueueTargetPoint& Point = MoveQueuePick.TargetPoints[Index];
		const FVector AirCenter(
			Point.Point.X, Point.Point.Y, Point.Point.Z + Point.AirAltitude);

		FVector2D Projected;
		//FVector CameraDir;
		if (!PC->ProjectWorldLocationToScreen(AirCenter, Projected))
		{
			continue;
		}

		const float PixelDist = static_cast<float>(FVector2D::Distance(CursorScreen, Projected));
		// 球在屏幕上的半径：按其到相机的距离把世界半径换算为像素（近似，用垂直视场）。
		const float DistToCamera = FVector::Dist(CameraLocation, AirCenter);
		if (DistToCamera < 1.0f)
		{
			continue;
		}
		const float ScreenRadius = AirSphereRadius / DistToCamera
			/ FMath::Tan(FMath::DegreesToRadians(PC->PlayerCameraManager->GetFOVAngle()) * 0.5f);
		int32 ViewportX = 0;
		int32 ViewportY = 0;
		PC->GetViewportSize(ViewportX, ViewportY);
		// 投影像素 = tan(half-fov) 归一化坐标 ×（视口高一半），与 ProjectWorldLocationToScreen 同尺度。
		const float ScreenRadiusPixels = ScreenRadius * FMath::Max(ViewportY, 1) * 0.5f;
		// 命中容差放宽一点（球的屏幕半径 × 1.5，且最小 12 像素），便于点中细小的球。
		const float HitRadius = FMath::Max(12.0f, ScreenRadiusPixels * 1.5f);

		if (PixelDist <= HitRadius && PixelDist < BestPixelDist)
		{
			BestPixelDist = PixelDist;
			BestIndex = Index;
		}
	}

	MoveQueuePick.HoveredAirPointIndex = BestIndex;
}

void URTSCommandParamPicker::HandleMoveQueueAltitudeAdjusting()
{
	const int32 Index = MoveQueuePick.AltitudeAdjustingIndex;
	if (!MoveQueuePick.TargetPoints.IsValidIndex(Index))
	{
		MoveQueuePick.AltitudeAdjustingIndex = -1;
		return;
	}

	FVector2D CursorScreen = FVector2D::ZeroVector;
	if (!QueryCursorScreenPosition(CursorScreen))
	{
		return;
	}

	// 光标每移动 1 像素对应 10 世界单位高度，上抬（Y 减小）加高，下压减高。
	constexpr float AltitudePerPixel = 10.0f;
	const float DeltaPixels = MoveQueuePick.AltitudeAdjustStartCursorY - CursorScreen.Y;
	FMoveQueueTargetPoint& Point = MoveQueuePick.TargetPoints[Index];
	Point.AirAltitude = FMath::Max(0.0f, MoveQueuePick.AltitudeAdjustStartAltitude + DeltaPixels * AltitudePerPixel);

	RebuildPreview();
}

void URTSCommandParamPicker::HandleMoveQueueAltitudeAdjustEnd()
{
	// 新高度已实时写入 TargetPoints[Index].AirAltitude，抬起只需退出调整模式。
	MoveQueuePick.AltitudeAdjustingIndex = -1;
	RebuildPreview();
}

int32 URTSCommandParamPicker::IssueMoveQueueToSelection(const TArray<FMoveQueueTargetPoint>& Points)
{
	if (Points.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Move queue issued with no picked points; nothing to do."));
		return 0;
	}

	const TArray<FEntityHandle> Agents = GetSelectedEntities();
	if (Agents.IsEmpty())
	{
		UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Move queue issued with empty selection; nothing to do."));
		return 0;
	}

	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	const ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
	URTSSelectionSubsystem* Selection = LocalPlayer
		? LocalPlayer->GetSubsystem<URTSSelectionSubsystem>()
		: nullptr;
	if (!Selection)
	{
		return 0;
	}

	FGameplayTag CommandTag;
	const bool bOffsetTargets = Agents.Num() > 1;
	// 偏移量按实体类型缩放：与右键编队路径（IssueMoveTo 的 BuildFormationLocations）同源，
	// 用每个实体自身碰撞体半径（ComputeAgentFormationRadius，FromCollider）决定散布圈大小——
	// 人（半径小）偏移小，坦克（半径大）偏移大。散布半径取编队槽距 2×半径×槽距系数，
	// 保证任意两个单位不会落在同一个点附近，与右键编队的间距一致。
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(GetWorld());
	const URTSInputPanelSettings* FormationSettings = RTSUnitTypeProtocol::GetSettings();
	const float PitchScale = FormationSettings
		? FMath::Max(FormationSettings->MoveFormationSlotPitchScale, 1.f)
		: 1.5f;
	if (!Mass) return 0;
	int32 IssuedCount = 0;
	for (const FEntityHandle& Agent : Agents)
	{
		if (!CanReceiveRTSOrder(*Mass, Agent)) continue;
		bool bFirst = true;
		for (const FMoveQueueTargetPoint& Point : Points)
		{
			CommandTag = FGameplayTag::RequestGameplayTag(
				Point.Behaviors == EBehaviorState::MoveAttack
				? FName(TEXT("RTS.Command.Attack"))
				: FName(TEXT("RTS.Command.Move")),
				/*ErrorIfNotFound=*/false);
			if (!CommandTag.IsValid())
			{
				return 0;
			}
			FVector AgentTarget = Point.Point;
			const FMove* Move = Mass->GetFragmentPtr<FMove>(Agent);
			// 飞行单位的高度偏移叠加在目标 Z 上，且走绝对 Z 语义。
			const bool bAbsolutePos = Move && Move->Z.bCanFly;
			if (bAbsolutePos)
			{
				AgentTarget.Z += Point.AirAltitude;
			}

			if (bOffsetTargets)
			{
				float AgentRadius = 0.0f;
				if (Mass)
				{
					AgentRadius = UMassBattleFormationAlgorithms::ComputeAgentFormationRadius(
						Mass, Agent, EAgentBoundMode::FromCollider, 1.f);
				}
				// 半径取不到（句柄失效等）时退回编队路径的默认身位 34。
				const float ScatterRadius = 2.0f * FMath::Max(AgentRadius, 34.0f) * PitchScale;
				const FVector2D Offset = FMath::RandPointInCircle(ScatterRadius);
				AgentTarget += FVector(Offset.X, Offset.Y, 0.0f);
			}

			if (URTSCommandSubsystem::IssueCommandForEntities(
				this,
				CommandTag,
				{Agent},
				&AgentTarget,
				FEntityHandle(),
				/*bQueue=*/true,
				ERTSMoveNavigationScale::Auto,{}, false, 0.0f, nullptr,
				bAbsolutePos, bLoopEnabled, bFirst))
			{
				if (bFirst) ++IssuedCount;
				bFirst = false;
			}
			else if (bFirst)
			{
				// A rejected first point must leave the previous route intact.
				break;
			}
		}
	}

	UE_LOG(LogTemp, Log, TEXT("[RTSCommandParamPicker] Move queue issued to %d units (%d points, command %d)."),
		Agents.Num(), Points.Num(), static_cast<int32>(PickingCommandType));
	return IssuedCount;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 预览绘制
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

uint32 URTSCommandParamPicker::GetPreviewBatchId() const
{
	// 每个组件实例一个稳定批 id，避免多个拾取器互相清批。
	return GetTypeHash(GetFName()) + PreviewBatchIdCounter * 7919u;
}

void URTSCommandParamPicker::AppendWireframeSphere(
	TArray<FBatchedLine>& Out,
	const FVector& Center,
	float Radius,
	const FLinearColor& Color,
	float Thickness,
	uint32 BatchId,
	int32 Segments)
{
	const int32 SafeSegments = FMath::Max(8, Segments);
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		FVector Previous;
		for (int32 Segment = 0; Segment <= SafeSegments; ++Segment)
		{
			const float Angle = (2.0f * PI) * static_cast<float>(Segment) / static_cast<float>(SafeSegments);
			const float C = FMath::Cos(Angle) * Radius;
			const float S = FMath::Sin(Angle) * Radius;

			FVector Point;
			switch (Axis)
			{
			case 0: Point = Center + FVector(C, S, 0.0f); break; // XY
			case 1: Point = Center + FVector(C, 0.0f, S); break; // XZ
			default: Point = Center + FVector(0.0f, C, S); break; // YZ
			}

			if (Segment > 0)
			{
				Out.Emplace(Previous, Point, Color, -1.0f, Thickness, 1, BatchId);
			}
			Previous = Point;
		}
	}
}

TArray<FVector> URTSCommandParamPicker::BuildGroundConformingRing(
	const FVector& Center, float Radius, int32 Segments) const
{
	TArray<FVector> Points;
	UWorld* World = GetWorld();
	if (!World)
	{
		return Points;
	}

	const int32 SafeSegments = FMath::Clamp(Segments, 12, 64);
	const float SafeRadius = FMath::Max(1.0f, Radius);
	Points.Reserve(SafeSegments + 1);

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(RTSParamPickGroundRing), false);
	if (AActor* Owner = GetOwner())
	{
		QueryParams.AddIgnoredActor(Owner);
	}

	constexpr float TraceHalfHeight = 4096.0f;
	for (int32 SegmentIndex = 0; SegmentIndex <= SafeSegments; ++SegmentIndex)
	{
		const float Angle = 2.0f * PI * static_cast<float>(SegmentIndex) / SafeSegments;
		const FVector Candidate = Center + FVector(
			FMath::Cos(Angle) * SafeRadius,
			FMath::Sin(Angle) * SafeRadius,
			0.0f);
		FHitResult GroundHit;
		if (World->LineTraceSingleByChannel(
			GroundHit,
			Candidate + FVector(0.0f, 0.0f, TraceHalfHeight),
			Candidate - FVector(0.0f, 0.0f, TraceHalfHeight),
			ECC_Visibility,
			QueryParams))
		{
			Points.Add(GroundHit.ImpactPoint + GroundHit.ImpactNormal * 6.0f);
		}
		else
		{
			Points.Add(Candidate + FVector(0.0f, 0.0f, 6.0f));
		}
	}
	return Points;
}

void URTSCommandParamPicker::RebuildPreview()
{
	if (!bPicking)
	{
		return;
	}

	// 追击/攻击：所有选中实体到光标的连线（悬停敌方实体时为绿色，否则红色）。
	if (PickingCommandType == EBehaviorState::Chase || PickingCommandType == EBehaviorState::Attack)
	{
		RebuildChasePreview();
		return;
	}

	// 机动/机动攻击：队列模式用「拾取点连线」预览；单点模式用旧预览。
	if (PickingCommandType == EBehaviorState::Move || PickingCommandType == EBehaviorState::MoveAttack)
	{
		if (bQueueEnabled)
		{
			RebuildMoveQueuePreview();
		}
		else
		{
			RebuildMovePreview();
		}
		return;
	}

	// 散开与巡逻共用「圆心球 + 贴地范围圈」的预览形态，仅数据源不同。
	const bool bScatter = (PickingCommandType == EBehaviorState::Scatter);
	const bool bPatrol = (PickingCommandType == EBehaviorState::Patrol);
	const int32 CircleStage = bScatter ? ScatterPick.Stage : (bPatrol ? PatrolPick.Stage : 0);
	const FVector CircleCenter = bScatter ? ScatterPick.Center : (bPatrol ? PatrolPick.Center : FVector::ZeroVector);
	const float CircleRadius = bScatter ? ScatterPick.Radius : (bPatrol ? PatrolPick.Radius : 0.0f);

	if ((!bScatter && !bPatrol) || CircleStage == 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	ULineBatchComponent* LineBatcher = World
		? World->GetLineBatcher(UWorld::ELineBatcherType::WorldPersistent)
		: nullptr;
	if (!LineBatcher)
	{
		return;
	}

	const uint32 BatchId = GetPreviewBatchId();
	LineBatcher->ClearBatch(BatchId);

	TArray<FBatchedLine> Lines;

	// 圆心球。
	AppendWireframeSphere(Lines, CircleCenter, 60.0f, FLinearColor(0.2f, 1.0f, 0.3f, 1.0f), 0.0f, BatchId);

	// 范围圈（贴地）。半径未定时不画。
	if (CircleRadius > 1.0f)
	{
		const TArray<FVector> RingPoints = BuildGroundConformingRing(CircleCenter, CircleRadius, 48);
		for (int32 Index = 1; Index < RingPoints.Num(); ++Index)
		{
			Lines.Emplace(RingPoints[Index - 1], RingPoints[Index], FLinearColor(0.3f, 0.8f, 1.0f, 1.0f), -1.0f, 0.0f, 1, BatchId);
		}
		// 圆心到光标方向的一条参考线。
		if (FVector CursorWorld; QueryCursorWorldLocation(CursorWorld))
		{
			Lines.Emplace(CircleCenter, CursorWorld, FLinearColor(1.0f, 1.0f, 0.3f, 0.8f), -1.0f, 0.0f, 1, BatchId);
		}
	}

	if (!Lines.IsEmpty())
	{
		LineBatcher->DrawLines(Lines);
	}
}

/**
 * 机动队列预览（bQueueEnabled == true）：把已拾取的点位依次连线，
 * 最后一点到光标补一条虚色参考线；每个点位画一个小线框球作标记。
 */
void URTSCommandParamPicker::RebuildMoveQueuePreview()
{
	UWorld* World = GetWorld();
	ULineBatchComponent* LineBatcher = World
		? World->GetLineBatcher(UWorld::ELineBatcherType::WorldPersistent)
		: nullptr;
	if (!LineBatcher)
	{
		return;
	}

	const uint32 BatchId = GetPreviewBatchId();
	LineBatcher->ClearBatch(BatchId);

	// 颜色区分指令类型：Move 为绿色，MoveAttack（移动攻击）为蓝色。
	FLinearColor PreviewColor;

	TArray<FBatchedLine> Lines;

	// 已拾取点位：小线框球标记 + 依次连线。
	const TArray<FMoveQueueTargetPoint>& Points = MoveQueuePick.TargetPoints;
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		PreviewColor = Points[Index].Behaviors == EBehaviorState::MoveAttack ? FLinearColor(0.0f, 0.0f, 1.0f, 1.0f) : FLinearColor(0.0f, 1.0f, 0.0f, 1.0f);

		AppendWireframeSphere(Lines, Points[Index].Point, 40.0f, PreviewColor, 0.0f, BatchId, 16);
		if (Index > 0)
		{
			Lines.Emplace(Points[Index - 1].Point, Points[Index].Point, PreviewColor, -1.0f, 0.0f, 1, BatchId);
		}
	}

	// 最后一点到光标的参考线（还未落点的那段）。
	if (!Points.IsEmpty())
	{
		PreviewColor = PickingCommandType == EBehaviorState::MoveAttack ? FLinearColor(0.0f, 0.0f, 1.0f, 1.0f) : FLinearColor(0.0f, 1.0f, 0.0f, 1.0f);
		if (FVector CursorWorld; QueryCursorWorldLocation(CursorWorld))
		{
			Lines.Emplace(Points.Last().Point, CursorWorld,
				FLinearColor(PreviewColor.R, PreviewColor.G, PreviewColor.B, 0.5f),
				-1.0f, 0.0f, 1, BatchId);
		}
	}

	// 空中预览层：选中实体里有飞行单位时，把每个拾取点抬升到记录的空中平均离地高度，
	// 在空中再画一条同样的「点标记 + 依次连线 + 末点到光标」的预览，颜色用青色区分地面层。
	if (MoveQueuePick.bHasAirLayer)
	{
		const FLinearColor AirColor(0.3f, 0.9f, 1.0f, 1.0f);
		const FLinearColor AirCursorColor(0.3f, 0.9f, 1.0f, 0.5f);
		auto AirPoint = [](const FVector& P,const float& alt)
		{
			return FVector(P.X, P.Y, P.Z + alt);
		};

		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			// 悬停 / 高度调整中的空中球高亮为黄色，其余保持青色。
			const bool bHighlighted =
				Index == MoveQueuePick.HoveredAirPointIndex
				|| Index == MoveQueuePick.AltitudeAdjustingIndex;
			const FLinearColor BallColor = bHighlighted
				? FLinearColor(1.0f, 1.0f, 0.0f, 1.0f)
				: AirColor;
			const FVector AirCurrent = AirPoint(Points[Index].Point,Points[Index].AirAltitude);
			AppendWireframeSphere(Lines, AirCurrent, 40.0f, BallColor, 0.0f, BatchId, 16);
			if (Index > 0)
			{
				Lines.Emplace(AirPoint(Points[Index - 1].Point, Points[Index - 1].AirAltitude), AirCurrent, AirColor, -1.0f, 0.0f, 1, BatchId);
			}
			// 同一拾取点的地面到空中的竖直参考线，标示两层之间的对应关系。
			Lines.Emplace(Points[Index].Point, AirCurrent, FLinearColor(AirColor.R, AirColor.G, AirColor.B, 0.3f), -1.0f, 0.0f, 1, BatchId);
		}

		if (!Points.IsEmpty())
		{
			if (FVector CursorWorld; QueryCursorWorldLocation(CursorWorld))
			{
				Lines.Emplace(AirPoint(Points.Last().Point, Points.Last().AirAltitude), AirPoint(CursorWorld, MoveQueuePick.MeanAltitude), AirCursorColor, -1.0f, 0.0f, 1, BatchId);
			}
		}
	}

	if (!Lines.IsEmpty())
	{
		LineBatcher->DrawLines(Lines);
	}
}

void URTSCommandParamPicker::RebuildChasePreview()
{
	UWorld* World = GetWorld();
	ULineBatchComponent* LineBatcher = World
		? World->GetLineBatcher(UWorld::ELineBatcherType::WorldPersistent)
		: nullptr;
	if (!LineBatcher)
	{
		return;
	}

	const uint32 BatchId = GetPreviewBatchId();
	LineBatcher->ClearBatch(BatchId);

	// 连线由世界 LineBatcher 绘制，深度上随场景几何穿插，天然可被地形遮挡。

	TArray<FBatchedLine> Lines;
	FVector CursorWorld;
	if (QueryCursorWorldLocation(CursorWorld))
	{
		if (UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(World))
		{
			for (const FEntityHandle& Agent : GetSelectedEntities())
			{
				if (const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent))
				{
					Lines.Emplace(
						Locating->Location, CursorWorld,
						ChasePick.PreviewLineColor, -1.0f, 0.0f, 1, BatchId);
				}
			}
		}
	}

	if (!Lines.IsEmpty())
	{
		LineBatcher->DrawLines(Lines);
	}
}

void URTSCommandParamPicker::RebuildMovePreview()
{
	UWorld* World = GetWorld();
	ULineBatchComponent* LineBatcher = World
		? World->GetLineBatcher(UWorld::ELineBatcherType::WorldPersistent)
		: nullptr;
	if (!LineBatcher)
	{
		return;
	}

	const uint32 BatchId = GetPreviewBatchId();
	LineBatcher->ClearBatch(BatchId);

	TArray<FBatchedLine> Lines;
	FVector CursorWorld;
	if (QueryCursorWorldLocation(CursorWorld))
	{
		// 颜色区分指令类型：Move 为绿色，MoveAttack（移动攻击）为蓝色。
		const FLinearColor PreviewColor =
			PickingCommandType == EBehaviorState::MoveAttack
				? FLinearColor(0.0f, 0.0f, 1.0f, 1.0f)
				: FLinearColor(0.0f, 1.0f, 0.0f, 1.0f);

		// 光标处的目标点球体。
		AppendWireframeSphere(Lines, CursorWorld, 60.0f, PreviewColor, 0.0f, BatchId);

		// 从每个选中实体到光标的连线。
		if (UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(World))
		{
			for (const FEntityHandle& Agent : GetSelectedEntities())
			{
				if (const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent))
				{
					Lines.Emplace(Locating->Location, CursorWorld, PreviewColor, -1.0f, 0.0f, 1, BatchId);
				}
			}
		}
	}

	if (!Lines.IsEmpty())
	{
		LineBatcher->DrawLines(Lines);
	}
}

void URTSCommandParamPicker::ClearPreview()
{
	UWorld* World = GetWorld();
	if (ULineBatchComponent* LineBatcher = World
		? World->GetLineBatcher(UWorld::ELineBatcherType::WorldPersistent)
		: nullptr)
	{
		LineBatcher->ClearBatch(GetPreviewBatchId());
	}
}
