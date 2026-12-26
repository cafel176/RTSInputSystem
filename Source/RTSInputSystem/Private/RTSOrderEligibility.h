#pragma once

#include "MassAPISubsystem.h"
#if __has_include("Fragments/Communication.h")
#include "Fragments/Communication.h"
#endif

// All command paths must check the link before mutating a task or a queue.
// Do not use bRequireLinkForAction here: it only controls existing orders.
inline bool CanReceiveRTSOrder(UMassAPISubsystem& Mass, const FEntityHandle& Entity)
{
	if (!Mass.IsValid(Entity)) return false;
#if __has_include("Fragments/Communication.h")
	const FCommunicationConfig* Config = Mass.GetFragmentPtr<FCommunicationConfig>(Entity);
	if (Config && Config->bEnable)
	{
		const FCommunication* Communication = Mass.GetFragmentPtr<FCommunication>(Entity);
		return Communication && Communication->bConnected;
	}
#endif
	return true;
}
