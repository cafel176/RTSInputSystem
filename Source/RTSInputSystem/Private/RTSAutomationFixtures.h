// Copyright 2026 Winyunq. All Rights Reserved.
#pragma once

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/App.h"

namespace RTSAutomationFixtures
{
	// Choose the host independently of the assets under test. Removing an asset must not switch suites.
	inline bool IsMassSim()
	{
		return FCString::Stricmp(FApp::GetProjectName(), TEXT("MASSSIM")) == 0;
	}
}
#endif
