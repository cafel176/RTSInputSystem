// Copyright 2024 Jesus Bracho All Rights Reserved.

using UnrealBuildTool;
using System.Linq;

public class RTSInputSystem : ModuleRules
{
	public RTSInputSystem(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicIncludePaths.AddRange(
			new string[]
			{
			}
		);

		PrivateIncludePaths.AddRange(
			new string[]
			{
			}
		);

		PublicDependencyModuleNames.AddRange(
			new[]
			{
				"Core",
				"CoreUObject",
				"DeveloperSettings",
				"Engine",
				"AIModule",
				"NavigationSystem", // UNavigationSystemV1 / ANavigationData：导航测试组件做通路检查
				"EnhancedInput",
				"GameplayTags",
				"InputCore",
				"MassAPI",
				"MassBattle",
				"MassCore",
				"MassEntity",
				"Niagara",
				"SlateCore",
				"UMG"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new[]
			{
				"FlowFieldCanvas",
				"Slate",
				"ProceduralMeshComponent",
				"Projects",
				"RenderCore",
				"RHI"
			}
		);

		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
			}
		);

		// MassBattleSystem is supplied by MASSSIM. Standalone and mobile projects only need MassBattle.
		bool bWithBattleSystem = (Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Linux)
			&& !Target.DisablePlugins.Contains("MassBattleSystem")
			&& Plugins.GetPlugin("MassBattleSystem") != null;
		PublicDefinitions.Add("WITH_RTS_MASS_BATTLE_SYSTEM=" + (bWithBattleSystem ? "1" : "0"));
		if (bWithBattleSystem)
		{
			PublicDependencyModuleNames.Add("MassBattleSystem");
			PrivateDependencyModuleNames.Add("MassBattleInput");
			// gRPC headers included by MassBattleSystem use throw, including on Linux.
			bEnableExceptions = true;
		}

		// The standalone card battle uses its own UI instead of the RTS HUD images.
		if (Target.ProjectFile == null || Target.ProjectFile.GetFileNameWithoutExtension() != "CardBattleMobile")
		{
			RuntimeDependencies.Add(
				"$(PluginDir)/Content/Portraits/Source/...",
				StagedFileType.NonUFS);
			RuntimeDependencies.Add(
				"$(PluginDir)/Content/CommandIcons/Source/...",
				StagedFileType.NonUFS);
		}
	}
}
