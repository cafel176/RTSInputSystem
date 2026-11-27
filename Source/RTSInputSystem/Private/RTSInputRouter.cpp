// Copyright 2024 Jesus Bracho All Rights Reserved.

#include "RTSInputRouter.h"

#include "RTSSelector.h"
#include "RTSNavigationTestComponent.h"
#include "Commands/RTSCommandParamPicker.h"
#include "RTSInputPanelSettings.h"
#include "RTSSelectionSubsystem.h"
#include "RTSStrategyCursor.h"

#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Components/InputComponent.h"
#include "UObject/ConstructorHelpers.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "Widgets/SViewport.h"
#include "RTSMinimalPlayerController.h"

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// Slate 输入预处理器：全局鼠标移动与 Tab
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

/**
 * 挂在 Slate 上的输入预处理器。作用两个：
 *   - HandleMouseMoveEvent：把全局鼠标移动交给 router 的 HandlePointerMoved()，由 router 按
 *     ERTSInputMode 分发。恒返回 false（不消费），这是刻意的——相机与 UMG 控件仍要收到同一条移动事件。
 *   - HandleKeyDownEvent：接管 Tab（选择分组循环）。处理器只做 Slate 层的「否决」判断
 *     （视口焦点、文本输入框等），通过之后交给 router 的 HandleCycleSelectionGroup() 按状态分发；
 *     router 返回 true 表示消费掉，避免 Slate 把 Tab 变成焦点导航。
 *
 * 持 TWeakObjectPtr 而不是裸指针：预处理器挂在 SlateApplication 上，其生命周期可能长于组件，
 * 弱引用 + 每次 Get() 判空是防止组件先销毁后访问的护栏。
 */
class FRTSSelectorInputProcessor final : public IInputProcessor
{
public:
	explicit FRTSSelectorInputProcessor(URTSInputRouter* InRouter)
		: Router(InRouter)
	{
	}

	virtual void Tick(
		const float DeltaTime,
		FSlateApplication& SlateApp,
		TSharedRef<ICursor> Cursor) override
	{
		// IInputProcessor requires Tick. Intentionally no business work here:
		// selector feedback changes only in discrete input-event callbacks.
		(void)DeltaTime;
		(void)SlateApp;
		(void)Cursor;
	}

	virtual bool HandleMouseMoveEvent(
		FSlateApplication& SlateApp,
		const FPointerEvent& MouseEvent) override
	{
		(void)SlateApp;
		(void)MouseEvent;
		if (URTSInputRouter* RouterPtr = Router.Get())
		{
			RouterPtr->HandlePointerMoved();
		}
		return false;
	}

	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& KeyEvent) override
	{
		(void)SlateApp;
		
		URTSInputRouter* RouterPtr = Router.Get();
		APlayerController* PC = RouterPtr ? RouterPtr->GetPlayerController() : nullptr;
		ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
		UGameViewportClient* ViewportClient = LocalPlayer ? LocalPlayer->ViewportClient : nullptr;
		if (!ViewportClient || ViewportClient->IgnoreInput() || PC->IsPaused())
		{
			return false;		//忽略输入或暂停时，不响应
		}
		const TSharedPtr<FSlateUser> User = LocalPlayer->GetSlateUser();
		const TSharedPtr<SViewport> Viewport = ViewportClient->GetGameViewportWidget();
		if (!User || User->GetUserIndex() != KeyEvent.GetUserIndex()
			|| !Viewport || !User->IsWidgetInFocusPath(Viewport))
		{
			// A PIE selector must not handle keys aimed at editor windows or another local player.
			return false;		//非当前用户，或不在当前ViewPort时不响应
		}
		const TSharedPtr<SWidget> Focused = User->GetFocusedWidget();
		if (Focused && Focused->GetTypeAsString().Contains(TEXT("EditableText")))
		{
			// Chat and text fields keep their own Tab handling.
			return false;			//焦点输入框中不响应
		}
		
		return RouterPtr && RouterPtr->HandleKeyDown(KeyEvent.GetKey(), KeyEvent.IsShiftDown(), KeyEvent.IsControlDown(),
			KeyEvent.IsAltDown() , KeyEvent.IsCommandDown(),KeyEvent.IsRepeat());
	}

	virtual const TCHAR* GetDebugName() const override
	{
		return TEXT("RTSSelectorInput");
	}

private:
	TWeakObjectPtr<URTSInputRouter> Router;
};

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 组件生命周期
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

URTSInputRouter::URTSInputRouter()
{
	PrimaryComponentTick.bCanEverTick = false;
	PrimaryComponentTick.bStartWithTickEnabled = false;

	// Add defaults for input actions
	static ConstructorHelpers::FObjectFinder<UInputAction>
		MouseLeftActionFinder(TEXT("/RTSInputSystem/Inputs/IA_MouseLeftBtn"));
	static ConstructorHelpers::FObjectFinder<UInputMappingContext>
		InputMappingContextFinder(TEXT("/RTSInputSystem/Inputs/RTSInputSystemInputs"));
	this->IA_MouseLeftBtn = MouseLeftActionFinder.Object;
	this->InputMappingContext = InputMappingContextFinder.Object;

	static ConstructorHelpers::FObjectFinder<UInputAction>
		MouseRightActionFinder(TEXT("/RTSInputSystem/Inputs/IA_MouseRightBtn"));
	if (MouseRightActionFinder.Succeeded())
	{
		this->IA_MouseRightBtn = MouseRightActionFinder.Object;
	}
}

void URTSInputRouter::BeginPlay()
{
	Super::BeginPlay();

	this->ResolvePlayerController();

	const auto NetMode = this->GetNetMode();
	if (NetMode != NM_DedicatedServer)
	{
		this->EnsureSelector();
		this->EnsureNavigationTest();
		this->EnsureCommandParamPicker();
		this->RegisterSelectionInputProcessor();
		this->InstallStrategyMouseCursors();
		this->BindInputMappingContext();
	}
}

void URTSInputRouter::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	UnregisterSelectionInputProcessor();
	RestoreStrategyMouseCursors();

	Super::EndPlay(EndPlayReason);
}

URTSSelector* URTSInputRouter::GetSelector() const
{
	return Selector.Get();
}

URTSCommandParamPicker* URTSInputRouter::GetCommandParamPicker() const
{
	return CommandParamPicker.Get();
}

URTSNavigationTestComponent* URTSInputRouter::GetNavigationTest() const
{
	return NavigationTest.Get();
}

APlayerController* URTSInputRouter::GetPlayerController() const
{
	return PlayerController.Get();
}

APlayerController* URTSInputRouter::ResolvePlayerController()
{
	if (!PlayerController.IsValid())
	{
		PlayerController = Cast<APlayerController>(GetOwner());
	}
	return PlayerController.Get();
}

void URTSInputRouter::EnsureSelector()
{
	if (IsValid(Selector))
	{
		return;
	}

	// Owner 是 PlayerController：注册之后 URTSSelector 就是 PC 上的一个普通组件，
	// 项目里所有 FindComponentByClass<URTSSelector>() 的取用点都照旧能查到它。
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	URTSSelector* NewSelector = NewObject<URTSSelector>(Owner, TEXT("RTSSelector"));
	if (!NewSelector)
	{
		return;
	}

	NewSelector->RegisterComponent();
	Selector = NewSelector;
}

void URTSInputRouter::EnsureNavigationTest()
{
	if (IsValid(NavigationTest))
	{
		return;
	}

	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	URTSNavigationTestComponent* NewNavigationTest =
		NewObject<URTSNavigationTestComponent>(Owner, TEXT("RTSNavigationTest"));
	if (!NewNavigationTest)
	{
		return;
	}

	NewNavigationTest->RegisterComponent();
	NavigationTest = NewNavigationTest;
}

void URTSInputRouter::EnsureCommandParamPicker()
{
	if (IsValid(CommandParamPicker))
	{
		return;
	}

	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	URTSCommandParamPicker* NewPicker = NewObject<URTSCommandParamPicker>(Owner, TEXT("RTSCommandParamPicker"));
	if (!NewPicker)
	{
		return;
	}

	NewPicker->RegisterComponent();
	NewPicker->OnPickingStateChanged.AddUniqueDynamic(this, &URTSInputRouter::HandlePickerStateChanged);
	CommandParamPicker = NewPicker;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// Enhanced Input 绑定
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSInputRouter::SetupPlayerInputComponent_Outer(UInputComponent* PlayerInputComponent)
{
	// PC 的 SetupInputComponent 可能早于本组件的 BeginPlay 执行，所以这两个入口都要自己能解析出
	// PC 与 selector，避免依赖 BeginPlay 的先后顺序。
	ResolvePlayerController();
	EnsureSelector();

	if (!PlayerController.IsValid() || !Selector)
	{
		UE_LOG(LogTemp, Warning, TEXT("[RTSInputRouter] Selection input was not bound: player controller or selector is unavailable."));
		return;
	}

	if (const auto InputComponent = Cast<UEnhancedInputComponent>(PlayerInputComponent))
	{
		// 两个鼠标动作绑定到本类自己的处理函数，由它按 InputMode 分发；不再直接绑到 selector。
		if (this->IA_MouseLeftBtn)
		{
			InputComponent->BindAction(this->IA_MouseLeftBtn, ETriggerEvent::Started, this, &URTSInputRouter::HandleMouseLeftPressed);
			InputComponent->BindAction(this->IA_MouseLeftBtn, ETriggerEvent::Triggered, this, &URTSInputRouter::HandleMouseLeftTriggered);
			InputComponent->BindAction(this->IA_MouseLeftBtn, ETriggerEvent::Completed, this, &URTSInputRouter::HandleMouseLeftReleased);
			InputComponent->BindAction(this->IA_MouseLeftBtn, ETriggerEvent::Canceled, this, &URTSInputRouter::HandleMouseLeftReleased);
		}
		if (this->IA_MouseRightBtn)
		{
			InputComponent->BindAction(this->IA_MouseRightBtn, ETriggerEvent::Started, this, &URTSInputRouter::HandleMouseRightPressed);
			InputComponent->BindAction(this->IA_MouseRightBtn, ETriggerEvent::Triggered, this, &URTSInputRouter::HandleMouseRightTriggered);
			InputComponent->BindAction(this->IA_MouseRightBtn, ETriggerEvent::Completed, this, &URTSInputRouter::HandleMouseRightReleased);
			InputComponent->BindAction(this->IA_MouseRightBtn, ETriggerEvent::Canceled, this, &URTSInputRouter::HandleMouseRightReleased);
		}

		RegisterControlGroupHotkeys(InputComponent);
	}
}

void URTSInputRouter::BindInputActions()
{
	if (!PlayerController.IsValid() || !Selector || !IA_MouseLeftBtn)
	{
		UE_LOG(LogTemp, Warning, TEXT("[RTSInputRouter] Selection input was not bound because the player controller or input action is unavailable."));
		return;
	}

	if (const auto EnhancedInputComponent = Cast<UEnhancedInputComponent>(this->PlayerController->InputComponent))
	{
		EnhancedInputComponent->BindAction(
			this->IA_MouseLeftBtn,
			ETriggerEvent::Started,
			this,
			&URTSInputRouter::HandleMouseLeftPressed
		);

		EnhancedInputComponent->BindAction(
			this->IA_MouseLeftBtn,
			ETriggerEvent::Triggered,
			this,
			&URTSInputRouter::HandleMouseLeftTriggered
		);

		EnhancedInputComponent->BindAction(
			this->IA_MouseLeftBtn,
			ETriggerEvent::Completed,
			this,
			&URTSInputRouter::HandleMouseLeftReleased
		);

		EnhancedInputComponent->BindAction(
			this->IA_MouseLeftBtn,
			ETriggerEvent::Canceled,
			this,
			&URTSInputRouter::HandleMouseLeftReleased
		);

		if (!this->IA_MouseRightBtn)
		{
			// Dynamically load it in case the CDO failed to find it during editor startup
			this->IA_MouseRightBtn = Cast<UInputAction>(StaticLoadObject(UInputAction::StaticClass(), nullptr, TEXT("/Script/EnhancedInput.InputAction'/RTSInputSystem/Inputs/IA_MouseRightBtn.IA_MouseRightBtn'")));
		}

		if (this->IA_MouseRightBtn)
		{
			UE_LOG(LogTemp, Warning, TEXT("[RTSInputRouter] IA_MouseRightBtn BOUND SUCCESSFULLY!"));
			EnhancedInputComponent->BindAction(
				this->IA_MouseRightBtn,
				ETriggerEvent::Started,
				this,
				&URTSInputRouter::HandleMouseRightPressed
			);
			EnhancedInputComponent->BindAction(
				this->IA_MouseRightBtn,
				ETriggerEvent::Triggered,
				this,
				&URTSInputRouter::HandleMouseRightTriggered
			);
			EnhancedInputComponent->BindAction(
				this->IA_MouseRightBtn,
				ETriggerEvent::Completed,
				this,
				&URTSInputRouter::HandleMouseRightReleased
			);
			EnhancedInputComponent->BindAction(
				this->IA_MouseRightBtn,
				ETriggerEvent::Canceled,
				this,
				&URTSInputRouter::HandleMouseRightReleased
			);
		}
	}
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 输入状态管理与鼠标分发
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSInputRouter::SetInputMode(ERTSInputMode NewMode)
{
	if (InputMode == NewMode)
	{
		return;
	}

	// 切换状态时把"进行中"的输入收尾，避免跨越状态的半截手势泄漏到另一个状态。
	// 例：正在框选时切走，selector 仍停在 bIsSelecting；这里主动补一次抬起。
	if (InputMode == ERTSInputMode::Normal && Selector)
	{
		FInputActionValue Empty;
		Selector->OnSelectionEnd(Empty);
	}

	// 从拾取状态切走时同步取消生成器（避免两边状态不一致）。
	if (InputMode == ERTSInputMode::CommandParamPick && CommandParamPicker
		&& CommandParamPicker->IsPicking() && NewMode != ERTSInputMode::CommandParamPick)
	{
		CommandParamPicker->StopPicking();
	}

	InputMode = NewMode;
}

void URTSInputRouter::SetNavigationTestActive(bool bActive, int32 Source)
{
	// Source 是调用来源标识（细节面板按钮：0=引擎，1=插件），目前只透传暂不参与逻辑。
	(void)Source;

	EnsureNavigationTest();

	const ERTSInputMode NewMode = bActive
		? ERTSInputMode::NavigationTest
		: ERTSInputMode::Normal;

	// 先切换输入模式（它会负责把进行中的 selector 手势收尾），再驱动组件起停，
	// 这样两边的开关始终一致。
	SetInputMode(NewMode);

	if (NavigationTest)
	{
		NavigationTest->SetOwningRouter(this);
		if (bActive)
		{
			NavigationTest->StartNavigationTest(Source);
		}
		else
		{
			NavigationTest->StopNavigationTest();
		}
	}
}

void URTSInputRouter::ToggleNavigationTest(int32 Source)
{
	(void)Source;

	EnsureNavigationTest();

	if (NavigationTest)
	{
		NavigationTest->SetOwningRouter(this);
		NavigationTest->ToggleNavigationTest(Source);

		const ERTSInputMode NewMode = NavigationTest->IsNavigationTestActive()
			? ERTSInputMode::NavigationTest
			: ERTSInputMode::Normal;

		// 先切换输入模式（它会负责把进行中的 selector 手势收尾），再驱动组件起停，
		// 这样两边的开关始终一致。
		SetInputMode(NewMode);
	}
}

bool URTSInputRouter::IsNavigationTestActive() const
{
	return InputMode == ERTSInputMode::NavigationTest;
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 指令参数拾取
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

bool URTSInputRouter::BeginPickingParams(bool (URTSCommandParamPicker::*StartFn)())
{
	if (!StartFn)
	{
		return false;
	}
	EnsureCommandParamPicker();
	if (!CommandParamPicker)
	{
		return false;
	}
	if (InputMode != ERTSInputMode::CommandParamPick && InputMode != ERTSInputMode::Normal)
	{
		return false;
	}

	// 拾取期间 selector 不能留有半截手势；与 SetInputMode 切状态时的收尾同理。
	if (InputMode == ERTSInputMode::Normal && Selector)
	{
		FInputActionValue Empty;
		Selector->OnSelectionEnd(Empty);
	}

	if (!(CommandParamPicker->*StartFn)())
	{
		return false;
	}
	//停止命令点击即发送，没有拾取阶段
	if (CommandParamPicker->IsPicking())
	{
		InputMode = ERTSInputMode::CommandParamPick;
	}
	return true;
}

bool URTSInputRouter::StartPickingPatrolParams()    { return BeginPickingParams(&URTSCommandParamPicker::StartPickingPatrol); }
bool URTSInputRouter::StartPickingChaseParams()     { return BeginPickingParams(&URTSCommandParamPicker::StartPickingChase); }
bool URTSInputRouter::StartPickingAttackParams()    { return BeginPickingParams(&URTSCommandParamPicker::StartPickingAttack); }
bool URTSInputRouter::StartPickingReinforceParams() { return BeginPickingParams(&URTSCommandParamPicker::StartPickingReinforce); }
bool URTSInputRouter::StartPickingScatterParams()   { return BeginPickingParams(&URTSCommandParamPicker::StartPickingScatter); }
bool URTSInputRouter::StartPickingMoveParams()      { return BeginPickingParams(&URTSCommandParamPicker::StartPickingMove); }
bool URTSInputRouter::StartPickingMoveAttackParams(){ return BeginPickingParams(&URTSCommandParamPicker::StartPickingMoveAttack); }
bool URTSInputRouter::StartPickingStopParams()      { return BeginPickingParams(&URTSCommandParamPicker::StartPickingStop); }

bool URTSInputRouter::StopPickingCommandParams()
{
	return CommandParamPicker && CommandParamPicker->StopPicking();
}

bool URTSInputRouter::IsPickingCommandParams() const
{
	return CommandParamPicker && CommandParamPicker->IsPicking();
}

EBehaviorState URTSInputRouter::GetPickingCommandType() const
{
	return CommandParamPicker ? CommandParamPicker->GetPickingCommandType() : EBehaviorState::Idle;
}

void URTSInputRouter::HandlePickerStateChanged(EBehaviorState CommandType)
{
	// 生成器结束拾取（完成或取消，指令类型回到 Idle）时恢复 Normal；开始拾取时本类已先行切到拾取状态。
	if (CommandType == EBehaviorState::Idle)
	{
		if (Selector)
		{
			FInputActionValue Empty;
			Selector->OnSelectionEnd(Empty);
		}
		InputMode = ERTSInputMode::Normal;
	}
	OnCommandParamPickingChanged.Broadcast(CommandType);
}


// 鼠标输入响应入口。左右键对称，各含按下 / 拖动 / 释放；每个入口内部按当前 InputMode
// 直接分发给对应状态的处理器。

void URTSInputRouter::HandleMouseLeftPressed(const FInputActionValue& Value)
{
	if (ARTSMinimalPlayerController* ctl = Cast<ARTSMinimalPlayerController>(GetPlayerController()))
	{
		if (ctl->IsCameraLockedToEntity())
		{
			ctl->HandleMouseLeftPressed(Value);
			return;
		}
	}

	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			CommandParamPicker->HandleLeftPressed();
		}
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->OnSelectionStart(Value);
		}
		break;
	case ERTSInputMode::NavigationTest:	
		if (NavigationTest)
		{
			NavigationTest->OnLeftPressed();
		}
		break;
	default:
		break;
	}
}

void URTSInputRouter::HandleMouseLeftTriggered(const FInputActionValue& Value)
{
	if (ARTSMinimalPlayerController* ctl = Cast<ARTSMinimalPlayerController>(GetPlayerController()))
	{
		if (ctl->IsCameraLockedToEntity())
		{
			ctl->HandleMouseLeftTriggered(Value);
			return;
		}
	}
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			CommandParamPicker->HandleLeftTriggered();
		}
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->OnUpdateSelection(Value);
		}
		break;
	case ERTSInputMode::NavigationTest:
		if (NavigationTest)
		{
			NavigationTest->OnLeftTriggered();
		}
		break;
	default:
		break;
	}
}

void URTSInputRouter::HandleMouseLeftReleased(const FInputActionValue& Value)
{
	if (ARTSMinimalPlayerController* ctl = Cast<ARTSMinimalPlayerController>(GetPlayerController()))
	{
		if (ctl->IsCameraLockedToEntity())
		{
			ctl->HandleMouseLeftReleased(Value);
			return;
		}
	}
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			CommandParamPicker->HandleLeftReleased();
		}
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->OnSelectionEnd(Value);
		}
		break;
	case ERTSInputMode::NavigationTest:
		if (NavigationTest)
		{
			NavigationTest->OnLeftReleased();
		}
		break;
	default:
		break;
	}
}

void URTSInputRouter::HandleMouseRightPressed(const FInputActionValue& Value)
{
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			CommandParamPicker->HandleRightPressed();
		}
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->HandleMouseRightPressed();
		}
		break;
	case ERTSInputMode::NavigationTest:
		if (NavigationTest)
		{
			NavigationTest->OnRightPressed();
		}
		break;
	default:
		break;
	}
}

void URTSInputRouter::HandleMouseRightTriggered(const FInputActionValue& Value)
{
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		break;
	case ERTSInputMode::Normal:
		break;
	case ERTSInputMode::NavigationTest:
		break;
	default:
		break;
	}
}

void URTSInputRouter::HandleMouseRightReleased(const FInputActionValue& Value)
{
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->HandleMouseRightReleased();
		}
		break;
	case ERTSInputMode::NavigationTest:
		break;
	default:
		break;
	}
}


// ── Slate 预处理器事件的按状态分发 ──────────────────────────────────────────────────────────
//
// 与鼠标左右键的入口同构：外部（FRTSSelectorInputProcessor）只调这里，本类按 InputMode 分发。

void URTSInputRouter::HandlePointerMoved()
{
	if (ARTSMinimalPlayerController* ctl = Cast<ARTSMinimalPlayerController>(GetPlayerController()))
	{
		if (ctl->IsCameraLockedToEntity())
		{
			return;
		}
	}
	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			CommandParamPicker->HandlePointerMoved();
		}
		break;
	case ERTSInputMode::Normal:
		if (Selector)
		{
			Selector->HandlePointerMoved();
		}
		break;
	case ERTSInputMode::NavigationTest:
		break;
	default:
		break;
	}
}

bool URTSInputRouter::HandleKeyDown(FKey key, bool isShiftDown, bool isCtrlDown, bool isAltDown, bool isCommandDown, bool bIsRepeat)
{
	if (ARTSMinimalPlayerController* ctl = Cast<ARTSMinimalPlayerController>(GetPlayerController()))
	{
		if (ctl->IsCameraLockedToEntity())
		{
			return false;
		}
	}

	switch (InputMode)
	{
	case ERTSInputMode::CommandParamPick:
		if (CommandParamPicker)
		{
			return CommandParamPicker->HandleKeyDown(key, bIsRepeat);
		}
	case ERTSInputMode::Normal:
		return HandleNormalKeyDown(key, isShiftDown, isCtrlDown, isAltDown, isCommandDown,bIsRepeat);
	case ERTSInputMode::NavigationTest:
	default:
		return false;
	}
}


bool URTSInputRouter::HandleNormalKeyDown(FKey key, bool isShiftDown, bool isCtrlDown, bool isAltDown, bool isCommandDown, bool bIsRepeat)
{
	if (key != EKeys::Tab || isShiftDown || isCtrlDown || isAltDown || isCommandDown)
	{
		return false;
	}
	APlayerController* PC = GetPlayerController();
	ULocalPlayer* LocalPlayer = PC ? PC->GetLocalPlayer() : nullptr;
	if (!LocalPlayer)
	{
		return false;
	}
	if (URTSSelectionSubsystem* Selection = LocalPlayer->GetSubsystem<URTSSelectionSubsystem>())
	{
		// Selection owns Tab before Slate turns it into focus navigation. A held key stays consumed.
		if (!bIsRepeat) Selection->CycleGroup();
		return true;
	}
	return false;
}


void URTSInputRouter::BindInputMappingContext()
{
	ResolvePlayerController();
	if (PlayerController.IsValid() && PlayerController->GetLocalPlayer())
	{
		if (const auto Input = PlayerController->GetLocalPlayer()->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>())
		{
			PlayerController->bShowMouseCursor = true;

			// Keep camera, UI, and project-level contexts that may already be active.
			if (!Input->HasMappingContext(this->InputMappingContext))
			{
				Input->AddMappingContext(this->InputMappingContext, 0);
			}
		}
	}
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// Slate 预处理器的注册 / 反注册
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSInputRouter::RegisterSelectionInputProcessor()
{
	if (SelectionInputProcessor.IsValid()
		|| !FSlateApplication::IsInitialized())
	{
		return;
	}
	SelectionInputProcessor =
		MakeShared<FRTSSelectorInputProcessor>(this);
	FSlateApplication::Get().RegisterInputPreProcessor(
		SelectionInputProcessor);
}

void URTSInputRouter::UnregisterSelectionInputProcessor()
{
	if (SelectionInputProcessor.IsValid()
		&& FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(
			SelectionInputProcessor);
	}
	SelectionInputProcessor.Reset();
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 控制组热键
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSInputRouter::RegisterControlGroupHotkeys(UInputComponent* InputComponent)
{
	if (!InputComponent)
	{
		const URTSInputPanelSettings* Settings = GetDefault<URTSInputPanelSettings>();
		if (!PlayerController.IsValid() || !PlayerController->InputComponent || (Settings && !Settings->bEnableControlGroupHotkeys))
		{
			return;
		}

		UnregisterControlGroupHotkeys();
	}

	UWorld* InputWorld = GetWorld();
	if (!InputWorld)
	{
		return;
	}

	if (InputComponent)
	{
		ControlGroupInputComponent = InputComponent;
	}
	else
	{
		ControlGroupInputComponent = NewObject<UInputComponent>(PlayerController.Get());
		if (!ControlGroupInputComponent)
		{
			return;
		}

		ControlGroupInputComponent->Priority = 10;
		ControlGroupInputComponent->bBlockInput = false;
		ControlGroupInputComponent->RegisterComponentWithWorld(InputWorld);
		PlayerController->PushInputComponent(ControlGroupInputComponent);
		ControlGroupInputOwner = PlayerController;
	}

	const FKey NumberKeys[] =
	{
		EKeys::Zero, EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four,
		EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine
	};
	const FKey NumpadKeys[] =
	{
		EKeys::NumPadZero, EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour,
		EKeys::NumPadFive, EKeys::NumPadSix, EKeys::NumPadSeven, EKeys::NumPadEight, EKeys::NumPadNine
	};

	auto AddBinding = [this](const FKey& Key, int32 GroupIndex, bool bShift, bool bControl, bool bAlt)
	{
		FInputKeyBinding Binding(FInputChord(Key, bShift, bControl, bAlt, false), IE_Pressed);
		Binding.bConsumeInput = true;
		Binding.KeyDelegate.GetDelegateForManualSet().BindLambda([WeakThis = TWeakObjectPtr<URTSInputRouter>(this), GroupIndex]()
		{
			if (URTSInputRouter* Router = WeakThis.Get())
			{
				if (URTSSelector* SelectorComponent = Router->GetSelector())
				{
					SelectorComponent->HandleControlGroupHotkey(GroupIndex);
				}
			}
		});
		ControlGroupInputComponent->KeyBindings.Add(MoveTemp(Binding));
	};

	for (int32 GroupIndex = 0; GroupIndex <= 9; ++GroupIndex)
	{
		for (const FKey Key : { NumberKeys[GroupIndex], NumpadKeys[GroupIndex] })
		{
			AddBinding(Key, GroupIndex, false, false, false);
			AddBinding(Key, GroupIndex, false, true, false);
			AddBinding(Key, GroupIndex, true, false, false);
			AddBinding(Key, GroupIndex, false, false, true);
		}
	}
}

void URTSInputRouter::UnregisterControlGroupHotkeys()
{
	if (!ControlGroupInputComponent)
	{
		return;
	}

	if (ControlGroupInputOwner.IsValid())
	{
		ControlGroupInputOwner->PopInputComponent(ControlGroupInputComponent);
	}
	ControlGroupInputComponent->DestroyComponent();
	ControlGroupInputComponent = nullptr;
	ControlGroupInputOwner.Reset();
}

//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//
// 软件光标
//——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————//

void URTSInputRouter::InstallStrategyMouseCursors()
{
	const URTSInputPanelSettings* Settings = GetDefault<URTSInputPanelSettings>();
	ULocalPlayer* LocalPlayer = PlayerController.IsValid()
		? PlayerController->GetLocalPlayer()
		: nullptr;
	UGameViewportClient* ViewportClient = LocalPlayer
		? LocalPlayer->ViewportClient
		: nullptr;
	if (!Settings
		|| !Settings->bEnableStrategyMouseCursor
		|| !ViewportClient)
	{
		return;
	}

	// 启用软件光标并为三种状态设置 RTS 指针。
	ViewportClient->SetUseSoftwareCursorWidgets(true);
	ViewportClient->SetSoftwareCursorWidget(
		EMouseCursor::Default,
		SNew(SRTSStrategyCursor)
		.Style(ERTSStrategyCursorStyle::Normal));
	ViewportClient->SetSoftwareCursorWidget(
		EMouseCursor::GrabHand,
		SNew(SRTSStrategyCursor)
		.Style(ERTSStrategyCursorStyle::Selectable));
	ViewportClient->SetSoftwareCursorWidget(
		EMouseCursor::Crosshairs,
		SNew(SRTSStrategyCursor)
		.Style(ERTSStrategyCursorStyle::Targeting));
	ViewportClient->SetSoftwareCursorWidget(
		EMouseCursor::Custom,
		SNew(SRTSStrategyCursor)
		.Style(ERTSStrategyCursorStyle::Aim));

	PlayerController->DefaultMouseCursor = EMouseCursor::Default;
	PlayerController->CurrentMouseCursor = EMouseCursor::Default;
}

void URTSInputRouter::RestoreStrategyMouseCursors()
{
	ULocalPlayer* LocalPlayer = PlayerController.IsValid()
		? PlayerController->GetLocalPlayer()
		: nullptr;
	if (UGameViewportClient* ViewportClient =
		LocalPlayer ? LocalPlayer->ViewportClient : nullptr)
	{
		// 清空三种状态的软件光标并重建。
		ViewportClient->SetSoftwareCursorWidget(
			EMouseCursor::Default,
			TSharedPtr<SWidget>());
		ViewportClient->SetSoftwareCursorWidget(
			EMouseCursor::GrabHand,
			TSharedPtr<SWidget>());
		ViewportClient->SetSoftwareCursorWidget(
			EMouseCursor::Crosshairs,
			TSharedPtr<SWidget>());
		ViewportClient->SetSoftwareCursorWidget(
			EMouseCursor::Custom,
			TSharedPtr<SWidget>());
		ViewportClient->RebuildCursors();
	}
}
