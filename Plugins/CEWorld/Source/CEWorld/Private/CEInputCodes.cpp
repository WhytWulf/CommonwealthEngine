// SPDX-License-Identifier: MIT
#include "CEWorld/CEInputCodes.h"

namespace
{
	struct FCodeKey { int32 Code; FKey Key; };

	const TArray<FCodeKey>& Codes()
	{
		static const TArray<FCodeKey> Table = []
		{
			TArray<FCodeKey> T;
			auto Add = [&T](int32 Code, const FKey& Key) { T.Add({ Code, Key }); };
			Add(0x01, EKeys::Escape);
			const FKey Digits[] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine, EKeys::Zero };
			for (int32 i = 0; i < 10; ++i) Add(0x02 + i, Digits[i]);
			Add(0x0C, EKeys::Hyphen); Add(0x0D, EKeys::Equals); Add(0x0E, EKeys::BackSpace); Add(0x0F, EKeys::Tab);
			const FKey Row1[] = { EKeys::Q, EKeys::W, EKeys::E, EKeys::R, EKeys::T, EKeys::Y, EKeys::U, EKeys::I, EKeys::O, EKeys::P };
			for (int32 i = 0; i < 10; ++i) Add(0x10 + i, Row1[i]);
			Add(0x1A, EKeys::LeftBracket); Add(0x1B, EKeys::RightBracket); Add(0x1C, EKeys::Enter); Add(0x1D, EKeys::LeftControl);
			const FKey Row2[] = { EKeys::A, EKeys::S, EKeys::D, EKeys::F, EKeys::G, EKeys::H, EKeys::J, EKeys::K, EKeys::L };
			for (int32 i = 0; i < 9; ++i) Add(0x1E + i, Row2[i]);
			Add(0x27, EKeys::Semicolon); Add(0x28, EKeys::Apostrophe); Add(0x29, EKeys::Tilde); Add(0x2A, EKeys::LeftShift); Add(0x2B, EKeys::Backslash);
			const FKey Row3[] = { EKeys::Z, EKeys::X, EKeys::C, EKeys::V, EKeys::B, EKeys::N, EKeys::M };
			for (int32 i = 0; i < 7; ++i) Add(0x2C + i, Row3[i]);
			Add(0x33, EKeys::Comma); Add(0x34, EKeys::Period); Add(0x35, EKeys::Slash); Add(0x36, EKeys::RightShift); Add(0x37, EKeys::Multiply);
			Add(0x38, EKeys::LeftAlt); Add(0x39, EKeys::SpaceBar); Add(0x3A, EKeys::CapsLock);
			const FKey F[] = { EKeys::F1, EKeys::F2, EKeys::F3, EKeys::F4, EKeys::F5, EKeys::F6, EKeys::F7, EKeys::F8, EKeys::F9, EKeys::F10 };
			for (int32 i = 0; i < 10; ++i) Add(0x3B + i, F[i]);
			Add(0x45, EKeys::NumLock); Add(0x46, EKeys::ScrollLock);
			Add(0x47, EKeys::NumPadSeven); Add(0x48, EKeys::NumPadEight); Add(0x49, EKeys::NumPadNine); Add(0x4A, EKeys::Subtract);
			Add(0x4B, EKeys::NumPadFour); Add(0x4C, EKeys::NumPadFive); Add(0x4D, EKeys::NumPadSix); Add(0x4E, EKeys::Add);
			Add(0x4F, EKeys::NumPadOne); Add(0x50, EKeys::NumPadTwo); Add(0x51, EKeys::NumPadThree); Add(0x52, EKeys::NumPadZero); Add(0x53, EKeys::Decimal);
			Add(0x57, EKeys::F11); Add(0x58, EKeys::F12);
			Add(0x9D, EKeys::RightControl); Add(0xB5, EKeys::Divide); Add(0xB8, EKeys::RightAlt); Add(0xC5, EKeys::Pause);
			Add(0xC7, EKeys::Home); Add(0xC8, EKeys::Up); Add(0xC9, EKeys::PageUp); Add(0xCB, EKeys::Left); Add(0xCD, EKeys::Right);
			Add(0xCF, EKeys::End); Add(0xD0, EKeys::Down); Add(0xD1, EKeys::PageDown); Add(0xD2, EKeys::Insert); Add(0xD3, EKeys::Delete);
			// Mouse.
			Add(256, EKeys::LeftMouseButton); Add(257, EKeys::RightMouseButton); Add(258, EKeys::MiddleMouseButton);
			Add(259, EKeys::ThumbMouseButton); Add(260, EKeys::ThumbMouseButton2);
			Add(264, EKeys::MouseScrollUp); Add(265, EKeys::MouseScrollDown);
			// Gamepad (the XInput button order).
			Add(266, EKeys::Gamepad_DPad_Up); Add(267, EKeys::Gamepad_DPad_Down); Add(268, EKeys::Gamepad_DPad_Left); Add(269, EKeys::Gamepad_DPad_Right);
			Add(270, EKeys::Gamepad_Special_Right); Add(271, EKeys::Gamepad_Special_Left); Add(272, EKeys::Gamepad_LeftThumbstick); Add(273, EKeys::Gamepad_RightThumbstick);
			Add(274, EKeys::Gamepad_LeftShoulder); Add(275, EKeys::Gamepad_RightShoulder); Add(276, EKeys::Gamepad_FaceButton_Bottom);
			Add(277, EKeys::Gamepad_FaceButton_Right); Add(278, EKeys::Gamepad_FaceButton_Left); Add(279, EKeys::Gamepad_FaceButton_Top);
			Add(280, EKeys::Gamepad_LeftTrigger); Add(281, EKeys::Gamepad_RightTrigger);
			return T;
		}();
		return Table;
	}

	/** The game's controls (its ControlMap names) and their default keyboard / mouse keys. */
	const TArray<TPair<FString, int32>>& Controls()
	{
		static const TArray<TPair<FString, int32>> Table = {
			{ TEXT("Forward"), 0x11 }, { TEXT("Back"), 0x1F }, { TEXT("StrafeLeft"), 0x1E }, { TEXT("StrafeRight"), 0x20 },
			{ TEXT("Activate"), 0x12 }, { TEXT("ReadyWeapon"), 0x13 }, { TEXT("Reload"), 0x13 }, { TEXT("Jump"), 0x39 }, { TEXT("Sprint"), 0x2A },
			{ TEXT("Sneak"), 0x1D }, { TEXT("Pipboy"), 0x0F }, { TEXT("Favorites"), 0x21 }, { TEXT("Wait"), 0x14 }, { TEXT("VATS"), 0x10 },
			{ TEXT("Grenade"), 0x22 }, { TEXT("ZKey"), 0x2C }, { TEXT("Pause"), 0x01 }, { TEXT("Journal"), 0x01 }, { TEXT("QuickSave"), 0x3F },
			{ TEXT("QuickLoad"), 0x43 }, { TEXT("Run"), 0x3A }, { TEXT("ToggleAlwaysRun"), 0x3A },
			{ TEXT("PrimaryAttack"), 256 }, { TEXT("SecondaryAttack"), 257 }, { TEXT("Melee"), 0x38 }, { TEXT("NextFavorite"), 264 }, { TEXT("PreviousFavorite"), 265 },
			{ TEXT("Inventory"), 0x17 }, { TEXT("Console"), 0x29 }, { TEXT("Screenshot"), 0xB7 },
		};
		return Table;
	}
}

int32 CEWorld::ScanCodeOf(const FKey& Key)
{
	for (const FCodeKey& C : Codes()) if (C.Key == Key) return C.Code;
	return 0;
}

FKey CEWorld::KeyOfScanCode(int32 Code)
{
	for (const FCodeKey& C : Codes()) if (C.Code == Code) return C.Key;
	return EKeys::Invalid;
}

int32 CEWorld::DefaultControlKey(const FString& Control)
{
	for (const TPair<FString, int32>& C : Controls()) if (C.Key.Equals(Control, ESearchCase::IgnoreCase)) return C.Value;
	return 0;
}

FString CEWorld::ControlOfKey(int32 Code)
{
	for (const TPair<FString, int32>& C : Controls()) if (C.Value == Code) return C.Key;
	return FString();
}
