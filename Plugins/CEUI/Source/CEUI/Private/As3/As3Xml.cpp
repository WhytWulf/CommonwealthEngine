// SPDX-License-Identifier: MIT
#include "As3Internal.h"

/**
 * E4X (ECMA-357) as ActionScript 3 has it: XML, XMLList and QName, a tree of nodes the script objects wrap. Property
 * access on XML reads children (x.item, x.*), attributes (x.@id, x.@*) and descendants (x..item); filters
 * (x.item.(@id == "a")) build lists by index. Namespaces are kept by name only (prefixes dropped).
 */
namespace CEUI::As3
{
	namespace
	{
		using FArgs = TArrayView<const FValue>;
		const FValue& XArg(FArgs Args, int32 i) { static const FValue None; return Args.IsValidIndex(i) ? Args[i] : None; }

		struct FXmlSettings
		{
			bool bIgnoreWhitespace = true, bIgnoreComments = true, bIgnoreInstructions = true, bPrettyPrinting = true;
			int32 PrettyIndent = 2;
			FClass* XmlClass = nullptr;
			FClass* ListClass = nullptr;
			FClass* QNameClass = nullptr;
			int32 QUri = 0, QLocal = 0;
		};
		constexpr int32 SettingsKey = 4;

		FXmlSettings& Settings(FVm& Vm)
		{
			TSharedPtr<void>& P = Vm.Extensions.FindOrAdd(SettingsKey);
			if (!P) P = MakeShared<FXmlSettings>();
			return *static_cast<FXmlSettings*>(P.Get());
		}

		using EXml = FXmlNode::EKind;

		// ---------------------------------------------------------------------------------------- parsing

		struct FParser
		{
			const FString& S;
			const FXmlSettings& Set;
			int32 P = 0;
			FString Error;

			FParser(const FString& InS, const FXmlSettings& InSet) : S(InS), Set(InSet) {}

			bool Starts(const TCHAR* T) const { return FCString::Strncmp(*S + P, T, FCString::Strlen(T)) == 0; }
			static bool IsSpace(TCHAR C) { return C == ' ' || C == '\t' || C == '\r' || C == '\n'; }
			void SkipSpace() { while (P < S.Len() && IsSpace(S[P])) ++P; }
			bool SkipPast(const TCHAR* T)
			{
				const int32 At = S.Find(T, ESearchCase::CaseSensitive, ESearchDir::FromStart, P);
				if (At == INDEX_NONE || At < P) { Error = FString::Printf(TEXT("missing %s"), T); return false; }
				P = At + FCString::Strlen(T);
				return true;
			}
			FString Name()
			{
				const int32 Start = P;
				while (P < S.Len() && !IsSpace(S[P]) && S[P] != '/' && S[P] != '>' && S[P] != '=' && S[P] != '<') ++P;
				return S.Mid(Start, P - Start);
			}
			static FString Local(const FString& Qualified)
			{
				int32 Colon;
				return Qualified.FindLastChar(':', Colon) ? Qualified.Mid(Colon + 1) : Qualified;
			}
			static FString Decode(const FString& T)
			{
				if (!T.Contains(TEXT("&"))) return T;
				FString Out;
				Out.Reserve(T.Len());
				for (int32 i = 0; i < T.Len(); ++i)
				{
					if (T[i] != '&') { Out.AppendChar(T[i]); continue; }
					int32 End = i + 1;
					while (End < T.Len() && End - i < 12 && T[End] != ';') ++End;
					if (End >= T.Len() || T[End] != ';') { Out.AppendChar('&'); continue; }
					const FString E = T.Mid(i + 1, End - i - 1);
					if (E == TEXT("lt")) Out.AppendChar('<');
					else if (E == TEXT("gt")) Out.AppendChar('>');
					else if (E == TEXT("amp")) Out.AppendChar('&');
					else if (E == TEXT("quot")) Out.AppendChar('"');
					else if (E == TEXT("apos")) Out.AppendChar('\'');
					else if (E.StartsWith(TEXT("#x")) || E.StartsWith(TEXT("#X"))) Out.AppendChar(TCHAR(FParse::HexNumber(*E.Mid(2))));
					else if (E.StartsWith(TEXT("#"))) Out.AppendChar(TCHAR(FCString::Atoi(*E.Mid(1))));
					else { Out.AppendChar('&'); continue; }
					i = End;
				}
				return Out;
			}

			FXmlRef NewNode(EXml Kind, const FXmlRef& Parent)
			{
				FXmlRef N = MakeShared<FXmlNode>();
				N->Kind = Kind;
				N->Parent = Parent;
				return N;
			}

			void AddText(TArray<FXmlRef>& Out, const FXmlRef& Parent, FString Text, bool bCData)
			{
				if (!bCData && Set.bIgnoreWhitespace)
				{
					Text.TrimStartAndEndInline();
					if (Text.IsEmpty()) return;
				}
				if (Text.IsEmpty() && !bCData) return;
				FXmlRef N = NewNode(EXml::Text, Parent);
				N->Value = MoveTemp(Text);
				Out.Add(N);
			}

			/** Content up to the close tag of CloseName (none: the end). */
			bool Content(const FXmlRef& Parent, TArray<FXmlRef>& Out, const FString* CloseName)
			{
				while (P < S.Len())
				{
					if (S[P] != '<')
					{
						const int32 Start = P;
						while (P < S.Len() && S[P] != '<') ++P;
						AddText(Out, Parent, Decode(S.Mid(Start, P - Start)), false);
						continue;
					}
					if (Starts(TEXT("<!--")))
					{
						const int32 Start = P + 4;
						if (!SkipPast(TEXT("-->"))) return false;
						if (!Set.bIgnoreComments)
						{
							FXmlRef N = NewNode(EXml::Comment, Parent);
							N->Value = S.Mid(Start, P - 3 - Start);
							Out.Add(N);
						}
						continue;
					}
					if (Starts(TEXT("<![CDATA[")))
					{
						const int32 Start = P + 9;
						if (!SkipPast(TEXT("]]>"))) return false;
						AddText(Out, Parent, S.Mid(Start, P - 3 - Start), true);
						continue;
					}
					if (Starts(TEXT("<?")))
					{
						const int32 Start = P + 2;
						if (!SkipPast(TEXT("?>"))) return false;
						if (!Set.bIgnoreInstructions)
						{
							FXmlRef N = NewNode(EXml::Instruction, Parent);
							const FString Body = S.Mid(Start, P - 2 - Start);
							if (!Body.Split(TEXT(" "), &N->Name, &N->Value)) N->Name = Body;
							if (!N->Name.StartsWith(TEXT("xml"), ESearchCase::IgnoreCase)) Out.Add(N);
						}
						continue;
					}
					if (Starts(TEXT("<!")))
					{
						// A DOCTYPE (maybe with an internal subset).
						int32 Depth = 0;
						for (; P < S.Len(); ++P)
						{
							if (S[P] == '[') ++Depth;
							else if (S[P] == ']') --Depth;
							else if (S[P] == '>' && Depth <= 0) { ++P; break; }
						}
						continue;
					}
					if (Starts(TEXT("</")))
					{
						P += 2;
						const FString Closing = Name();
						SkipSpace();
						if (P >= S.Len() || S[P] != '>') { Error = TEXT("bad close tag"); return false; }
						++P;
						if (!CloseName || Closing != *CloseName) { Error = FString::Printf(TEXT("unexpected </%s>"), *Closing); return false; }
						return true;
					}
					// An element.
					++P;
					const FString Qualified = Name();
					if (Qualified.IsEmpty()) { Error = TEXT("element is malformed"); return false; }
					FXmlRef E = NewNode(EXml::Element, Parent);
					E->Name = Local(Qualified);
					for (;;)
					{
						SkipSpace();
						if (P >= S.Len()) { Error = TEXT("element is malformed"); return false; }
						if (S[P] == '/')
						{
							if (P + 1 >= S.Len() || S[P + 1] != '>') { Error = TEXT("element is malformed"); return false; }
							P += 2;
							Out.Add(E);
							break;
						}
						if (S[P] == '>')
						{
							++P;
							if (!Content(E, E->Children, &Qualified)) return false;
							Out.Add(E);
							break;
						}
						const FString AttrName = Name();
						SkipSpace();
						if (AttrName.IsEmpty() || P >= S.Len() || S[P] != '=') { Error = TEXT("attribute is malformed"); return false; }
						++P;
						SkipSpace();
						if (P >= S.Len() || (S[P] != '"' && S[P] != '\'')) { Error = TEXT("attribute is malformed"); return false; }
						const TCHAR Quote = S[P++];
						const int32 Start = P;
						while (P < S.Len() && S[P] != Quote) ++P;
						if (P >= S.Len()) { Error = TEXT("attribute is malformed"); return false; }
						const FString Value = Decode(S.Mid(Start, P - Start));
						++P;
						if (AttrName == TEXT("xmlns") || AttrName.StartsWith(TEXT("xmlns:"))) continue;
						FXmlRef A = NewNode(EXml::Attribute, E);
						A->Name = Local(AttrName);
						A->Value = Value;
						E->Attributes.Add(A);
					}
				}
				if (CloseName) { Error = FString::Printf(TEXT("<%s> isn't closed"), **CloseName); return false; }
				return true;
			}
		};

		bool Parse(FVm& Vm, const FString& Text, TArray<FXmlRef>& Out)
		{
			FParser Parser(Text, Settings(Vm));
			if (!Parser.Content(nullptr, Out, nullptr))
			{
				Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1090: XML parser failure: %s."), *Parser.Error), 1090);
				return false;
			}
			return true;
		}

		// ---------------------------------------------------------------------------------------- writing

		FString EscapeText(const FString& T)
		{
			return T.Replace(TEXT("&"), TEXT("&amp;")).Replace(TEXT("<"), TEXT("&lt;")).Replace(TEXT(">"), TEXT("&gt;"));
		}
		FString EscapeAttr(const FString& T)
		{
			return T.Replace(TEXT("&"), TEXT("&amp;")).Replace(TEXT("<"), TEXT("&lt;")).Replace(TEXT("\""), TEXT("&quot;"))
				.Replace(TEXT("\r"), TEXT("&#xD;")).Replace(TEXT("\n"), TEXT("&#xA;")).Replace(TEXT("\t"), TEXT("&#x9;"));
		}

		bool HasSimpleContent(const FXmlNode& N)
		{
			if (N.Kind == EXml::Comment || N.Kind == EXml::Instruction) return false;
			if (N.Kind != EXml::Element) return true;
			for (const FXmlRef& C : N.Children) if (C->Kind == EXml::Element) return false;
			return true;
		}

		void WriteNode(const FXmlNode& N, const FXmlSettings& Set, int32 Indent, FString& Out)
		{
			const bool bPretty = Set.bPrettyPrinting;
			const FString Pad = bPretty ? FString::ChrN(Indent, ' ') : FString();
			switch (N.Kind)
			{
			case EXml::Text: Out += Pad + EscapeText(bPretty ? N.Value.TrimStartAndEnd() : N.Value); return;
			case EXml::Attribute: Out += EscapeAttr(N.Value); return;
			case EXml::Comment: Out += Pad + TEXT("<!--") + N.Value + TEXT("-->"); return;
			case EXml::Instruction: Out += Pad + TEXT("<?") + N.Name + (N.Value.IsEmpty() ? TEXT("") : TEXT(" ")) + N.Value + TEXT("?>"); return;
			default: break;
			}
			Out += Pad + TEXT("<") + N.Name;
			for (const FXmlRef& A : N.Attributes) Out += FString::Printf(TEXT(" %s=\"%s\""), *A->Name, *EscapeAttr(A->Value));
			if (N.Children.Num() == 0) { Out += TEXT("/>"); return; }
			Out += TEXT(">");
			const bool bInline = !bPretty || (N.Children.Num() == 1 && N.Children[0]->Kind == EXml::Text);
			for (const FXmlRef& C : N.Children)
			{
				if (bInline) { FXmlSettings Flat = Set; Flat.bPrettyPrinting = bPretty && C->Kind != EXml::Text; WriteNode(*C, Flat, 0, Out); continue; }
				Out += TEXT("\n");
				WriteNode(*C, Set, Indent + Set.PrettyIndent, Out);
			}
			if (!bInline) Out += TEXT("\n") + Pad;
			Out += TEXT("</") + N.Name + TEXT(">");
		}

		FString NodeXmlString(const FXmlNode& N, const FXmlSettings& Set)
		{
			FString Out;
			WriteNode(N, Set, 0, Out);
			return Out;
		}

		FString NodeString(const FXmlNode& N, const FXmlSettings& Set)
		{
			if (N.Kind == EXml::Text || N.Kind == EXml::Attribute) return N.Value;
			if (!HasSimpleContent(N)) return NodeXmlString(N, Set);
			FString Out;
			for (const FXmlRef& C : N.Children) if (C->Kind == EXml::Text) Out += C->Value;
			return Out;
		}

		FString ListString(const TArray<FXmlRef>& Items, const FXmlSettings& Set)
		{
			bool bSimple = true;
			for (const FXmlRef& I : Items) if (!HasSimpleContent(*I)) { bSimple = false; break; }
			FString Out;
			for (int32 i = 0; i < Items.Num(); ++i)
			{
				if (bSimple) { if (Items[i]->Kind != EXml::Comment && Items[i]->Kind != EXml::Instruction) Out += NodeString(*Items[i], Set); continue; }
				if (i) Out += TEXT("\n");
				Out += NodeXmlString(*Items[i], Set);
			}
			return Out;
		}

		// ---------------------------------------------------------------------------------------- objects

		FValue Wrap(FVm& Vm, const FXmlRef& N)
		{
			if (!N) return FValue::Undefined();
			FXml* X = Vm.New<FXml>(Settings(Vm).XmlClass);
			X->Node = N;
			return FValue::Object(X);
		}

		FXmlList* NewList(FVm& Vm, TArray<FXmlRef> Items = {})
		{
			FXmlList* L = Vm.New<FXmlList>(Settings(Vm).ListClass);
			L->Items = MoveTemp(Items);
			return L;
		}

		/** The nodes a value stands for (an XML: itself; a list: its items). */
		bool NodesOf(const FValue& V, TArray<FXmlRef>& Out)
		{
			FObject* O = V.AsObject();
			if (!O) return false;
			if (O->Kind == EKind::Xml) { if (static_cast<FXml*>(O)->Node) Out.Add(static_cast<FXml*>(O)->Node); return true; }
			if (O->Kind == EKind::XmlList) { Out.Append(static_cast<FXmlList*>(O)->Items); return true; }
			return false;
		}

		/** The one node a method works on (an XML, or a list of one). */
		FXmlRef Single(FVm& Vm, const FValue& This, const TCHAR* Method)
		{
			TArray<FXmlRef> Nodes;
			NodesOf(This, Nodes);
			if (Nodes.Num() == 1) return Nodes[0];
			FObject* O = This.AsObject();
			if (O && O->Kind == EKind::XmlList && Nodes.Num() > 1)
			{
				Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1086: The %s method only works on lists containing one item."), Method), 1086);
			}
			return nullptr;
		}

		FXmlRef Clone(const FXmlNode& N, const FXmlRef& Parent)
		{
			FXmlRef C = MakeShared<FXmlNode>();
			C->Kind = N.Kind;
			C->Name = N.Name;
			C->Uri = N.Uri;
			C->Value = N.Value;
			C->Parent = Parent;
			for (const FXmlRef& A : N.Attributes) C->Attributes.Add(Clone(*A, C));
			for (const FXmlRef& K : N.Children) C->Children.Add(Clone(*K, C));
			return C;
		}

		/** What a property name asks for: a local name, or any ("*"). */
		struct FXmlName
		{
			FString Text;
			bool bAny = false;
			bool bAttribute = false;
			bool Matches(const FXmlNode& N) const { return bAny || N.Name == Text; }
		};

		FXmlName NameOf(FVm& Vm, const FRuntimeName& Name)
		{
			FXmlName X;
			X.bAttribute = Name.bAttribute;
			if (Name.Name != INDEX_NONE) X.Text = Vm.AtomText(Name.Name);
			else if (Name.bHasKey)
			{
				// x[qname] / x.@[qname]: its local name.
				FObject* K = Name.Key.AsObject();
				const FXmlSettings& Set = Settings(Vm);
				if (K && K->Class == Set.QNameClass && K->Slots.IsValidIndex(Set.QLocal)) X.Text = Vm.ToString(K->Slots[Set.QLocal]);
				else X.Text = Vm.ToString(Name.Key);
			}
			else X.bAny = true;
			if (X.Text.StartsWith(TEXT("@"))) { X.bAttribute = true; X.Text.RightChopInline(1); }
			if (X.Text == TEXT("*")) X.bAny = true;
			return X;
		}

		void Select(const TArray<FXmlRef>& From, const FXmlName& Name, TArray<FXmlRef>& Out)
		{
			for (const FXmlRef& N : From)
			{
				if (N->Kind != EXml::Element) continue;
				if (Name.bAttribute) { for (const FXmlRef& A : N->Attributes) if (Name.Matches(*A)) Out.Add(A); continue; }
				for (const FXmlRef& C : N->Children)
				{
					if (Name.bAny || (C->Kind == EXml::Element && C->Name == Name.Text)) Out.Add(C);
				}
			}
		}

		void Descend(const FXmlRef& N, const FXmlName& Name, TArray<FXmlRef>& Out)
		{
			if (N->Kind != EXml::Element) return;
			if (Name.bAttribute) for (const FXmlRef& A : N->Attributes) if (Name.Matches(*A)) Out.Add(A);
			for (const FXmlRef& C : N->Children)
			{
				if (!Name.bAttribute && (Name.bAny || (C->Kind == EXml::Element && C->Name == Name.Text))) Out.Add(C);
				Descend(C, Name, Out);
			}
		}

		/** A value as nodes to put in a tree (XML copied; anything else as text). */
		void ContentFrom(FVm& Vm, const FValue& V, const FXmlRef& Parent, TArray<FXmlRef>& Out)
		{
			TArray<FXmlRef> Nodes;
			if (NodesOf(V, Nodes))
			{
				for (const FXmlRef& N : Nodes)
				{
					if (N->Kind == EXml::Attribute) { FXmlRef T = MakeShared<FXmlNode>(); T->Kind = EXml::Text; T->Value = N->Value; T->Parent = Parent; Out.Add(T); }
					else Out.Add(Clone(*N, Parent));
				}
				return;
			}
			FXmlRef T = MakeShared<FXmlNode>();
			T->Kind = EXml::Text;
			T->Value = Vm.ToString(V);
			T->Parent = Parent;
			Out.Add(T);
		}

		void SetChildren(FVm& Vm, const FXmlRef& E, const FValue& V)
		{
			TArray<FXmlRef> New;
			ContentFrom(Vm, V, E, New);
			E->Children = MoveTemp(New);
		}

		/** x.name = v on one element: replaces its first such child (removing the rest), else adds one. */
		void SetOn(FVm& Vm, const FXmlRef& E, const FXmlName& Name, const FValue& Value)
		{
			if (E->Kind != EXml::Element) return;
			if (Name.bAttribute)
			{
				if (Name.bAny) return;
				const FString Text = [&] { TArray<FXmlRef> N; return NodesOf(Value, N) ? ListString(N, Settings(Vm)) : Vm.ToString(Value); }();
				for (const FXmlRef& A : E->Attributes) if (A->Name == Name.Text) { A->Value = Text; return; }
				FXmlRef A = MakeShared<FXmlNode>();
				A->Kind = EXml::Attribute;
				A->Name = Name.Text;
				A->Value = Text;
				A->Parent = E;
				E->Attributes.Add(A);
				return;
			}
			if (Name.bAny) { SetChildren(Vm, E, Value); return; }
			int32 First = INDEX_NONE;
			for (int32 i = E->Children.Num() - 1; i >= 0; --i)
			{
				if (E->Children[i]->Kind != EXml::Element || E->Children[i]->Name != Name.Text) continue;
				if (First != INDEX_NONE) E->Children.RemoveAt(First);
				First = i;
			}
			TArray<FXmlRef> Nodes;
			const bool bXml = NodesOf(Value, Nodes) && Nodes.Num() && Nodes[0]->Kind == EXml::Element;
			FXmlRef Target;
			if (bXml)
			{
				TArray<FXmlRef> New;
				ContentFrom(Vm, Value, E, New);
				if (First != INDEX_NONE) { E->Children.RemoveAt(First); E->Children.Insert(New, First); }
				else E->Children.Append(New);
				return;
			}
			if (First != INDEX_NONE) Target = E->Children[First];
			else
			{
				Target = MakeShared<FXmlNode>();
				Target->Kind = EXml::Element;
				Target->Name = Name.Text;
				Target->Parent = E;
				E->Children.Add(Target);
			}
			SetChildren(Vm, Target, Value);
		}

		FValue MakeQName(FVm& Vm, const FString& Uri, const FString& Local)
		{
			const FXmlSettings& Set = Settings(Vm);
			FObject* Q = Vm.Construct(Set.QNameClass, {});
			if (Q && Q->Slots.IsValidIndex(Set.QLocal))
			{
				Q->Slots[Set.QUri] = FValue::String(Uri);
				Q->Slots[Set.QLocal] = FValue::String(Local);
			}
			return FValue::Object(Q);
		}

		/** Makes an XML from a constructor's argument. */
		FXmlRef ToNode(FVm& Vm, const FValue& V)
		{
			TArray<FXmlRef> Nodes;
			if (NodesOf(V, Nodes))
			{
				if (Nodes.Num() == 1) return Clone(*Nodes[0], nullptr);
				if (Nodes.Num() == 0) { FXmlRef T = MakeShared<FXmlNode>(); T->Kind = EXml::Text; return T; }
				Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1088: The markup in the document following the root element must be well-formed."), 1088);
				return nullptr;
			}
			const FString Text = V.IsNullish() ? FString() : Vm.ToString(V);
			TArray<FXmlRef> Top;
			if (!Parse(Vm, Text, Top)) return nullptr;
			TArray<FXmlRef> Elements = Top.FilterByPredicate([](const FXmlRef& N) { return N->Kind == EXml::Element; });
			if (Elements.Num() > 1)
			{
				Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1088: The markup in the document following the root element must be well-formed."), 1088);
				return nullptr;
			}
			if (Elements.Num() == 1) return Elements[0];
			FXmlRef T = MakeShared<FXmlNode>();
			T->Kind = EXml::Text;
			T->Value = Top.Num() ? Top[0]->Value : FString();
			return T;
		}
	}

	// -------------------------------------------------------------------------------------------- VM hooks

	namespace Xml
	{
		bool HasChild(FVm& Vm, FObject* Obj, const FRuntimeName& Name)
		{
			const FXmlName N = NameOf(Vm, Name);
			if (N.bAny) return false;
			TArray<FXmlRef> From, Found;
			NodesOf(FValue::Object(Obj), From);
			Select(From, N, Found);
			return Found.Num() > 0;
		}

		FValue Get(FVm& Vm, FObject* Obj, const FRuntimeName& Name)
		{
			uint32 Index;
			if (!Name.bAttribute && Name.IsIndex(Index))
			{
				if (Obj->Kind == EKind::Xml) return Index == 0 ? FValue::Object(Obj) : FValue::Undefined();
				const FXmlList* L = static_cast<FXmlList*>(Obj);
				return L->Items.IsValidIndex(int32(Index)) ? Wrap(Vm, L->Items[int32(Index)]) : FValue::Undefined();
			}
			const FXmlName N = NameOf(Vm, Name);
			TArray<FXmlRef> From, Found;
			NodesOf(FValue::Object(Obj), From);
			Select(From, N, Found);
			FXmlList* L = NewList(Vm, MoveTemp(Found));
			if (From.Num() == 1)
			{
				L->TargetParent = From[0];
				L->TargetName = N.Text;
				L->bTargetAttribute = N.bAttribute;
			}
			return FValue::Object(L);
		}

		void Set(FVm& Vm, FObject* Obj, const FRuntimeName& Name, const FValue& Value)
		{
			uint32 Index;
			if (!Name.bAttribute && Name.IsIndex(Index))
			{
				if (Obj->Kind != EKind::XmlList)
				{
					Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1087: Assignment to indexed XML is not allowed."), 1087);
					return;
				}
				// list[i] = x: a filter collecting, or an item replaced.
				FXmlList* L = static_cast<FXmlList*>(Obj);
				TArray<FXmlRef> Nodes;
				if (NodesOf(Value, Nodes))
				{
					if (int32(Index) >= L->Items.Num()) L->Items.Append(Nodes);
					else if (Nodes.Num()) L->Items[int32(Index)] = Nodes[0];
					return;
				}
				if (L->Items.IsValidIndex(int32(Index)))
				{
					const FXmlRef& Item = L->Items[int32(Index)];
					if (Item->Kind == EXml::Element) SetChildren(Vm, Item, Value);
					else Item->Value = Vm.ToString(Value);
				}
				else if (FXmlRef Parent = L->TargetParent.Pin(); Parent && !L->TargetName.IsEmpty())
				{
					FXmlName N;
					N.Text = L->TargetName;
					N.bAttribute = L->bTargetAttribute;
					SetOn(Vm, Parent, N, Value);
				}
				return;
			}
			const FXmlName N = NameOf(Vm, Name);
			TArray<FXmlRef> Nodes;
			NodesOf(FValue::Object(Obj), Nodes);
			if (Obj->Kind == EKind::XmlList)
			{
				FXmlList* L = static_cast<FXmlList*>(Obj);
				if (Nodes.Num() == 0)
				{
					// x.missing.child = v: the missing element made first.
					FXmlRef Parent = L->TargetParent.Pin();
					if (!Parent || L->TargetName.IsEmpty() || L->bTargetAttribute) return;
					FXmlRef E = MakeShared<FXmlNode>();
					E->Kind = EXml::Element;
					E->Name = L->TargetName;
					E->Parent = Parent;
					Parent->Children.Add(E);
					L->Items.Add(E);
					Nodes.Add(E);
				}
				if (Nodes.Num() > 1)
				{
					Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1089: Assignment to lists with more than one item is not supported."), 1089);
					return;
				}
			}
			if (Nodes.Num()) SetOn(Vm, Nodes[0], N, Value);
		}

		bool Has(FVm& Vm, FObject* Obj, const FRuntimeName& Name)
		{
			uint32 Index;
			if (!Name.bAttribute && Name.IsIndex(Index)) return Obj->Kind == EKind::Xml ? Index == 0 : int32(Index) < static_cast<FXmlList*>(Obj)->Items.Num();
			TArray<FXmlRef> From, Found;
			NodesOf(FValue::Object(Obj), From);
			Select(From, NameOf(Vm, Name), Found);
			return Found.Num() > 0;
		}

		bool Delete(FVm& Vm, FObject* Obj, const FRuntimeName& Name)
		{
			uint32 Index;
			if (!Name.bAttribute && Name.IsIndex(Index))
			{
				if (Obj->Kind != EKind::XmlList) return false;
				FXmlList* L = static_cast<FXmlList*>(Obj);
				if (!L->Items.IsValidIndex(int32(Index))) return true;
				const FXmlRef Item = L->Items[int32(Index)];
				if (const FXmlRef Parent = Item->Parent.Pin())
				{
					Parent->Children.Remove(Item);
					Parent->Attributes.Remove(Item);
				}
				L->Items.RemoveAt(int32(Index));
				return true;
			}
			const FXmlName N = NameOf(Vm, Name);
			TArray<FXmlRef> From;
			NodesOf(FValue::Object(Obj), From);
			for (const FXmlRef& E : From)
			{
				if (N.bAttribute) E->Attributes.RemoveAll([&](const FXmlRef& A) { return N.Matches(*A); });
				else E->Children.RemoveAll([&](const FXmlRef& C) { return N.bAny || (C->Kind == EXml::Element && C->Name == N.Text); });
			}
			return true;
		}

		FValue Descendants(FVm& Vm, FObject* Obj, const FRuntimeName& Name)
		{
			const FXmlName N = NameOf(Vm, Name);
			TArray<FXmlRef> From, Found;
			NodesOf(FValue::Object(Obj), From);
			for (const FXmlRef& E : From) Descend(E, N, Found);
			return FValue::Object(NewList(Vm, MoveTemp(Found)));
		}

		FString ToString(FVm& Vm, FObject* Obj)
		{
			const FXmlSettings& Set = Settings(Vm);
			if (Obj->Kind == EKind::Xml) return static_cast<FXml*>(Obj)->Node ? NodeString(*static_cast<FXml*>(Obj)->Node, Set) : FString();
			return ListString(static_cast<FXmlList*>(Obj)->Items, Set);
		}

		FString ToXmlString(FVm& Vm, FObject* Obj)
		{
			const FXmlSettings& Set = Settings(Vm);
			TArray<FXmlRef> Nodes;
			NodesOf(FValue::Object(Obj), Nodes);
			FString Out;
			for (int32 i = 0; i < Nodes.Num(); ++i)
			{
				if (i) Out += TEXT("\n");
				Out += NodeXmlString(*Nodes[i], Set);
			}
			return Out;
		}

		FString Escape(const FString& Text, bool bAttribute) { return bAttribute ? EscapeAttr(Text) : EscapeText(Text); }

		bool SameNode(FObject* A, FObject* B)
		{
			TArray<FXmlRef> NA, NB;
			NodesOf(FValue::Object(A), NA);
			NodesOf(FValue::Object(B), NB);
			if (NA.Num() != NB.Num()) return false;
			for (int32 i = 0; i < NA.Num(); ++i) if (NA[i] != NB[i]) return false;
			return true;
		}

		bool Equals(FVm& Vm, FObject* A, FObject* B)
		{
			if (SameNode(A, B)) return true;
			TArray<FXmlRef> NA, NB;
			NodesOf(FValue::Object(A), NA);
			NodesOf(FValue::Object(B), NB);
			if (NA.Num() != NB.Num()) return false;
			const FXmlSettings& Set = Settings(Vm);
			for (int32 i = 0; i < NA.Num(); ++i)
			{
				const bool bSimple = HasSimpleContent(*NA[i]) && HasSimpleContent(*NB[i]);
				if (bSimple ? NodeString(*NA[i], Set) != NodeString(*NB[i], Set) : NodeXmlString(*NA[i], Set) != NodeXmlString(*NB[i], Set)) return false;
			}
			return true;
		}

		int32 Count(FObject* Obj) { return Obj->Kind == EKind::Xml ? 1 : static_cast<FXmlList*>(Obj)->Items.Num(); }

		FValue ItemAt(FVm& Vm, FObject* Obj, int32 i)
		{
			if (Obj->Kind == EKind::Xml) return i == 0 ? FValue::Object(Obj) : FValue();
			const FXmlList* L = static_cast<FXmlList*>(Obj);
			return L->Items.IsValidIndex(i) ? Wrap(Vm, L->Items[i]) : FValue();
		}

		// ---------------------------------------------------------------------------------------- classes

		void Define(FVm& Vm)
		{
			FXmlSettings& Set = Settings(Vm);

			// QName(uri, localName) / QName(localName).
			FClass* QName = Vm.DefineClass(TEXT(""), TEXT("QName"), Vm.ObjectClass);
			Set.QNameClass = QName;
			Set.QUri = Vm.DefineField(QName, TEXT("uri"), FValue::String(FString()));
			Set.QLocal = Vm.DefineField(QName, TEXT("localName"), FValue::String(FString()));
			Vm.SetConstructor(QName, [&Set](FVm& V, const FValue& This, FArgs A)
			{
				FObject* O = This.AsObject();
				if (!O) return FValue();
				FObject* First = XArg(A, 0).AsObject();
				if (A.Num() <= 1 && First && First->Class == Set.QNameClass) { O->Slots[Set.QUri] = First->Slots[Set.QUri]; O->Slots[Set.QLocal] = First->Slots[Set.QLocal]; }
				else if (A.Num() <= 1) O->Slots[Set.QLocal] = FValue::String(A.Num() ? V.ToString(A[0]) : FString());
				else
				{
					O->Slots[Set.QUri] = A[0].IsNullish() ? FValue::String(FString()) : FValue::String(V.ToString(A[0]));
					O->Slots[Set.QLocal] = FValue::String(V.ToString(A[1]));
				}
				return FValue();
			});
			Vm.DefineMethod(QName, TEXT("toString"), [&Set](FVm& V, const FValue& This, FArgs)
			{
				FObject* O = This.AsObject();
				if (!O || !O->Slots.IsValidIndex(Set.QLocal)) return FValue::String(FString());
				const FString Uri = V.ToString(O->Slots[Set.QUri]);
				const FString Local = V.ToString(O->Slots[Set.QLocal]);
				return FValue::String(Uri.IsEmpty() ? Local : Uri + TEXT("::") + Local);
			});
			Vm.DefineMethod(QName, TEXT("valueOf"), [](FVm&, const FValue& This, FArgs) { return This; });

			FClass* Xml = Vm.DefineClass(TEXT(""), TEXT("XML"), Vm.ObjectClass, [](FVm& V, FClass* C) -> FObject* { return V.New<FXml>(C); });
			FClass* List = Vm.DefineClass(TEXT(""), TEXT("XMLList"), Vm.ObjectClass, [](FVm& V, FClass* C) -> FObject* { return V.New<FXmlList>(C); });
			Set.XmlClass = Xml;
			Set.ListClass = List;

			Vm.SetConstructor(Xml, [](FVm& V, const FValue& This, FArgs A)
			{
				if (FObject* O = This.AsObject(); O && O->Kind == EKind::Xml) static_cast<FXml*>(O)->Node = ToNode(V, XArg(A, 0));
				return FValue();
			});
			Xml->Call = Vm.NewNative(TEXT("XML"), [](FVm& V, const FValue&, FArgs A)
			{
				const FValue& X = XArg(A, 0);
				if (FObject* O = X.AsObject(); O && O->Kind == EKind::Xml) return X;
				const FXmlRef N = ToNode(V, X);
				return N ? Wrap(V, N) : FValue();
			});
			auto ListFrom = [](FVm& V, const FValue& X, TArray<FXmlRef>& Out)
			{
				if (X.IsNullish()) return;
				if (NodesOf(X, Out)) return;
				TArray<FXmlRef> Top;
				if (Parse(V, V.ToString(X), Top)) Out = MoveTemp(Top);
			};
			Vm.SetConstructor(List, [ListFrom](FVm& V, const FValue& This, FArgs A)
			{
				if (FObject* O = This.AsObject(); O && O->Kind == EKind::XmlList) ListFrom(V, XArg(A, 0), static_cast<FXmlList*>(O)->Items);
				return FValue();
			});
			List->Call = Vm.NewNative(TEXT("XMLList"), [ListFrom](FVm& V, const FValue&, FArgs A)
			{
				const FValue& X = XArg(A, 0);
				if (FObject* O = X.AsObject(); O && O->Kind == EKind::XmlList) return X;
				TArray<FXmlRef> Items;
				ListFrom(V, X, Items);
				return FValue::Object(NewList(V, MoveTemp(Items)));
			});

			// Settings.
			auto Flag = [&Vm, Xml](const TCHAR* Name, bool FXmlSettings::* Field)
			{
				Vm.DefineStaticProperty(Xml, Name, [Field](FVm& V, const FValue&, FArgs) { return FValue::Bool(Settings(V).*Field); },
					[Field](FVm& V, const FValue&, FArgs A) { Settings(V).*Field = FVm::ToBoolean(XArg(A, 0)); return FValue(); });
			};
			Flag(TEXT("ignoreWhitespace"), &FXmlSettings::bIgnoreWhitespace);
			Flag(TEXT("ignoreComments"), &FXmlSettings::bIgnoreComments);
			Flag(TEXT("ignoreProcessingInstructions"), &FXmlSettings::bIgnoreInstructions);
			Flag(TEXT("prettyPrinting"), &FXmlSettings::bPrettyPrinting);
			Vm.DefineStaticProperty(Xml, TEXT("prettyIndent"), [](FVm& V, const FValue&, FArgs) { return FValue::Int(Settings(V).PrettyIndent); },
				[](FVm& V, const FValue&, FArgs A) { Settings(V).PrettyIndent = FMath::Clamp(V.ToInt(XArg(A, 0)), 0, 16); return FValue(); });
			Vm.DefineStaticMethod(Xml, TEXT("setSettings"), [](FVm& V, const FValue&, FArgs A)
			{
				FXmlSettings& S = Settings(V);
				const FValue& O = XArg(A, 0);
				if (!O.IsObject()) { S.bIgnoreWhitespace = S.bIgnoreComments = S.bIgnoreInstructions = S.bPrettyPrinting = true; S.PrettyIndent = 2; return FValue(); }
				auto B = [&](const TCHAR* N, bool& Out) { const FValue X = V.Get(O, N); if (X.IsBool()) Out = X.B; };
				B(TEXT("ignoreWhitespace"), S.bIgnoreWhitespace);
				B(TEXT("ignoreComments"), S.bIgnoreComments);
				B(TEXT("ignoreProcessingInstructions"), S.bIgnoreInstructions);
				B(TEXT("prettyPrinting"), S.bPrettyPrinting);
				return FValue();
			});
			Vm.DefineStaticMethod(Xml, TEXT("settings"), [](FVm& V, const FValue&, FArgs)
			{
				const FXmlSettings& S = Settings(V);
				FObject* O = V.NewObject();
				V.Set(FValue::Object(O), TEXT("ignoreWhitespace"), FValue::Bool(S.bIgnoreWhitespace));
				V.Set(FValue::Object(O), TEXT("ignoreComments"), FValue::Bool(S.bIgnoreComments));
				V.Set(FValue::Object(O), TEXT("ignoreProcessingInstructions"), FValue::Bool(S.bIgnoreInstructions));
				V.Set(FValue::Object(O), TEXT("prettyPrinting"), FValue::Bool(S.bPrettyPrinting));
				V.Set(FValue::Object(O), TEXT("prettyIndent"), FValue::Int(S.PrettyIndent));
				return FValue::Object(O);
			});
			Vm.DefineStaticMethod(Xml, TEXT("defaultSettings"), [](FVm& V, const FValue&, FArgs)
			{
				FObject* O = V.NewObject();
				for (const TCHAR* N : { TEXT("ignoreWhitespace"), TEXT("ignoreComments"), TEXT("ignoreProcessingInstructions"), TEXT("prettyPrinting") }) V.Set(FValue::Object(O), N, FValue::Bool(true));
				V.Set(FValue::Object(O), TEXT("prettyIndent"), FValue::Int(2));
				return FValue::Object(O);
			});

			// Methods both have (a list of one acts as its item).
			auto Both = [&Vm, Xml, List](const TCHAR* Name, FNative Native)
			{
				Vm.DefineMethod(Xml, Name, Native);
				Vm.DefineMethod(List, Name, MoveTemp(Native));
			};
			auto Nodes = [](const FValue& This) { TArray<FXmlRef> Out; NodesOf(This, Out); return Out; };
			auto NameArg = [](FVm& V, const FValue& A, bool bAttribute)
			{
				FRuntimeName N;
				if (!A.IsUndefined()) { N.Key = A; N.bHasKey = true; if (A.IsString()) N.Name = V.Atom(A.S); }
				N.bAttribute = bAttribute;
				return NameOf(V, N);
			};

			Both(TEXT("toString"), [](FVm& V, const FValue& This, FArgs) { FObject* O = This.AsObject(); return FValue::String(O ? ToString(V, O) : FString()); });
			Both(TEXT("toXMLString"), [](FVm& V, const FValue& This, FArgs) { FObject* O = This.AsObject(); return FValue::String(O ? ToXmlString(V, O) : FString()); });
			Both(TEXT("valueOf"), [](FVm&, const FValue& This, FArgs) { return This; });
			Both(TEXT("length"), [Nodes](FVm&, const FValue& This, FArgs) { return FValue::Int(Nodes(This).Num()); });
			Both(TEXT("hasSimpleContent"), [Nodes](FVm&, const FValue& This, FArgs)
			{
				const TArray<FXmlRef> N = Nodes(This);
				if (N.Num() == 1) return FValue::Bool(HasSimpleContent(*N[0]));
				for (const FXmlRef& I : N) if (I->Kind == EXml::Element) return FValue::Bool(false);
				return FValue::Bool(true);
			});
			Both(TEXT("hasComplexContent"), [Nodes](FVm&, const FValue& This, FArgs)
			{
				const TArray<FXmlRef> N = Nodes(This);
				if (N.Num() == 1) return FValue::Bool(N[0]->Kind == EXml::Element && !HasSimpleContent(*N[0]));
				for (const FXmlRef& I : N) if (I->Kind == EXml::Element) return FValue::Bool(true);
				return FValue::Bool(false);
			});
			Both(TEXT("children"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				FXmlName Any; Any.bAny = true;
				TArray<FXmlRef> Out;
				Select(Nodes(This), Any, Out);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("child"), [Nodes, NameArg](FVm& V, const FValue& This, FArgs A)
			{
				TArray<FXmlRef> Out;
				uint32 Index;
				FRuntimeName R; R.Key = XArg(A, 0); R.bHasKey = true;
				if (R.IsIndex(Index))
				{
					for (const FXmlRef& N : Nodes(This)) if (N->Children.IsValidIndex(int32(Index))) Out.Add(N->Children[int32(Index)]);
				}
				else Select(Nodes(This), NameArg(V, XArg(A, 0), false), Out);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("elements"), [Nodes, NameArg](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlName N = A.Num() ? NameArg(V, A[0], false) : FXmlName{ FString(), true, false };
				TArray<FXmlRef> Out;
				for (const FXmlRef& E : Nodes(This))
				{
					if (E->Kind != EXml::Element) continue;
					for (const FXmlRef& C : E->Children) if (C->Kind == EXml::Element && N.Matches(*C)) Out.Add(C);
				}
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("attribute"), [Nodes, NameArg](FVm& V, const FValue& This, FArgs A)
			{
				TArray<FXmlRef> Out;
				Select(Nodes(This), NameArg(V, XArg(A, 0), true), Out);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("attributes"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				FXmlName Any; Any.bAny = true; Any.bAttribute = true;
				TArray<FXmlRef> Out;
				Select(Nodes(This), Any, Out);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("descendants"), [Nodes, NameArg](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlName N = A.Num() ? NameArg(V, A[0], false) : FXmlName{ FString(), true, false };
				TArray<FXmlRef> Out;
				for (const FXmlRef& E : Nodes(This)) Descend(E, N, Out);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("text"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				TArray<FXmlRef> Out;
				for (const FXmlRef& E : Nodes(This)) for (const FXmlRef& C : E->Children) if (C->Kind == EXml::Text) Out.Add(C);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("comments"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				TArray<FXmlRef> Out;
				for (const FXmlRef& E : Nodes(This)) for (const FXmlRef& C : E->Children) if (C->Kind == EXml::Comment) Out.Add(C);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("processingInstructions"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				TArray<FXmlRef> Out;
				for (const FXmlRef& E : Nodes(This)) for (const FXmlRef& C : E->Children) if (C->Kind == EXml::Instruction) Out.Add(C);
				return FValue::Object(NewList(V, MoveTemp(Out)));
			});
			Both(TEXT("parent"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				FXmlRef Parent;
				for (const FXmlRef& N : Nodes(This))
				{
					const FXmlRef P = N->Parent.Pin();
					if (Parent && P != Parent) return FValue::Undefined();
					Parent = P;
				}
				return Parent ? Wrap(V, Parent) : FValue::Undefined();
			});
			Both(TEXT("copy"), [Nodes](FVm& V, const FValue& This, FArgs)
			{
				FObject* O = This.AsObject();
				TArray<FXmlRef> Copies;
				for (const FXmlRef& N : Nodes(This)) Copies.Add(Clone(*N, nullptr));
				if (O && O->Kind == EKind::Xml) return Copies.Num() ? Wrap(V, Copies[0]) : FValue();
				return FValue::Object(NewList(V, MoveTemp(Copies)));
			});
			Both(TEXT("contains"), [](FVm& V, const FValue& This, FArgs A)
			{
				FObject* O = This.AsObject();
				FObject* Other = XArg(A, 0).AsObject();
				if (!O || !Other || (Other->Kind != EKind::Xml && Other->Kind != EKind::XmlList)) return FValue::Bool(false);
				for (int32 i = 0; i < Count(O); ++i)
				{
					const FValue Item = ItemAt(V, O, i);
					if (Equals(V, Item.AsObject(), Other)) return FValue::Bool(true);
				}
				return FValue::Bool(false);
			});
			Both(TEXT("name"), [](FVm& V, const FValue& This, FArgs)
			{
				const FXmlRef N = Single(V, This, TEXT("name"));
				if (!N || N->Kind == EXml::Text || N->Kind == EXml::Comment) return FValue::Null();
				return MakeQName(V, N->Uri, N->Name);
			});
			Both(TEXT("localName"), [](FVm& V, const FValue& This, FArgs)
			{
				const FXmlRef N = Single(V, This, TEXT("localName"));
				if (!N || N->Kind == EXml::Text || N->Kind == EXml::Comment) return FValue::Null();
				return FValue::String(N->Name);
			});
			Both(TEXT("nodeKind"), [](FVm& V, const FValue& This, FArgs)
			{
				const FXmlRef N = Single(V, This, TEXT("nodeKind"));
				if (!N) return FValue::String(TEXT("text"));
				static const TCHAR* Kinds[] = { TEXT("element"), TEXT("text"), TEXT("attribute"), TEXT("comment"), TEXT("processing-instruction") };
				return FValue::String(Kinds[uint8(N->Kind)]);
			});
			Both(TEXT("childIndex"), [](FVm& V, const FValue& This, FArgs)
			{
				const FXmlRef N = Single(V, This, TEXT("childIndex"));
				const FXmlRef P = N ? N->Parent.Pin() : nullptr;
				return FValue::Int(P && N->Kind != EXml::Attribute ? P->Children.IndexOfByKey(N) : -1);
			});
			Both(TEXT("namespace"), [](FVm&, const FValue&, FArgs) { return FValue::Undefined(); });
			Both(TEXT("namespaceDeclarations"), [](FVm& V, const FValue&, FArgs) { return FValue::Object(V.NewArray()); });
			Both(TEXT("inScopeNamespaces"), [](FVm& V, const FValue&, FArgs) { return FValue::Object(V.NewArray()); });
			Both(TEXT("addNamespace"), [](FVm&, const FValue& This, FArgs) { return This; });
			Both(TEXT("removeNamespace"), [](FVm&, const FValue& This, FArgs) { return This; });
			Both(TEXT("setNamespace"), [](FVm&, const FValue&, FArgs) { return FValue(); });
			Both(TEXT("normalize"), [Nodes](FVm&, const FValue& This, FArgs)
			{
				TFunction<void(const FXmlRef&)> Norm = [&Norm](const FXmlRef& E)
				{
					for (int32 i = E->Children.Num() - 1; i >= 0; --i)
					{
						const FXmlRef& C = E->Children[i];
						if (C->Kind == EXml::Element) { Norm(C); continue; }
						if (C->Kind != EXml::Text) continue;
						if (i > 0 && E->Children[i - 1]->Kind == EXml::Text) { E->Children[i - 1]->Value += C->Value; E->Children.RemoveAt(i); }
						else if (C->Value.IsEmpty()) E->Children.RemoveAt(i);
					}
				};
				for (const FXmlRef& N : Nodes(This)) if (N->Kind == EXml::Element) Norm(N);
				return This;
			});
			Both(TEXT("appendChild"), [](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlRef E = Single(V, This, TEXT("appendChild"));
				if (E && E->Kind == EXml::Element) { TArray<FXmlRef> New; ContentFrom(V, XArg(A, 0), E, New); E->Children.Append(New); }
				return This;
			});
			Both(TEXT("prependChild"), [](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlRef E = Single(V, This, TEXT("prependChild"));
				if (E && E->Kind == EXml::Element) { TArray<FXmlRef> New; ContentFrom(V, XArg(A, 0), E, New); E->Children.Insert(New, 0); }
				return This;
			});
			auto InsertNear = [](FVm& V, const FValue& This, FArgs A, bool bAfter)
			{
				const FXmlRef E = Single(V, This, bAfter ? TEXT("insertChildAfter") : TEXT("insertChildBefore"));
				if (!E || E->Kind != EXml::Element) return FValue::Undefined();
				TArray<FXmlRef> Ref;
				NodesOf(XArg(A, 0), Ref);
				int32 At = XArg(A, 0).IsNull() ? (bAfter ? 0 : E->Children.Num()) : (Ref.Num() ? E->Children.IndexOfByKey(Ref[0]) : INDEX_NONE);
				if (At == INDEX_NONE) return FValue::Undefined();
				if (bAfter && !XArg(A, 0).IsNull()) ++At;
				TArray<FXmlRef> New;
				ContentFrom(V, XArg(A, 1), E, New);
				E->Children.Insert(New, At);
				return This;
			};
			Both(TEXT("insertChildAfter"), [InsertNear](FVm& V, const FValue& This, FArgs A) { return InsertNear(V, This, A, true); });
			Both(TEXT("insertChildBefore"), [InsertNear](FVm& V, const FValue& This, FArgs A) { return InsertNear(V, This, A, false); });
			Both(TEXT("setChildren"), [](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlRef E = Single(V, This, TEXT("setChildren"));
				if (E && E->Kind == EXml::Element) SetChildren(V, E, XArg(A, 0));
				return This;
			});
			Both(TEXT("replace"), [NameArg](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlRef E = Single(V, This, TEXT("replace"));
				if (!E || E->Kind != EXml::Element) return This;
				uint32 Index;
				FRuntimeName R; R.Key = XArg(A, 0); R.bHasKey = true;
				TArray<FXmlRef> New;
				ContentFrom(V, XArg(A, 1), E, New);
				if (R.IsIndex(Index))
				{
					if (E->Children.IsValidIndex(int32(Index))) { E->Children.RemoveAt(int32(Index)); E->Children.Insert(New, int32(Index)); }
					else E->Children.Append(New);
					return This;
				}
				const FXmlName N = NameArg(V, XArg(A, 0), false);
				int32 First = INDEX_NONE;
				for (int32 i = E->Children.Num() - 1; i >= 0; --i)
				{
					if (!(N.bAny || (E->Children[i]->Kind == EXml::Element && E->Children[i]->Name == N.Text))) continue;
					E->Children.RemoveAt(i);
					First = i;
				}
				if (First != INDEX_NONE) E->Children.Insert(New, First);
				return This;
			});
			Both(TEXT("setName"), [](FVm& V, const FValue& This, FArgs A)
			{
				const FXmlRef E = Single(V, This, TEXT("setName"));
				FObject* Q = XArg(A, 0).AsObject();
				const FXmlSettings& S = Settings(V);
				if (E) E->Name = Q && Q->Class == S.QNameClass ? V.ToString(Q->Slots[S.QLocal]) : V.ToString(XArg(A, 0));
				return FValue();
			});
			Both(TEXT("setLocalName"), [](FVm& V, const FValue& This, FArgs A)
			{
				if (const FXmlRef E = Single(V, This, TEXT("setLocalName"))) E->Name = V.ToString(XArg(A, 0));
				return FValue();
			});
			Both(TEXT("hasOwnProperty"), [](FVm& V, const FValue& This, FArgs A)
			{
				FObject* O = This.AsObject();
				if (!O) return FValue::Bool(false);
				FRuntimeName N; N.Key = XArg(A, 0); N.bHasKey = true;
				if (XArg(A, 0).IsString()) N.Name = V.Atom(XArg(A, 0).S);
				return FValue::Bool(Has(V, O, N));
			});
			Both(TEXT("propertyIsEnumerable"), [](FVm& V, const FValue& This, FArgs A)
			{
				FObject* O = This.AsObject();
				FRuntimeName N; N.Key = XArg(A, 0); N.bHasKey = true;
				uint32 Index;
				return FValue::Bool(O && N.IsIndex(Index) && int32(Index) < Count(O));
			});
		}
	}
}
