// SPDX-License-Identifier: MIT
#include "CESim/Protocol.h"

#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

namespace CESim
{
	namespace
	{
		void Serialize(FArchive& Ar, FFormKey& Key)
		{
			FString Plugin = Ar.IsLoading() ? FString() : (Key.IsNull() ? FString() : Key.Plugin.ToString());
			uint32 Local = Key.LocalId;
			Ar << Plugin << Local;
			if (Ar.IsLoading())
			{
				Key = Plugin.IsEmpty() ? FFormKey() : FFormKey(FName(*Plugin), Local);
			}
		}

		void Serialize(FArchive& Ar, FFieldKey& Key)
		{
			Serialize(Ar, Key.Form);
			Ar << Key.Field;
		}

		void Serialize(FArchive& Ar, FFieldChange& C)
		{
			Serialize(Ar, C.Key);
			Ar << C.Value << C.ByPlayer;
		}

		void Serialize(FArchive& Ar, FSharedMod& M) { Ar << M; }
		void Serialize(FArchive& Ar, FString& S) { Ar << S; }

		/** Arrays with a sanity check so corrupt input can't trigger huge allocations. */
		template <typename T>
		void SerializeArray(FArchive& Ar, TArray<T>& Items)
		{
			int32 Num = Items.Num();
			Ar << Num;
			if (Ar.IsLoading())
			{
				if (Num < 0 || int64(Num) > Ar.TotalSize() - Ar.Tell())
				{
					Ar.SetError();
					return;
				}
				Items.SetNum(Num);
			}
			for (T& Item : Items)
			{
				Serialize(Ar, Item);
				if (Ar.IsError())
				{
					return;
				}
			}
		}

		void Body(FArchive& Ar, FHello& M) { Ar << M.Protocol << M.PlayerName; SerializeArray(Ar, M.SharedMods); }
		void Body(FArchive& Ar, FWelcome& M) { Ar << M.PlayerId << M.GameHours; SerializeArray(Ar, M.State); }
		void Body(FArchive& Ar, FReject& M) { Ar << M.Reason; SerializeArray(Ar, M.MissingMods); SerializeArray(Ar, M.ExtraMods); }
		void Body(FArchive& Ar, FSetRequest& M) { Ar << M.RequestId; Serialize(Ar, M.Key); Ar << M.Value << M.bHasExpected << M.Expected; }
		void Body(FArchive& Ar, FSetDenied& M) { Ar << M.RequestId; Serialize(Ar, M.Key); Ar << M.bHasCurrent << M.Current; }
		void Body(FArchive& Ar, FDelta& M) { Ar << M.bHasGameHours << M.GameHours; SerializeArray(Ar, M.Changes); }

		template <typename T>
		TArray<uint8> EncodeAs(EMessage Type, const T& Message)
		{
			TArray<uint8> Bytes;
			FMemoryWriter Ar(Bytes);
			uint8 TypeByte = uint8(Type);
			Ar << TypeByte;
			Body(Ar, const_cast<T&>(Message));
			return Bytes;
		}

		template <typename T>
		bool DecodeAs(EMessage Type, TConstArrayView<uint8> Bytes, T& Out)
		{
			if (PeekType(Bytes) != Type)
			{
				return false;
			}
			Out = T();
			FMemoryReaderView Ar(MakeArrayView(Bytes.GetData(), Bytes.Num()));
			uint8 TypeByte = 0;
			Ar << TypeByte;
			Body(Ar, Out);
			return !Ar.IsError() && Ar.Tell() == Ar.TotalSize();
		}
	}

	TArray<uint8> Encode(const FHello& M) { return EncodeAs(EMessage::Hello, M); }
	TArray<uint8> Encode(const FWelcome& M) { return EncodeAs(EMessage::Welcome, M); }
	TArray<uint8> Encode(const FReject& M) { return EncodeAs(EMessage::Reject, M); }
	TArray<uint8> Encode(const FSetRequest& M) { return EncodeAs(EMessage::SetRequest, M); }
	TArray<uint8> Encode(const FSetDenied& M) { return EncodeAs(EMessage::SetDenied, M); }
	TArray<uint8> Encode(const FDelta& M) { return EncodeAs(EMessage::Delta, M); }

	EMessage PeekType(TConstArrayView<uint8> Bytes)
	{
		return Bytes.Num() > 0 ? EMessage(Bytes[0]) : EMessage(0);
	}

	bool Decode(TConstArrayView<uint8> Bytes, FHello& Out) { return DecodeAs(EMessage::Hello, Bytes, Out); }
	bool Decode(TConstArrayView<uint8> Bytes, FWelcome& Out) { return DecodeAs(EMessage::Welcome, Bytes, Out); }
	bool Decode(TConstArrayView<uint8> Bytes, FReject& Out) { return DecodeAs(EMessage::Reject, Bytes, Out); }
	bool Decode(TConstArrayView<uint8> Bytes, FSetRequest& Out) { return DecodeAs(EMessage::SetRequest, Bytes, Out); }
	bool Decode(TConstArrayView<uint8> Bytes, FSetDenied& Out) { return DecodeAs(EMessage::SetDenied, Bytes, Out); }
	bool Decode(TConstArrayView<uint8> Bytes, FDelta& Out) { return DecodeAs(EMessage::Delta, Bytes, Out); }

	TArray<TArray<uint8>> SplitFrames(TConstArrayView<uint8> Message)
	{
		TArray<TArray<uint8>> Frames;
		int32 At = 0;
		do
		{
			const int32 Len = FMath::Min(MaxFramePayload, Message.Num() - At);
			const bool bLast = At + Len >= Message.Num();
			TArray<uint8>& Frame = Frames.AddDefaulted_GetRef();
			Frame.Reserve(Len + 1);
			Frame.Add(bLast ? 1 : 0);
			Frame.Append(Message.GetData() + At, Len);
			At += Len;
		} while (At < Message.Num());
		return Frames;
	}

	bool FFrameAssembler::Add(TConstArrayView<uint8> Frame, TArray<uint8>& OutMessage)
	{
		if (Frame.Num() == 0)
		{
			return false;
		}
		Pending.Append(Frame.GetData() + 1, Frame.Num() - 1);
		if ((Frame[0] & 1) == 0)
		{
			return false;
		}
		OutMessage = MoveTemp(Pending);
		Pending.Reset();
		return true;
	}
}
