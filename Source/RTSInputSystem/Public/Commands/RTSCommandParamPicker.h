// Copyright Winyunq, 2026. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassBattleEnums.h"
#include "MassAPIStructs.h" // FEntityHandle
#include "Components/ActorComponent.h"
#include "Components/LineBatchComponent.h" // FBatchedLine（预览线批）
#include "RTSCommandParamPicker.generated.h"

class URTSInputRouter;
class UDecalComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnCommandParamPickingStateChanged, EBehaviorState, CommandType);

/**
 * 巡逻指令的拾取状态：圆心/半径录入进度、拖拽判定与预览所需的数据全部集中在这里。
 * 只在 PickingCommandType == Patrol 期间有意义。
 */
struct FPatrolPickData
{
	/** 巡逻拾取子状态：0=待录圆心 1=已录圆心待定范围。 */
	int32 Stage = 0;

	/** 左键按下的屏幕位置（判断是否拖动超过阈值）。 */
	FVector2D PressScreenPosition = FVector2D::ZeroVector;

	/** 本次按下是否已越过 5 像素拖动阈值。 */
	bool bMovedBeyondThreshold = false;

	/** 巡逻圆心（第一次左键的世界坐标）。 */
	FVector Center = FVector::ZeroVector;

	/** 巡逻半径（拖动中实时更新，用于预览）。 */
	float Radius = 0.0f;


	void Reset()
	{
		Stage = 0;
		PressScreenPosition = FVector2D::ZeroVector;
		bMovedBeyondThreshold = false;
		Center = FVector::ZeroVector;
		Radius = 0.0f;
	}
};


/**
 * 追击指令的拾取状态：目标 hover 判定与预览所需数据集中在这里。
 * 只在 PickingCommandType == Chase 期间有意义。
 */
struct FChasePickData
{
	/** 光标当前是否悬停在敌方实体上。 */
	bool bHoveringHostile = false;

	/** 悬停的敌方实体（bHoveringHostile 为 true 时有效，单选）。 */
	FEntityHandle HoveredEntity;

	/** 预览线颜色：悬停敌方实体时为绿，否则为红。 */
	FLinearColor PreviewLineColor = FLinearColor::Red;

	void Reset()
	{
		bHoveringHostile = false;
		HoveredEntity = FEntityHandle();
		PreviewLineColor = FLinearColor::Red;
	}
};


struct FMoveQueueTargetPoint
{
	//选取的点左边
	FVector Point;
	//对应的动作
	EBehaviorState Behaviors;
	//飞行单位在此点的高度
	float AirAltitude = 0.0f;

};

/**
 * 机动/机动攻击在「队列」模式（bQueueEnabled == true）下的拾取状态：
 * 左键多次点击依次录入多个点位，双击左键把已录入点位按顺序下发（bQueue=true）。
 * 只在队列模式下的 Move / MoveAttack 拾取期间有意义。
 */
struct FMoveQueuePickData
{
	/** 已拾取的世界坐标点位和动作类型，以及高度等信息（按点击顺序）。 */
	TArray<FMoveQueueTargetPoint> TargetPoints;

	/**
	 * 空中预览层：选中实体中存在飞行单位时生效，值为所有飞行单位当前
	 * 离地高度（Location.Z - CachedGroundZ）的平均值；无飞行单位时为 false。
	 */
	bool bHasAirLayer = false;
	float MeanAltitude = 0.0f;		//平均高度

	/** 上一次左键按下的时间（秒，FPlatformTime），用于双击判定。 */
	double LastClickTime = 0.0;

	/** 上一次左键按下的屏幕位置（辅助双击判定）。 */
	FVector2D LastClickScreenPosition = FVector2D::ZeroVector;

	// ── 空中球高度调整模式 ────────────────────────────────────────────────────────────────

	/**
	 * 光标悬停的空中球索引（TargetPoints 下标）；-1 表示未悬停。
	 * 在 HandleMoveQueuePointerMoved 中用屏幕投影判定，驱动高亮渲染。
	 */
	int32 HoveredAirPointIndex = -1;

	/**
	 * 高度调整模式：左键点到空中球后进入。取值 -1 表示不在调整模式；
	 * 否则为正在调整的 TargetPoints 下标。调整模式下左键移动只改该点 AirAltitude，
	 * 左键抬起时定稿并退出；期间拦截新点录入 / 双击下发。
	 */
	int32 AltitudeAdjustingIndex = -1;

	/** 进入高度调整时光标的屏幕 Y（拖拽只在 Y 方向累计高度变化）。 */
	float AltitudeAdjustStartCursorY = 0.0f;

	/** 进入高度调整时该点的 AirAltitude（用于按屏幕像素换算高度增量）。 */
	float AltitudeAdjustStartAltitude = 0.0f;

	void Reset()
	{
		TargetPoints.Reset();
		bHasAirLayer = false;
		LastClickTime = 0.0;
		LastClickScreenPosition = FVector2D::ZeroVector;
		MeanAltitude = 0.0f;
		HoveredAirPointIndex = -1;
		AltitudeAdjustingIndex = -1;
		AltitudeAdjustStartCursorY = 0.0f;
		AltitudeAdjustStartAltitude = 0.0f;
	}
};


/**
 * 散开指令的拾取状态：圆心/半径录入进度、拖拽判定与预览所需的数据全部集中在这里。
 * 只在 PickingCommandType == Scatter 期间有意义。录入流程与巡逻完全同构。
 */
struct FScatterPickData
{
	/** 散开拾取子状态：0=待录圆心 1=已录圆心待定范围。 */
	int32 Stage = 0;

	/** 左键按下的屏幕位置（判断是否拖动超过阈值）。 */
	FVector2D PressScreenPosition = FVector2D::ZeroVector;

	/** 本次按下是否已越过 5 像素拖动阈值。 */
	bool bMovedBeyondThreshold = false;

	/** 散开圆心（第一次左键的世界坐标）。 */
	FVector Center = FVector::ZeroVector;

	/** 散开半径（拖动中实时更新，用于预览）。 */
	float Radius = 0.0f;


	void Reset()
	{
		Stage = 0;
		PressScreenPosition = FVector2D::ZeroVector;
		bMovedBeyondThreshold = false;
		Center = FVector::ZeroVector;
		Radius = 0.0f;
	}
};


/**
 * 指令生成器：负责在「指令参数拾取」状态下接收并消化用户的鼠标 / 键盘输入。
 *
 * 由 URTSInputRouter 持有并驱动：router 处于拾取状态时，把鼠标左右键、鼠标移动与键盘按键
 * 转发到本类的 On* 接口。每个接收输入的接口都返回 bool——true 表示仍在拾取（输入被消费），
 * false 表示拾取已结束（完成或取消），router 据此把自身状态恢复为 Normal。
 *
 * 开始拾取用 StartPickingXxx 系列接口（按指令类型一一对应，指令类型直接复用 MassBattle 的
 * EBehaviorState，与指令面板的按钮一一对应）；StopPicking 供外部随时取消。
 * 当前正在拾取的指令类型通过 OnPickingStateChanged 广播。
 *
 * 各指令类型的参数语义（现阶段）：
 *   - Patrol：完整实现，见 StartPickingPatrol 的注释；
 *   - Chase：完整实现，见 StartPickingChase 的注释；
 *   - Scatter：完整实现，见 StartPickingScatter 的注释；
 *   - Stop：无需额外参数，开始即完成；
 *   - Move / MoveAttack：左键拾取目标点，Esc / 右键取消。
 */
UCLASS(Blueprintable, BlueprintType, ClassGroup = (Custom), meta = (BlueprintSpawnableComponent))
class RTSINPUTSYSTEM_API URTSCommandParamPicker : public UActorComponent
{
	GENERATED_BODY()

public:
	URTSCommandParamPicker();

protected:
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	/** 拾取预览的每帧刷新（追击/攻击/机动/机动攻击的连线与球）。 */
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

public:
	/** 当前是否正在拾取参数。 */
	UFUNCTION(BlueprintPure, Category = "RTS Input|Command Picker")
	bool IsPicking() const { return bPicking; }

	/** 当前正在拾取的指令类型；不在拾取时无意义。 */
	UFUNCTION(BlueprintPure, Category = "RTS Input|Command Picker")
	EBehaviorState GetPickingCommandType() const { return PickingCommandType; }

	/** 正在拾取参数的指令类型变化时广播（开始拾取与结束拾取都会触发，结束时参数为 Idle）。 */
	UPROPERTY(BlueprintAssignable, Category = "RTS Input|Command Picker")
	FOnCommandParamPickingStateChanged OnPickingStateChanged;

	// ── 开始 / 停止拾取（按指令类型一一对应） ───────────────────────────────────────────────

	/**
	 * 开始拾取巡逻指令参数。
	 *
	 * 操作逻辑（与导航测试的两点录入同构）：
	 *   1. 左键第一次点击录入巡逻圆心；
	 *   2. 若这次按下到抬起之间光标移动超过 5 屏幕像素，抬起时以「圆心 + 当前光标」确定
	 *      巡逻范围（半径 = 两者水平距离），拾取完成；
	 *   3. 若没有拖动，则等待第二次左键点击，以点击位置与圆心确定范围，拾取完成；
	 *   4. 第二次点击发生之前按右键 / Esc 取消；
	 *   5. 录入过程中在场景里预览：圆心处绘制球，圆心确定后绘制贴地范围圆圈；
	 *   6. 圆心与范围齐备后，对当前选中的所有实体下发巡逻（EPatrolOriginMode::Custom），
	 *      然后把选中单位切回 Idle。
	 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingPatrol();

	/**
	 * 开始拾取追击指令参数。
	 *
	 * 操作逻辑：
	 *   1. 等待用户左键点击选择一个敌方实体（敌方实体仅支持单选）；
	 *   2. 未点到敌方实体时继续等待，直到点到敌方实体或右键 / Esc 取消；
	 *   3. 选中敌方实体后，立即把该实体作为目标，让当前选中的所有我方实体对其追击，拾取完成；
	 *   4. 拾取期间 HandlePointerMoved 实时预览：从每个选中的我方实体到光标处画一条连线
	 *      （被地形遮挡——线由世界 LineBatcher 绘制，随场景几何穿插），悬停敌方实体时为绿色，
	 *      未悬停时为红色。
	 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingChase();

	/**
	 * 开始拾取攻击指令参数。
	 *
	 * 操作逻辑与追击（StartPickingChase）完全一致：左键点选一个敌方实体后，让当前选中的
	 * 所有我方实体对其下发 AgentsChaseAttack； Chase 与 Attack 共用同一条任务流水线，
	 * 行为处理器在进入攻击范围后自动把实体切入 Attack 状态。
	 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingAttack();

	/** 开始拾取支援指令参数。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingReinforce();

	/**
	 * 开始拾取散开指令参数。
	 *
	 * 操作逻辑（与巡逻两点录入同构）：
	 *   1. 左键第一次点击录入散开圆心；
	 *   2. 若这次按下到抬起之间光标移动超过 5 屏幕像素，抬起时以「圆心 + 当前光标」确定
	 *      散开范围（半径 = 两者水平距离），拾取完成；
	 *   3. 若没有拖动，则等待第二次左键点击，以点击位置与圆心确定范围，拾取完成；
	 *   4. 第二次点击发生之前按右键 / Esc 取消；
	 *   5. 录入过程中在场景里预览：圆心处绘制球，圆心确定后绘制贴地范围圆圈；
	 *   6. 圆心与范围齐备后，对当前选中的所有实体下发散开（以拾取圆心为基准点），
	 *      然后把选中单位切回 Idle（ScatterAgentsAround 的散开到位 / 超时后自动回 Idle）。
	 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingScatter();

	/** 开始拾取机动指令参数：等待一次左键确定目标点。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingMove();

	/** 开始拾取机动攻击指令参数：等待一次左键确定目标点。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingMoveAttack();

	/** 开始拾取停止指令参数（无需额外参数，立即完成）。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StartPickingStop();

	// ── 队列 / 循环开关（指令面板左下角） ───────────────────────────────────────────────────
	//
	// 面板级指令状态，权威在这里（与拾取状态同处一个组件），指令面板只是视图：
	//   - "队列"未开启："循环"开关被禁用（开关状态强制为 false）；
	//   - "队列"开启："循环"可用；此时除"机动 / 机动攻击 / 停止"外的指令按钮在面板上禁用
	//     （面板折算，见 UCommandPanelWidgetVaCuus::PushModel）。
	// 面板在每次推模型与开关点击时读写这组接口，不持有自己的副本。

	/** "队列"开关当前状态。 */
	UFUNCTION(BlueprintPure, Category = "RTS Input|Command Picker")
	bool IsQueueEnabled() const { return bQueueEnabled; }

	/** "循环"开关当前状态（"队列"未开启时恒为 false）。 */
	UFUNCTION(BlueprintPure, Category = "RTS Input|Command Picker")
	bool IsLoopEnabled() const { return bLoopEnabled; }

	/**
	 * 设置"队列"开关。关闭时连带把"循环"也关掉（循环依赖队列，见 bLoopEnabled 注释）。
	 * 返回设置后的值。
	 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool SetQueueEnabled(bool bEnabled);

	/** 设置"循环"开关。"队列"未开启时调用无效（返回 false，状态不会被改动）。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool SetLoopEnabled(bool bEnabled);

	/** 翻转"队列"开关，返回翻转后的值。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool ToggleQueueEnabled() { return SetQueueEnabled(!bQueueEnabled); }

	/** 翻转"循环"开关，返回翻转后的值；"队列"未开启时无效并返回 false。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool ToggleLoopEnabled() { return SetLoopEnabled(!bLoopEnabled); }

	/** 停止（取消）拾取。不在拾取时返回 false。 */
	UFUNCTION(BlueprintCallable, Category = "RTS Input|Command Picker")
	bool StopPicking();

	// ── 输入入口（由 URTSInputRouter 转发） ────────────────────────────────────────────────
	//
	// 返回 true：仍在拾取，输入已消费；返回 false：拾取已结束（完成或取消），
	// router 应把状态恢复为 Normal。
	// 鼠标移动
	void HandlePointerMoved();

	void HandleLeftPressed();
	void HandleLeftTriggered();
	void HandleLeftReleased();

	void HandleRightPressed();

	/** 键盘按键。Esc 约定为取消。返回 true 表示仍在拾取（按键被消费）。 */
	bool HandleKeyDown(FKey Key, bool bIsRepeat);

private:
	/** 统一的开始拾取入口。已在拾取时返回 false。 */
	bool BeginPick(EBehaviorState CommandType);

	/** 统一的结束入口：收状态、清预览并广播。 */
	void EndPick(bool bCompleted = false);

	// ── 散开拾取状态机 ─────────────────────────────────────────────────────────────────────

	void HandleScatterPointerMoved();
	/** 散开左键按下：Stage 0 录圆心，Stage 1 纯点击定范围。 */
	void HandleScatterLeftPressed();
	/** 散开左键拖动：越过阈值后实时更新半径预览。 */
	void HandleScatterLeftTriggered();
	/** 散开左键抬起：拖拽路径在抬起时定稿范围。 */
	void HandleScatterLeftReleased();

	// ── 巡逻拾取状态机 ─────────────────────────────────────────────────────────────────────

	void HandlePatrolPointerMoved();
	/** 巡逻左键按下：Stage 0 录圆心，Stage 1 纯点击定范围。 */
	void HandlePatrolLeftPressed();
	/** 巡逻左键拖动：越过阈值后实时更新半径预览。 */
	void HandlePatrolLeftTriggered();
	/** 巡逻左键抬起：拖拽路径在抬起时定稿范围。 */
	void HandlePatrolLeftReleased();

	/** 光标的世界坐标（带地面命中）。 */
	bool QueryCursorWorldLocation(FVector& OutLocation) const;
	/** 光标的屏幕坐标。 */
	bool QueryCursorScreenPosition(FVector2D& OutScreenPosition) const;

	/** 当前选中的可控制实体（来自 URTSSelectionSubsystem）。 */
	TArray<FEntityHandle> GetSelectedEntities() const;

	/** 巡逻参数齐备后的下发：写 FPatrol（Custom 圆心 + 范围）并 SwitchAgentBehavior。 */
	int32 IssuePatrolToSelection(const FVector& Center, float Radius);

	/**
	 * 散开参数齐备后的下发：以拾取的圆心为基准点对全部选中实体 ScatterAgentsAround。
	 * 散开到位 / 超时后行为层自动回 Idle，这里无需额外收尾。
	 */
	int32 IssueScatterToSelection(const FVector& Center, float Radius);

	/**
	 * 停止指令下发：停掉全部选中实体的移动、清残留移动目标并切回 Idle。
	 * 无需拾取参数，StartPickingStop 开始即调用并完成拾取。
	 */
	int32 IssueStopToSelection();

	// ── 追击拾取状态机 ─────────────────────────────────────────────────────────────────────

	/** 追击预览：从所有选中实体到光标的连线，悬停敌方实体时变绿。 */
	void HandleChasePointerMoved();
	/** 追击左键：点到敌方实体即对全部选中实体下发追击并完成拾取，否则继续等待。 */
	void HandleChaseLeftPressed();

	/**
	 * 探测光标下的敌方 Mass 实体（单选）。
	 * 光标一小片方形区域反投影为视野射线，用 ViewTraceForAgents 查询 Mass 实体，
	 * 不可控（非己方）即视为敌方。
	 */
	bool QueryHostileEntityUnderCursor(FEntityHandle& OutEntity) const;

	/** 追击下发：让全部选中实体对单个敌方目标发起追击攻击。 */
	int32 IssueChaseToSelection(const FEntityHandle& Target);

	// ── 机动拾取状态机 ─────────────────────────────────────────────────────────────────────

	/** 机动预览：所有选中实体到光标的绿色连线 + 光标处球体。 */
	void HandleMovePointerMoved();
	/** 机动左键：以点击坐标为目标点对全部选中实体下发移动并完成拾取。 */
	void HandleMoveLeftPressed();

	// ── 机动队列拾取状态机（bQueueEnabled == true 时的另一套逻辑） ────────────────────────

	/** 队列模式光标移动：预览随光标刷新（连线延伸到光标）。 */
	void HandleMoveQueuePointerMoved();
	/**
	 * 队列模式左键：与上次点击间隔小于双击阈值（且屏幕位置相近）视为双击——
	 * 把已录入点位依次下发（bQueue=true，不含双击点位）并完成拾取；
	 * 否则录入一个新点位并刷新预览。
	 */
	void HandleMoveQueueLeftPressed();

	/** 队列模式下发：把点位按顺序对全部选中实体逐个下发（bQueue=true）。 */
	int32 IssueMoveQueueToSelection(const TArray<FMoveQueueTargetPoint>& Points);

	/**
	 * 采样空中预览层高度：统计选中实体中的飞行单位（FMove::bCanFly），
	 * 取它们当前离地高度（FLocating::Location.Z - FMoving::CachedGroundZ）的平均值，
	 * 写入 MoveQueuePick.bHasAirLayer / AirAltitude；无飞行单位时标记为 false。
	 */
	void SampleMoveQueueAirAltitude();

	/**
	 * 光标屏幕位置与各空中球的屏幕投影做命中判定，结果写入 MoveQueuePick.HoveredAirPointIndex
	 * （-1 表示未命中）。球半径 40 世界单位，按相机距离换算成屏幕像素后判定。
	 */
	void UpdateMoveQueueAirHover();

	/** 高度调整中：按光标 Y 相对按下点的像素差换算成高度增量，只改该点的 AirAltitude。 */
	void HandleMoveQueueAltitudeAdjusting();
	/** 高度调整结束（左键抬起）：定稿新高度并退出调整模式。 */
	void HandleMoveQueueAltitudeAdjustEnd();

	/**
	 * 机动下发：以 Target 为目标点对全部选中实体下发移动（Move 或 MoveAttack，
	 * 按 PickingCommandType 决定）。选中多个实体时每个实体的目标点做随机偏移，防止挤在一起。
	 */
	int32 IssueMoveToSelection(const FVector& Target);

	// ── 预览绘制 ───────────────────────────────────────────────────────────────────────────

	/** 重建预览：按指令类型分发（巡逻圆/追击连线/机动连线+球）。 */
	void RebuildPreview();
	/** 机动预览：所有选中实体到光标的绿色连线 + 光标处线框球。 */
	void RebuildMovePreview();
	/** 机动队列预览（bQueueEnabled == true）：拾取点依次连线 + 点位标记 + 末点到光标参考线。 */
	void RebuildMoveQueuePreview();
	/** 追击预览：所有选中实体到光标的连线。 */
	void RebuildChasePreview();
	/** 清掉预览批。 */
	void ClearPreview();

	/** 追加一个线框球（三个正交大圆）。 */
	static void AppendWireframeSphere(
		TArray<FBatchedLine>& Out,
		const FVector& Center,
		float Radius,
		const FLinearColor& Color,
		float Thickness,
		uint32 BatchId,
		int32 Segments = 24);

	/** 生成贴地圆圈采样点：每个采样点垂直向下打可见性线，取命中点（参考选中圈的做法）。 */
	TArray<FVector> BuildGroundConformingRing(const FVector& Center, float Radius, int32 Segments) const;

	uint32 GetPreviewBatchId() const;

private:
	/** 是否处于拾取状态。 */
	bool bPicking = false;

	/** "队列"开关（指令面板左下角）。关闭时"循环"被强制关闭。 */
	bool bQueueEnabled = false;

	/**
	 * "循环"开关。依赖"队列"：语义是"队列里的指令循环执行"，队列没开时循环无意义，
	 * 所以 SetQueueEnabled(false) 会连带把它清掉，SetLoopEnabled 在队列未开启时拒绝写入。
	 */
	bool bLoopEnabled = false;

	/** 当前正在拾取的指令类型（复用 MassBattle 的 EBehaviorState，不新造枚举）。 */
	EBehaviorState PickingCommandType = EBehaviorState::Idle;

	/** 巡逻拾取的当前状态。 */
	FPatrolPickData PatrolPick;

	/** 散开拾取的当前状态。 */
	FScatterPickData ScatterPick;

	/** 追击拾取的当前状态。 */
	FChasePickData ChasePick;

	/** 机动队列拾取的当前状态（bQueueEnabled == true 时使用）。 */
	FMoveQueuePickData MoveQueuePick;

	/** 预览线批 id（导出为静态函数避免依赖实例地址，参照导航测试的做法）。 */
	static uint32 PreviewBatchIdCounter;

	//所选实体有效性检查
	float m_LastCheckTime = 0;
};
