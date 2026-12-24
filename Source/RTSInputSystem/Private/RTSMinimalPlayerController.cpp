// Copyright Winyunq, 2026. All Rights Reserved.

#include "RTSMinimalPlayerController.h"

#include "RTSInputRouter.h"
#include "RTSSelector.h"

ARTSMinimalPlayerController::ARTSMinimalPlayerController()
{
	bShowMouseCursor = true;
	bEnableClickEvents = true;
	bEnableMouseOverEvents = true;
	RTSSelector = CreateDefaultSubobject<URTSSelector>(TEXT("RTSSelector"));
	RTSInputRouter = CreateDefaultSubobject<URTSInputRouter>(TEXT("RTSInputRouter"));
}

void ARTSMinimalPlayerController::BeginPlay()
{
	Super::BeginPlay();

	// 把 router 的拾取状态广播转发给 PC 侧的同名委托，蓝图两者都能监听。
	if (RTSInputRouter)
	{
		RTSInputRouter->OnCommandParamPickingChanged.AddUniqueDynamic(this, &ARTSMinimalPlayerController::RelayPickingChanged);
	}
}

void ARTSMinimalPlayerController::RelayPickingChanged(EBehaviorState CommandType)
{
	OnCommandParamPickingChanged.Broadcast(CommandType);
}

void ARTSMinimalPlayerController::SetNavigationTestActive(bool bActive, int32 Source)
{
	if (RTSInputRouter)
	{
		RTSInputRouter->SetNavigationTestActive(bActive, Source);
	}
}

void ARTSMinimalPlayerController::ToggleNavigationTest(int32 Source)
{
	if (RTSInputRouter)
	{
		RTSInputRouter->ToggleNavigationTest(Source);
	}
}

bool ARTSMinimalPlayerController::IsNavigationTestActive() const
{
	return RTSInputRouter && RTSInputRouter->IsNavigationTestActive();
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 指令参数拾取（镜像 RTSInputRouter 的接口，直接转发）
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

bool ARTSMinimalPlayerController::StartPickingPatrolParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingPatrolParams();
}

bool ARTSMinimalPlayerController::StartPickingChaseParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingChaseParams();
}

bool ARTSMinimalPlayerController::StartPickingAttackParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingAttackParams();
}

bool ARTSMinimalPlayerController::StartPickingReinforceParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingReinforceParams();
}

bool ARTSMinimalPlayerController::StartPickingScatterParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingScatterParams();
}

bool ARTSMinimalPlayerController::StartPickingMoveParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingMoveParams();
}

bool ARTSMinimalPlayerController::StartPickingMoveAttackParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingMoveAttackParams();
}

bool ARTSMinimalPlayerController::StartPickingStopParams()
{
	return RTSInputRouter && RTSInputRouter->StartPickingStopParams();
}

bool ARTSMinimalPlayerController::StopPickingCommandParams()
{
	return RTSInputRouter && RTSInputRouter->StopPickingCommandParams();
}

bool ARTSMinimalPlayerController::IsPickingCommandParams() const
{
	return RTSInputRouter && RTSInputRouter->IsPickingCommandParams();
}

EBehaviorState ARTSMinimalPlayerController::GetPickingCommandType() const
{
	return RTSInputRouter ? RTSInputRouter->GetPickingCommandType() : EBehaviorState::Idle;
}

bool ARTSMinimalPlayerController::IsCameraLockedToEntity()
{
	return false;
}

void ARTSMinimalPlayerController::LockCameraToEntity(const FEntityHandle& entity)
{
}

void ARTSMinimalPlayerController::UnLockCamera()
{
}

void ARTSMinimalPlayerController::HandleMouseLeftPressed(const FInputActionValue& Value)
{
}

void ARTSMinimalPlayerController::HandleMouseLeftTriggered(const FInputActionValue& Value)
{
}

void ARTSMinimalPlayerController::HandleMouseLeftReleased(const FInputActionValue& Value)
{
}
