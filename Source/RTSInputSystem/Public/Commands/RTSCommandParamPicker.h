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

	/** 当前正在拾取的指令类型（复用 MassBattle 的 EBehaviorState，不新造枚举）。 */
	EBehaviorState PickingCommandType = EBehaviorState::Idle;

	/** 巡逻拾取的当前状态。 */
	FPatrolPickData PatrolPick;

	/** 散开拾取的当前状态。 */
	FScatterPickData ScatterPick;

	/** 追击拾取的当前状态。 */
	FChasePickData ChasePick;

	/** 预览线批 id（导出为静态函数避免依赖实例地址，参照导航测试的做法）。 */
	static uint32 PreviewBatchIdCounter;

	//所选实体有效性检查
	float m_LastCheckTime = 0;
};
