#pragma once

// When the program crashes it leaves something to look into: Crashes/<time>.dmp (opens in Visual
// Studio) next to the log, and a message that says where. Install() once, at the start
namespace CrashReport
{
	void Install();
}
