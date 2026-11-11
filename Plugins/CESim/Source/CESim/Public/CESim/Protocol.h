// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

CESIM_API DECLARE_LOG_CATEGORY_EXTERN(LogCESim, Log, All);

/**
 * Session protocol between the authoritative server and its clients.
 *
 * Messages are byte arrays so any transport can carry them: direct calls in
 * tests, Unreal RPCs for the host's own client (in memory) and remote clients
 * (network). Forms are always identified by FFormKey (plugin name + local ID),
 * never by load-order slot.
 */
namespace CESim
{
	inline constexpr uint16 ProtocolVersion = 1;

	/** Player IDs start at 1; 0 means "the world" (no triggering player). */
	using FPlayerId = uint32;

	enum class EMessage : uint8
	{
		Hello = 1,      // client -> server: protocol, name, shared (Tier 3) mods
		Welcome = 2,    // server -> client: your player ID, then a full snapshot
		Reject = 3,     // server -> client: why you can't join
		SetRequest = 4, // client -> server: please change a value
		SetDenied = 5,  // server -> client: your request lost (first come, first served)
		Delta = 6,      // server -> client: changes since the last delta
	};

	/** A Tier 3 (shared content) mod that every player must have, identical. */
	struct CESIM_API FSharedMod
	{
		FString FileName;
		uint64 Hash = 0;

		friend bool operator==(const FSharedMod& A, const FSharedMod& B) { return A.Hash == B.Hash && A.FileName.Equals(B.FileName, ESearchCase::IgnoreCase); }
		friend FArchive& operator<<(FArchive& Ar, FSharedMod& M) { return Ar << M.FileName << M.Hash; }
	};

	/** Well-known value slots on a form. Game systems add more as they're built. */
	namespace Fields
	{
		inline constexpr uint16 QuestStage = 1;
		inline constexpr uint16 Enabled = 2;
		inline constexpr uint16 ItemCount = 3;
	}

	/** One authoritative value: a field on a form. */
	struct CESIM_API FFieldKey
	{
		FFormKey Form;
		uint16 Field = 0;

		friend bool operator==(const FFieldKey& A, const FFieldKey& B) { return A.Field == B.Field && A.Form == B.Form; }
		friend uint32 GetTypeHash(const FFieldKey& K) { return HashCombine(GetTypeHash(K.Form), ::GetTypeHash(K.Field)); }
		FString ToString() const { return FString::Printf(TEXT("%s#%u"), *Form.ToString(), Field); }
	};

	struct CESIM_API FFieldChange
	{
		FFieldKey Key;
		int64 Value = 0;
		/** The player who caused the change (0 = the world). */
		FPlayerId ByPlayer = 0;
	};

	struct FHello { uint16 Protocol = ProtocolVersion; FString PlayerName; TArray<FSharedMod> SharedMods; };
	struct FWelcome { FPlayerId PlayerId = 0; double GameHours = 0; TArray<FFieldChange> State; };
	struct FReject { FString Reason; TArray<FString> MissingMods; TArray<FString> ExtraMods; };
	struct FSetRequest { uint32 RequestId = 0; FFieldKey Key; int64 Value = 0; bool bHasExpected = false; int64 Expected = 0; };
	struct FSetDenied { uint32 RequestId = 0; FFieldKey Key; bool bHasCurrent = false; int64 Current = 0; };
	struct FDelta { bool bHasGameHours = false; double GameHours = 0; TArray<FFieldChange> Changes; };

	CESIM_API TArray<uint8> Encode(const FHello& M);
	CESIM_API TArray<uint8> Encode(const FWelcome& M);
	CESIM_API TArray<uint8> Encode(const FReject& M);
	CESIM_API TArray<uint8> Encode(const FSetRequest& M);
	CESIM_API TArray<uint8> Encode(const FSetDenied& M);
	CESIM_API TArray<uint8> Encode(const FDelta& M);

	/** Message type of an encoded message, or 0 if empty. */
	CESIM_API EMessage PeekType(TConstArrayView<uint8> Bytes);

	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FHello& Out);
	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FWelcome& Out);
	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FReject& Out);
	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FSetRequest& Out);
	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FSetDenied& Out);
	CESIM_API bool Decode(TConstArrayView<uint8> Bytes, FDelta& Out);

	/**
	 * Splits messages into small frames for transports with size limits (Unreal
	 * RPC arrays), and reassembles them. Frames must arrive in order (reliable,
	 * ordered transport). Each frame: 1 flag byte (bit 0 = last) + payload.
	 */
	inline constexpr int32 MaxFramePayload = 1024;
	CESIM_API TArray<TArray<uint8>> SplitFrames(TConstArrayView<uint8> Message);

	class CESIM_API FFrameAssembler
	{
	public:
		/** Returns true and fills OutMessage when a frame completes a message. */
		bool Add(TConstArrayView<uint8> Frame, TArray<uint8>& OutMessage);
	private:
		TArray<uint8> Pending;
	};
}
