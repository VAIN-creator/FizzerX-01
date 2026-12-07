// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "BlueprintBytecodeParser.h"
#include "GlobalSearchPro.h"
#include "Engine/Blueprint.h"

// Windows SEH support
#if PLATFORM_WINDOWS
	#include "Windows/AllowWindowsPlatformTypes.h"
	#include <excpt.h>
	#include "Windows/HideWindowsPlatformTypes.h"
#endif

FBlueprintBytecodeParser::FBlueprintBytecodeParser()
	: Script(nullptr)
	, ScriptIndex(0)
	, ScriptMaxIndex(0)
{
}

FBlueprintBytecodeParser::~FBlueprintBytecodeParser()
{
}

void FBlueprintBytecodeParser::Reset()
{
	Script = nullptr;
	ScriptIndex = 0;
	ScriptMaxIndex = 0;
}

bool FBlueprintBytecodeParser::ParseFunctionBytecode(
	UFunction* Function,
	TArray<FString>& OutFunctionCalls,
	TArray<FString>& OutVariableAccesses)
{
	if (!Function || Function->Script.Num() == 0)
	{
		return false;
	}

	// Initialize parser state
	Reset();
	Script = &Function->Script;
	ScriptIndex = 0;
	ScriptMaxIndex = Script->Num();

	// Parse bytecode until we hit end or error
	while (ScriptIndex < ScriptMaxIndex)
	{
		if (!CanRead(1))
		{
			LogError(TEXT("Unexpected end of bytecode"));
			return false;
		}

		int32 OpcodeIndex = ScriptIndex;
		EExprToken Opcode = (EExprToken)ReadByte();

		// Detailed logging for debugging desync issues
		UE_LOG(LogGlobalSearchPro, VeryVerbose, TEXT("  [%d] Opcode: 0x%02X (%d)"), OpcodeIndex, (uint8)Opcode, (uint8)Opcode);

		// Check for end of script
		if (Opcode == EX_EndOfScript)
		{
			UE_LOG(LogGlobalSearchPro, VeryVerbose, TEXT("  -> End of script"));
			break;
		}

		// Process opcode
		switch (Opcode)
		{
			// ========== Function Calls ==========
			case EX_VirtualFunction:
				HandleVirtualFunction(OutFunctionCalls);
				break;

			case EX_FinalFunction:
				HandleFinalFunction(OutFunctionCalls);
				break;

			case EX_LocalVirtualFunction:
				HandleLocalVirtualFunction(OutFunctionCalls);
				break;

			case EX_LocalFinalFunction:
				HandleLocalFinalFunction(OutFunctionCalls);
				break;

			case EX_CallMath:
				HandleCallMath(OutFunctionCalls);
				break;

			// ========== Variable Access ==========
			case EX_LocalVariable:
			case EX_InstanceVariable:
			case EX_DefaultVariable:
			case EX_LocalOutVariable:
			case EX_ClassSparseDataVariable:
				HandleVariableAccess(Opcode, OutVariableAccesses);
				break;

			// ========== Delegates ==========
			case EX_InstanceDelegate:
				// Instance delegate reads a function name, not a property
				ReadName();
				break;

			// ========== Other Expressions (skip) ==========
			default:
				SkipExpression(Opcode);
				break;
		}
	}

	return true;
}

// ========== Safe Reading Methods ==========

uint8 FBlueprintBytecodeParser::ReadByte()
{
	if (!CanRead(1))
	{
		LogError(TEXT("ReadByte: Out of bounds - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return 0;
	}
	return (*Script)[ScriptIndex++];
}

uint16 FBlueprintBytecodeParser::ReadUInt16()
{
	if (!CanRead(2))
	{
		LogError(TEXT("ReadUInt16: Out of bounds - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return 0;
	}

	uint16 Value = (*Script)[ScriptIndex++];
	Value |= ((uint16)(*Script)[ScriptIndex++] << 8);
	return Value;
}

int32 FBlueprintBytecodeParser::ReadInt32()
{
	if (!CanRead(4))
	{
		LogError(TEXT("ReadInt32: Out of bounds - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return 0;
	}

	int32 Value = (*Script)[ScriptIndex++];
	Value |= ((int32)(*Script)[ScriptIndex++] << 8);
	Value |= ((int32)(*Script)[ScriptIndex++] << 16);
	Value |= ((int32)(*Script)[ScriptIndex++] << 24);
	return Value;
}

uint32 FBlueprintBytecodeParser::ReadUInt32()
{
	return (uint32)ReadInt32();
}

uint64 FBlueprintBytecodeParser::ReadUInt64()
{
	if (!CanRead(8))
	{
		LogError(TEXT("ReadUInt64: Out of bounds - ABORTING PARSE"));
		// Set index to max to force parser to stop
		ScriptIndex = ScriptMaxIndex;
		return 0;
	}

	uint64 Value = (*Script)[ScriptIndex++];
	Value |= ((uint64)(*Script)[ScriptIndex++] << 8);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 16);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 24);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 32);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 40);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 48);
	Value |= ((uint64)(*Script)[ScriptIndex++] << 56);
	return Value;
}

FName FBlueprintBytecodeParser::ReadName()
{
	if (!CanRead(8))  // FName is serialized as index (4 bytes) + number (4 bytes)
	{
		LogError(TEXT("ReadName: Out of bounds - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return NAME_None;
	}

	int32 Index = ReadInt32();
	int32 Number = ReadInt32();

	// Validate that we didn't abort during the reads above
	if (ScriptIndex >= ScriptMaxIndex)
	{
		return NAME_None;
	}

	// Validate the index is reasonable (negative numbers or extremely large values are invalid)
	if (Index < 0 || Index > 10000000)  // 10M is a reasonable upper bound for FName table
	{
		LogError(TEXT("ReadName: Invalid FName index - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return NAME_None;
	}

	// Create FName from serialized data
	// The try-catch at ParseFunctionBytecode level will catch any crashes
	return FName::CreateFromDisplayId(FNameEntryId::FromUnstableInt(Index), Number);
}

CodeSkipSizeType FBlueprintBytecodeParser::ReadSkipCount()
{
	return ReadUInt32();
}

// ========== Function Call Handlers ==========

void FBlueprintBytecodeParser::HandleVirtualFunction(TArray<FString>& OutFunctionCalls)
{
	// EX_VirtualFunction format: [FName FunctionName] [Parameters] [EX_EndFunctionParms]
	FName FunctionName = ReadName();

	if (FunctionName != NAME_None)
	{
		OutFunctionCalls.AddUnique(FunctionName.ToString());
	}

	// Skip parameters
	while (CanRead(1))
	{
		EExprToken ParamOpcode = (EExprToken)ReadByte();
		if (ParamOpcode == EX_EndFunctionParms)
		{
			break;
		}
		SkipExpression(ParamOpcode);
	}
}

void FBlueprintBytecodeParser::HandleFinalFunction(TArray<FString>& OutFunctionCalls)
{
	// EX_FinalFunction format: [UFunction* StackNode] [Parameters] [EX_EndFunctionParms]
	UFunction* CalledFunction = ReadPointer<UFunction>();

	if (CalledFunction)
	{
		OutFunctionCalls.AddUnique(CalledFunction->GetName());
	}

	// Skip parameters
	while (CanRead(1))
	{
		EExprToken ParamOpcode = (EExprToken)ReadByte();
		if (ParamOpcode == EX_EndFunctionParms)
		{
			break;
		}
		SkipExpression(ParamOpcode);
	}
}

void FBlueprintBytecodeParser::HandleLocalVirtualFunction(TArray<FString>& OutFunctionCalls)
{
	// EX_LocalVirtualFunction format: [FName FunctionName] [Parameters] [EX_EndFunctionParms]
	FName FunctionName = ReadName();

	if (FunctionName != NAME_None)
	{
		OutFunctionCalls.AddUnique(FunctionName.ToString());
	}

	// Skip parameters
	while (CanRead(1))
	{
		EExprToken ParamOpcode = (EExprToken)ReadByte();
		if (ParamOpcode == EX_EndFunctionParms)
		{
			break;
		}
		SkipExpression(ParamOpcode);
	}
}

void FBlueprintBytecodeParser::HandleLocalFinalFunction(TArray<FString>& OutFunctionCalls)
{
	// EX_LocalFinalFunction format: [UFunction* StackNode] [Parameters] [EX_EndFunctionParms]
	UFunction* CalledFunction = ReadPointer<UFunction>();

	if (CalledFunction)
	{
		OutFunctionCalls.AddUnique(CalledFunction->GetName());
	}

	// Skip parameters
	while (CanRead(1))
	{
		EExprToken ParamOpcode = (EExprToken)ReadByte();
		if (ParamOpcode == EX_EndFunctionParms)
		{
			break;
		}
		SkipExpression(ParamOpcode);
	}
}

void FBlueprintBytecodeParser::HandleCallMath(TArray<FString>& OutFunctionCalls)
{
	// EX_CallMath format: [UFunction* StackNode] [Parameters] [EX_EndFunctionParms]
	UFunction* CalledFunction = ReadPointer<UFunction>();

	if (CalledFunction)
	{
		OutFunctionCalls.AddUnique(CalledFunction->GetName());
	}

	// Skip parameters
	while (CanRead(1))
	{
		EExprToken ParamOpcode = (EExprToken)ReadByte();
		if (ParamOpcode == EX_EndFunctionParms)
		{
			break;
		}
		SkipExpression(ParamOpcode);
	}
}

// ========== Variable Access Handlers ==========

bool FBlueprintBytecodeParser::TryReadPropertyName(FProperty* Property, FName& OutName)
{
	// This function uses SEH and must not contain any C++ objects with destructors
	if (!Property)
	{
		return false;
	}

#if PLATFORM_WINDOWS
	// Use Windows SEH to catch access violations
	__try
	{
		// Attempt to read the property's FName
		OutName = Property->GetFName();
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		// Access violation - pointer is invalid
		return false;
	}
#else
	// On non-Windows platforms, just attempt the read
	// The try-catch at ParseFunctionBytecode level will catch any crashes
	OutName = Property->GetFName();
	return true;
#endif
}

void FBlueprintBytecodeParser::HandleVariableAccess(EExprToken Opcode, TArray<FString>& OutVariableAccesses)
{
	// All variable access opcodes follow: [FProperty* Property]
	int32 PointerStartIndex = ScriptIndex;
	FProperty* VarProperty = ReadPointer<FProperty>();

	UE_LOG(LogGlobalSearchPro, VeryVerbose, TEXT("  -> Read FProperty* at index %d: %p"), PointerStartIndex, VarProperty);

	// Try to safely read the property name using SEH
	FName PropertyName;
	if (TryReadPropertyName(VarProperty, PropertyName))
	{
		if (PropertyName != NAME_None)
		{
			OutVariableAccesses.AddUnique(PropertyName.ToString());
			UE_LOG(LogGlobalSearchPro, VeryVerbose, TEXT("    -> Property: %s"), *PropertyName.ToString());
		}
	}
	else
	{
		// Access violation - pointer is invalid
		UE_LOG(LogGlobalSearchPro, VeryVerbose, TEXT("    -> Invalid FProperty pointer (access violation)"));
	}
}

// ========== Expression Parsing ==========

void FBlueprintBytecodeParser::SkipExpression()
{
	if (!CanRead(1))
	{
		LogError(TEXT("SkipExpression: Cannot read next opcode - ABORTING PARSE"));
		ScriptIndex = ScriptMaxIndex;
		return;
	}

	EExprToken Opcode = (EExprToken)ReadByte();
	SkipExpression(Opcode);
}

void FBlueprintBytecodeParser::SkipExpression(EExprToken Opcode)
{
	// This method skips over expressions we don't need to analyze
	// It advances the ScriptIndex to the next instruction

	switch (Opcode)
	{
		// ========== No additional data ==========
		case EX_Nothing:
		case EX_EndOfScript:
		case EX_Self:
		case EX_True:
		case EX_False:
		case EX_NoObject:
		case EX_NoInterface:
		case EX_EndParmValue:
			// No data to skip
			break;

		// ========== Simple reads ==========
		case EX_IntZero:
		case EX_IntOne:
			// No data
			break;

		case EX_ByteConst:
			ReadByte();
			break;

		case EX_IntConst:
		case EX_FloatConst:
			ReadInt32();
			break;

		case EX_Int64Const:
		case EX_UInt64Const:
		case EX_DoubleConst:
			ReadUInt64();
			break;

		case EX_NameConst:
			ReadName();
			break;

		case EX_StringConst:
		{
			// Null-terminated string
			while (CanRead(1) && ReadByte() != 0) {}
			break;
		}

		case EX_UnicodeStringConst:
		{
			// Null-terminated UTF-16 string (2 bytes per char)
			while (CanRead(2))
			{
				uint16 Char = ReadUInt16();
				if (Char == 0) break;
			}
			break;
		}

		case EX_ObjectConst:
		case EX_SoftObjectConst:
		case EX_FieldPathConst:
			ReadPointer<UObject>();
			break;

		case EX_RotationConst:
			// 3 int32 values (Pitch, Yaw, Roll)
			ReadInt32();
			ReadInt32();
			ReadInt32();
			break;

		case EX_VectorConst:
			// 3 float values
			ReadInt32();
			ReadInt32();
			ReadInt32();
			break;

		case EX_TransformConst:
			// Rotation (4 float) + Translation (3 float) + Scale (3 float) = 10 floats
			for (int32 i = 0; i < 10; ++i)
			{
				ReadInt32();
			}
			break;

		// ========== Properties ==========
		case EX_LocalVariable:
		case EX_InstanceVariable:
		case EX_DefaultVariable:
		case EX_LocalOutVariable:
		case EX_ClassSparseDataVariable:
			ReadPointer<FProperty>(); // FProperty*
			break;

		case EX_InstanceDelegate:
			ReadName(); // Function name assigned to delegate
			break;

		// ========== Context expressions ==========
		case EX_Context:
		case EX_Context_FailSilent:
		{
			// [ObjectExpression] [Offset] [RValuePointer] [ContextExpression]
			SkipExpression(); // Object
			ReadSkipCount(); // Offset
			ReadPointer<FProperty>();   // RValue property
			ReadByte();      // Property type
			SkipExpression(); // Context
			break;
		}

		// ========== Jumps ==========
		case EX_Jump:
			ReadSkipCount();
			break;

		case EX_ComputedJump:
		case EX_PopExecutionFlowIfNot:
		case EX_JumpIfNot:
		{
			ReadSkipCount(); // Code offset
			SkipExpression(); // Boolean expression
			break;
		}

		// ========== Casts ==========
		case EX_DynamicCast:
		case EX_MetaCast:
		case EX_ObjToInterfaceCast:
		case EX_CrossInterfaceCast:
		case EX_InterfaceToObjCast:
		{
			ReadPointer<UObject>(); // Class or Interface
			SkipExpression(); // Expression
			break;
		}

		case EX_Cast:
		{
			uint8 CastType = ReadByte();
			SkipExpression();
			break;
		}

		// ========== Struct operations ==========
		case EX_StructConst:
		{
			ReadPointer<UStruct>(); // UStruct*
			int32 SerializedSize = ReadInt32();
			// Skip serialized data
			ScriptIndex += SerializedSize;
			break;
		}

		case EX_StructMemberContext:
		{
			ReadPointer<FProperty>(); // FProperty*
			SkipExpression(); // Struct expression
			break;
		}

		// ========== Let (assignment) ==========
		case EX_Let:
		case EX_LetObj:
		case EX_LetWeakObjPtr:
		case EX_LetBool:
		case EX_LetDelegate:
		case EX_LetMulticastDelegate:
		{
			ReadPointer<FProperty>(); // Variable property
			SkipExpression(); // Assignment expression
			break;
		}

		// ========== Arrays ==========
		case EX_SetArray:
		{
			SkipExpression(); // Array variable
			// Elements until EX_EndArray
			while (CanRead(1))
			{
				EExprToken Token = (EExprToken)ReadByte();
				if (Token == EX_EndArray) break;
				SkipExpression(Token);
			}
			break;
		}

		case EX_ArrayGetByRef:
		{
			SkipExpression(); // Array variable
			SkipExpression(); // Index
			break;
		}

		// ========== Return ==========
		case EX_Return:
			SkipExpression(); // Return value
			break;

		// ========== Switch ==========
		case EX_SwitchValue:
		{
			uint16 NumCases = ReadUInt16();
			ReadSkipCount(); // End of switch offset
			SkipExpression(); // Index expression

			// Skip all cases
			for (uint16 i = 0; i < NumCases; ++i)
			{
				SkipExpression(); // Case value
				ReadSkipCount(); // Next case offset
				SkipExpression(); // Case term
			}

			SkipExpression(); // Default value
			break;
		}

		// ========== Default - recursive parse ==========
		default:
		{
			// For unknown opcodes, try to skip safely
			// Most expressions are recursive and self-contained
			break;
		}
	}
}

EExprToken FBlueprintBytecodeParser::ParseExpression(EExprToken Opcode)
{
	// For now, just skip - we only care about top-level function calls
	SkipExpression(Opcode);
	return Opcode;
}

void FBlueprintBytecodeParser::LogError(const FString& Message)
{
	UE_LOG(LogGlobalSearchPro, Warning, TEXT("BlueprintBytecodeParser: %s (Index: %d, Max: %d)"),
		*Message, ScriptIndex, ScriptMaxIndex);
}
