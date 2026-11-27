// Copyright 2024 Jesus Bracho All Rights Reserved.

#include "RTSInputSystem.h"
#include "RTSInputPanelSettings.h"
#include "RTSRlCommandHandler.h"
#include "MassBattleSystemSubsystem.h"
#include "Engine/World.h" // FWorldDelegates：子系统未就绪时兜底注入处理器
#include "GameplayTagsManager.h"

#define LOCTEXT_NAMESPACE "FRTSInputSystemModule"

DEFINE_LOG_CATEGORY(LogRTSInputSystem);

void FRTSInputSystemModule::StartupModule()
{
	// 创建 RL 命令处理器并注入 MassBattleSystem 子系统：OnRlFastAdvance 下发的
	// Move / AttackMove 命令由此改走 RTS 输入侧的命令链路（IssueCommandForEntities）。
	// 子系统实例此时可能尚未创建（GameInstance 子系统随世界启动），
	// 因此这里用实例指针记录，在子系统 Initialize 后的首次可用时机设置。
	// 做法：直接在 UMassBattleSystemSubsystem::Initialize 完成后由世界初始化回调补设 ——
	// 简化为：在子系统存在时立即设置，否则挂 OnPostWorldInitialization 补设。
	// 见文件底部的 HandleRlCommandHandlerInjection()。
	HandleRlCommandHandlerInjection();

	UGameplayTagsManager& TagsManager = UGameplayTagsManager::Get();
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Move")), TEXT("Default RTS unit move command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Attack")), TEXT("Default RTS unit attack command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Stop")), TEXT("Default RTS unit stop command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Hold")), TEXT("Default RTS unit hold command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Patrol")), TEXT("Default RTS unit patrol command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Factory")), TEXT("Default RTS build command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.University")), TEXT("Default RTS build command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Barracks")), TEXT("Default RTS build command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.TankFactory")), TEXT("Officer constructs a 4x4 tank factory."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.VehicleFactory")), TEXT("Officer constructs a 4x4 vehicle and artillery factory."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.VehicleDepot")), TEXT("Default RTS build command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Airfield")), TEXT("Default RTS build command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Shipyard")), TEXT("City constructs an 8x8 coastal shipyard."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.ResearchCenter")), TEXT("City constructs a 2x2 research center."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.IndustrialPark")), TEXT("City constructs a 2x2 industrial expansion hub."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Refinery")), TEXT("City constructs a 3x3 petroleum refinery."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.City.EstablishCapital")), TEXT("Establish the selected captured city as capital."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.City.BuildBase")), TEXT("Build a military base inside the selected captured city."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.City.Transfer")), TEXT("Transfer the selected city to an allied team."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Defense")), TEXT("Officer orders nearby infantry to construct a defensive building."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.GarrisonBunker")), TEXT("Officer construction: GarrisonBunker."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.MortarBunker")), TEXT("Officer construction: MortarEmplacement."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.CoastalBattery")), TEXT("Officer construction: CoastalBattery."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.FieldCover")), TEXT("Officer orders nearby infantry to construct the merged sandbag field cover."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.MachineGunBunker")), TEXT("Officer orders nearby infantry to construct a turreted machine-gun bunker."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.AntiTankBunker")), TEXT("Officer orders nearby infantry to construct a turreted anti-tank bunker."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.AntiAircraftEmplacement")), TEXT("Officer orders nearby infantry to construct a twin-autocannon anti-aircraft emplacement."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.AntiTankObstacle")), TEXT("Officer orders nearby infantry to construct anti-tank obstacles."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.BarbedWire")), TEXT("Officer orders nearby infantry to construct barbed wire."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Build.Production")), TEXT("Officer constructs and enters a production building."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Menu.Build.Defense")), TEXT("Open the officer defensive-construction command card."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Menu.Build.Production")), TEXT("Open the officer production-construction command card."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Menu.Back")), TEXT("Return to the parent command card."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Train.Officer")), TEXT("Default RTS train command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Train.Militia")), TEXT("Default RTS train command"));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Navy.OpenProduction")), TEXT("Open naval production panel."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Air.OpenProduction")), TEXT("Open air production panel."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Decision.OpenPanel")), TEXT("Open player decision panel."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Market.OpenForeignUnits")), TEXT("Open foreign arms market panel."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Research.OpenPanel")), TEXT("Open research panel."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Command.Structure.Upgrade")), TEXT("Upgrade an owned economy structure after its required technology is researched."));

	// Country assets are implementations of these universal unit classes. Unit classes
	// supply default button cards; a nation's subtype index never creates a skill.
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Officer")), TEXT("Universal officer class; all national officer implementations inherit officer capabilities."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Infantry")), TEXT("Universal infantry class."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Armor")), TEXT("Universal armored fighting vehicle class."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Artillery")), TEXT("Universal artillery class."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Structure")), TEXT("Universal structure class."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Air")), TEXT("Universal air unit class."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.UnitClass.Naval")), TEXT("Universal naval unit class."));

	// Mass-first hierarchical quick-selection protocol shared by TopSelect, UMG query buttons,
	// Actor-backed selectables, and Mass unit protocol records.
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army")), TEXT("All controllable military units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Ground")), TEXT("All ground military units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Ground.Infantry")), TEXT("Infantry units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Ground.Armor")), TEXT("Armored units and combat vehicles."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Ground.Artillery")), TEXT("Artillery and indirect-fire units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Ground.Engineer")), TEXT("Engineer units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Air")), TEXT("Aircraft."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Army.Naval")), TEXT("Naval units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Worker")), TEXT("Worker or builder units."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure")), TEXT("All selectable structures."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Defense")), TEXT("Defensive structures."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.City")), TEXT("Cities."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.University")), TEXT("Universities."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Research")), TEXT("Research structures."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Government")), TEXT("Government structures."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Port")), TEXT("Ports and shipyards."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Airport")), TEXT("Airports and airfields."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.Barracks")), TEXT("Barracks."));
	TagsManager.AddNativeGameplayTag(FName(TEXT("RTS.Selection.Structure.MilitaryCamp")), TEXT("Military camps and bases."));

	RTSUnitTypeProtocol::GetSettings();
}

void FRTSInputSystemModule::HandleRlCommandHandlerInjection()
{
	// UMassBattleSystemSubsystem 是 GameInstance 子系统，随游戏实例创建；
	// 模块启动（StartupModule）时它通常已存在（编辑器/单地图启动流程中 GameInstance 早于模块可见）。
	// 若尚未创建，挂一次 OnPostWorldInitialization 兜底：首个世界初始化时子系统一定可用。
	if (UMassBattleSystemSubsystem* Subsystem = UMassBattleSystemSubsystem::GetInstance())
	{
		Subsystem->SetRlCommandHandler(TUniquePtr<FRlCommandHandler>(new FRTSRlCommandHandler()));
		return;
	}

	FWorldDelegates::OnPostWorldInitialization.AddLambda(
		[](UWorld* World, const FWorldInitializationValues)
		{
			if (UMassBattleSystemSubsystem* Subsystem = UMassBattleSystemSubsystem::GetInstance())
			{
				// SetRlCommandHandler 内部覆盖式赋值，重复触发无副作用。
				Subsystem->SetRlCommandHandler(TUniquePtr<FRlCommandHandler>(new FRTSRlCommandHandler()));
			}
		});
}

void FRTSInputSystemModule::ShutdownModule()
{
	// This function may be called during shutdown to clean up your module.  For modules that support dynamic reloading,
	// we call this function before unloading the module.
}

#undef LOCTEXT_NAMESPACE
	
IMPLEMENT_MODULE(FRTSInputSystemModule, RTSInputSystem)
