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
			// The keyboard by Windows virtual-key code, as the game's input events and F4SE give them (an MCM binding
			// of 113 is F2, 84 is T).
			Add(0x08, EKeys::BackSpace); Add(0x09, EKeys::Tab); Add(0x0D, EKeys::Enter); Add(0x13, EKeys::Pause); Add(0x14, EKeys::CapsLock);
			Add(0x1B, EKeys::Escape); Add(0x20, EKeys::SpaceBar); Add(0x21, EKeys::PageUp); Add(0x22, EKeys::PageDown); Add(0x23, EKeys::End);
			Add(0x24, EKeys::Home); Add(0x25, EKeys::Left); Add(0x26, EKeys::Up); Add(0x27, EKeys::Right); Add(0x28, EKeys::Down);
			Add(0x2D, EKeys::Insert); Add(0x2E, EKeys::Delete);
			const FKey Digits[] = { EKeys::Zero, EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine };
			for (int32 i = 0; i < 10; ++i) Add(0x30 + i, Digits[i]);
			const FKey Letters[] = { EKeys::A, EKeys::B, EKeys::C, EKeys::D, EKeys::E, EKeys::F, EKeys::G, EKeys::H, EKeys::I, EKeys::J, EKeys::K, EKeys::L, EKeys::M,
				EKeys::N, EKeys::O, EKeys::P, EKeys::Q, EKeys::R, EKeys::S, EKeys::T, EKeys::U, EKeys::V, EKeys::W, EKeys::X, EKeys::Y, EKeys::Z };
			for (int32 i = 0; i < 26; ++i) Add(0x41 + i, Letters[i]);
			const FKey Pad[] = { EKeys::NumPadZero, EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour, EKeys::NumPadFive,
				EKeys::NumPadSix, EKeys::NumPadSeven, EKeys::NumPadEight, EKeys::NumPadNine };
			for (int32 i = 0; i < 10; ++i) Add(0x60 + i, Pad[i]);
			Add(0x6A, EKeys::Multiply); Add(0x6B, EKeys::Add); Add(0x6D, EKeys::Subtract); Add(0x6E, EKeys::Decimal); Add(0x6F, EKeys::Divide);
			const FKey F[] = { EKeys::F1, EKeys::F2, EKeys::F3, EKeys::F4, EKeys::F5, EKeys::F6, EKeys::F7, EKeys::F8, EKeys::F9, EKeys::F10, EKeys::F11, EKeys::F12 };
			for (int32 i = 0; i < 12; ++i) Add(0x70 + i, F[i]);
			Add(0x90, EKeys::NumLock); Add(0x91, EKeys::ScrollLock);
			Add(0xA0, EKeys::LeftShift); Add(0xA1, EKeys::RightShift); Add(0xA2, EKeys::LeftControl); Add(0xA3, EKeys::RightControl);
			Add(0xA4, EKeys::LeftAlt); Add(0xA5, EKeys::RightAlt);
			Add(0xBA, EKeys::Semicolon); Add(0xBB, EKeys::Equals); Add(0xBC, EKeys::Comma); Add(0xBD, EKeys::Hyphen); Add(0xBE, EKeys::Period);
			Add(0xBF, EKeys::Slash); Add(0xC0, EKeys::Tilde); Add(0xDB, EKeys::LeftBracket); Add(0xDC, EKeys::Backslash); Add(0xDD, EKeys::RightBracket);
			Add(0xDE, EKeys::Apostrophe);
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
			{ TEXT("Forward"), 'W' }, { TEXT("Back"), 'S' }, { TEXT("StrafeLeft"), 'A' }, { TEXT("StrafeRight"), 'D' },
			{ TEXT("Activate"), 'E' }, { TEXT("ReadyWeapon"), 'R' }, { TEXT("Reload"), 'R' }, { TEXT("Jump"), 0x20 }, { TEXT("Sprint"), 0xA0 },
			{ TEXT("Sneak"), 0xA2 }, { TEXT("Pipboy"), 0x09 }, { TEXT("Favorites"), 'F' }, { TEXT("Wait"), 'T' }, { TEXT("TogglePOV"), 'V' }, { TEXT("VATS"), 'Q' },
			{ TEXT("Grenade"), 'G' }, { TEXT("ZKey"), 'Z' }, { TEXT("Pause"), 0x1B }, { TEXT("Journal"), 0x1B }, { TEXT("QuickSave"), 0x74 },
			{ TEXT("QuickLoad"), 0x78 }, { TEXT("Run"), 0x14 }, { TEXT("ToggleAlwaysRun"), 0x14 },
			{ TEXT("PrimaryAttack"), 256 }, { TEXT("SecondaryAttack"), 257 }, { TEXT("Melee"), 0xA4 }, { TEXT("NextFavorite"), 264 }, { TEXT("PreviousFavorite"), 265 },
			{ TEXT("Inventory"), 'I' }, { TEXT("Console"), 0xC0 }, { TEXT("Screenshot"), 0x2C },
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
