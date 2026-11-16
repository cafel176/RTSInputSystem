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
#include "Tasks/MassBattleBPTaskAgentsChaseAttack.h"
#include "RTSInputPanelSettings.h"
#include "RTSCommandSubsystem.h"
#include "MassBattleInputFuncLib.h"
#include "FuncLibs/MassBattleFormationAlgorithms.h"

uint32 URTSCommandParamPicker::PreviewBatchIdCounter = 0;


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
	if (m_LastCheckTime > 1)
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

	bPicking = true;
	PickingCommandType = CommandType;

	// 有专属拾取流程的指令初始化各自的状态。
	switch (CommandType)
	{
	case EBehaviorState::Idle:
		bPicking = false;
		IssueStopToSelection();
		break;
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
	case EBehaviorState::Reinforce:
	case EBehaviorState::Move:
	case EBehaviorState::MoveAttack:
		break;
	default:
		break;
	}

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

bool URTSCommandParamPicker::StartPickingPatrol()   { return BeginPick(EBehaviorState::Patrol); }
bool URTSCommandParamPicker::StartPickingChase()    { return BeginPick(EBehaviorState::Chase); }
bool URTSCommandParamPicker::StartPickingAttack()   { return BeginPick(EBehaviorState::Attack); }
bool URTSCommandParamPicker::StartPickingReinforce(){ return BeginPick(EBehaviorState::Reinforce); }
bool URTSCommandParamPicker::StartPickingScatter()  { return BeginPick(EBehaviorState::Scatter); }
bool URTSCommandParamPicker::StartPickingMove()     { return BeginPick(EBehaviorState::Move); }
bool URTSCommandParamPicker::StartPickingMoveAttack(){ return BeginPick(EBehaviorState::MoveAttack); }
bool URTSCommandParamPicker::StartPickingStop() { return BeginPick(EBehaviorState::Idle); }
//{
//	//if (!BeginPick(EBehaviorState::Idle))
//	//{
//	//	return false;
//	//}
//	bPicking = true;
//	// 停止指令无需额外参数：开始拾取即对选中实体下发并立即完成，不留拾取态
//	// （之前的实现只进入拾取，Idle 没有输入分支，会一直挂在拾取态）。
//	IssueStopToSelection();
//	EndPick(true);
//	return true;
//}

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
		HandleMovePointerMoved();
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
		HandleMoveLeftPressed();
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

	int32 IssuedCount = 0;
	for (const FEntityHandle& Agent : Agents)
	{
		if (FPatrol* Patrol = Mass->GetFragmentPtr<FPatrol>(Agent))
		{
			Patrol->OriginMode = EPatrolOriginMode::Custom;
			Patrol->Origin = Center;
			Patrol->PatrolRange = PatrolRange;
		}
		// 先写配置再切行为：SwitchAgentBehavior 只负责激活 Patrol 态，
		// 行为处理器随后按 Custom 圆心与范围选点。
		if (UMassBattleFuncLib::SwitchAgentBehavior(World, Agent, EBehaviorState::Patrol))
		{
			++IssuedCount;
		}
	}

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
	for (const FEntityHandle& Agent : Agents)
	{
		if (FScatter* Scatter = Mass->GetFragmentPtr<FScatter>(Agent))
		{
			Scatter->ScatterRadius = ScatterRadius;
			const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent);
			const FMove* Move = Mass->GetFragmentPtr<FMove>(Agent);
			if (Move)
			{
				const float Distance = Locating ? FVector::Dist(Locating->Location, Center) : ScatterRadius;
				const float Speed = FMath::Max(1.0f, Move->XY.MoveSpeed);
				Scatter->MaxScatterTime = FMath::Max(Scatter->MaxScatterTime, (Distance + ScatterRadius) / Speed * 2.0f);
			}
		}
	}
	const int32 Switched = UMassBattleFuncLib::ScatterAgentsAround(World, Agents, Center);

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
	UMassBattleFuncLib::StopAgentsAllMovement(World, Agents);
	UMassAPISubsystem* Mass = UMassAPISubsystem::GetPtr(World);
	if (!Mass)
	{
		return 0;
	}

	int32 StoppedCount = 0;
	for (const FEntityHandle& Agent : Agents)
	{
		if (!Mass->IsValid(Agent))
		{
			continue;
		}

		// 切回 Idle：显式切 Idle 同时会解除强制目标（SwitchAgentBehavior 内处理），
		// 否则下一帧索敌把单位重新切回 Chase/Attack，表现为停不下来。
		if (UMassBattleFuncLib::SwitchAgentBehavior(World, Agent, EBehaviorState::Idle))
		{
			++StoppedCount;
		}

		if (FMoving* Moving = Mass->GetFragmentPtr<FMoving>(Agent))
		{
			if (const FLocating* Locating = Mass->GetFragmentPtr<FLocating>(Agent))
			{
				Moving->Goal = Locating->Location;
			}
			Moving->bMovingToGoal = false;
			Moving->MoveState = EMoveState::None;
		}
	}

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

	FMBMoveFailCondition FailConditions;
	FailConditions.StuckVelocityThreshold = 100.0f;
	FailConditions.StuckTimeLimit = 6.0f;

	// 追击任务自带可视化（含 Agent-目标连线），拾取预览无需重复绘制目标连线。
	FAgentTaskVisualizationConfig Viz;
	Viz.bEnabled = true;
	Viz.bDrawAgentMarker = false;
	Viz.bDrawConnection = true;
	Viz.bDrawGoalMarker = true;
	Viz.Color = FColor::Red;
	Viz.Duration = 1.f;
	Viz.LineThickness = 0.f;
	Viz.GoalMarkerRadius = 200.f;

	int32 IssuedCount = Attackers.Num();
	if (UMassBattleBPTaskAgentsChaseAttack* ChaseTask =
		UMassBattleBPTaskAgentsChaseAttack::AgentsChaseAttack(
			this,
			Attackers,
			Target,
			/*BehaviorsCanInterrupt=*/false,
			FailConditions,
			Viz))
	{
		ChaseTask->Activate();
	}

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

	const bool bQueue = UMassBattleInputFuncLib::IsShiftDown();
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

	// 机动/机动攻击：所有选中实体到光标的绿色连线 + 光标处线框球。
	if (PickingCommandType == EBehaviorState::Move || PickingCommandType == EBehaviorState::MoveAttack)
	{
		RebuildMovePreview();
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
