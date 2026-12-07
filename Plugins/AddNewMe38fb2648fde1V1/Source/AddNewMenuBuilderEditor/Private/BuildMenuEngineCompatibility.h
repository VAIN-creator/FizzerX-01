// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "Engine/StreamableManager.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/SoftObjectPath.h"

namespace BuildMenuEngineCompatibility
{
	/**
	 * Requests a soft object asynchronously on every supported engine version.
	 * Older supported toolchains that do not expose FSoftObjectPath::LoadAsync use
	 * the engine's streamable manager instead.
	 */
	inline void RequestAsyncSoftObjectPath(const FSoftObjectPath& Path, TFunction<void(UObject*)> Completion)
	{
		const TSharedRef<TFunction<void(UObject*)>> CompletionRef = MakeShared<TFunction<void(UObject*)>>(MoveTemp(Completion));

#if !UE_VERSION_OLDER_THAN(5, 7, 0)
		Path.LoadAsync(FLoadSoftObjectPathAsyncDelegate::CreateLambda(
			[CompletionRef](const FSoftObjectPath&, UObject* LoadedObject)
			{
				(*CompletionRef)(LoadedObject);
			}));
#else
		static FStreamableManager StreamableManager;
		const FSoftObjectPath RequestedPath = Path;
		StreamableManager.RequestAsyncLoad(
			RequestedPath,
			FStreamableDelegate::CreateLambda(
				[RequestedPath, CompletionRef]()
				{
					(*CompletionRef)(RequestedPath.ResolveObject());
				}),
			FStreamableManager::AsyncLoadHighPriority);
#endif
	}
}
