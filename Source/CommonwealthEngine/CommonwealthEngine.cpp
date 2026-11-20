// SPDX-License-Identifier: MIT
#include "CommonwealthEngine.h"
#include "Modules/ModuleManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformStackWalk.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"

DEFINE_LOG_CATEGORY(LogCommonwealth);

namespace
{
	TAutoConsoleVariable<float> CVarHitchStacks(TEXT("ce.Debug.HitchStacks"), 0.f,
		TEXT("Diagnostics: when a game-thread frame runs longer than this (milliseconds), log the game thread's call stack ")
		TEXT("(again at each further multiple, up to 4 times a frame), to see what stalls it; 0 = off."));

	/** Watches the game thread's frame counter from its own thread; a frame stuck too long gets its stack logged. */
	class FHitchWatch : public FRunnable
	{
	public:
		virtual uint32 Run() override
		{
			uint64 LastFrame = 0;
			double Since = FPlatformTime::Seconds();
			int32 Dumps = 0;
			while (!bStop)
			{
				FPlatformProcess::Sleep(0.02f);
				const float Ms = CVarHitchStacks.GetValueOnAnyThread();
				const uint64 Frame = GFrameCounter;
				const double Now = FPlatformTime::Seconds();
				if (Frame != LastFrame || Ms <= 0.f)
				{
					LastFrame = Frame;
					Since = Now;
					Dumps = 0;
					continue;
				}
				if (Dumps < 4 && (Now - Since) * 1000.0 > Ms * (Dumps + 1))
				{
					++Dumps;
					static ANSICHAR Stack[65536];
					Stack[0] = 0;
					FPlatformStackWalk::ThreadStackWalkAndDump(Stack, sizeof(Stack), 0, GGameThreadId);
					UE_LOG(LogCommonwealth, Log, TEXT("Hitch watch: frame %llu running %.0f ms; game thread:\n%s"), Frame, (Now - Since) * 1000.0, ANSI_TO_TCHAR(Stack));
				}
			}
			return 0;
		}
		virtual void Stop() override { bStop = true; }
		TAtomic<bool> bStop{ false };
	};

	class FCommonwealthEngineModule : public FDefaultGameModuleImpl
	{
	public:
		virtual void StartupModule() override
		{
			Watch = MakeUnique<FHitchWatch>();
			Thread.Reset(FRunnableThread::Create(Watch.Get(), TEXT("CEHitchWatch"), 0, TPri_BelowNormal));
		}
		virtual void ShutdownModule() override
		{
			if (Thread)
			{
				Thread->Kill(true);
				Thread.Reset();
			}
			Watch.Reset();
		}
	private:
		TUniquePtr<FHitchWatch> Watch;
		TUniquePtr<FRunnableThread> Thread;
	};
}

IMPLEMENT_PRIMARY_GAME_MODULE(FCommonwealthEngineModule, CommonwealthEngine, "CommonwealthEngine");
