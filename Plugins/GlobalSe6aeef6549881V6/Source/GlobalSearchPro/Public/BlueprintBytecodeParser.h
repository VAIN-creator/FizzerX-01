// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Script.h"

/**
 * Lightweight bytecode parser for extracting function call references
 * without loading blueprint graphs.
 *
 * Based on FKismetBytecodeDisassembler but optimized for reference extraction only.
 */
class GLOBALSEARCHPRO_API FBlueprintBytecodeParser
{
public:
	FBlueprintBytecodeParser();
	~FBlueprintBytecodeParser();

	/**
	 * Parse all function calls from a UFunction's bytecode
	 * @param Function - The function to parse
	 * @param OutFunctionCalls - Array to receive called function names
	 * @param OutVariableAccesses - Array to receive accessed variable names
	 * @return true if parsing succeeded without errors
	 */
	bool ParseFunctionBytecode(
		UFunction* Function,
		TArray<FString>& OutFunctionCalls,
		TArray<FString>& OutVariableAccesses
	);

private:
	/** Current bytecode script being parsed */
	const TArray<uint8>* Script;

	/** Current position in the bytecode array */
	int32 ScriptIndex;

	/** Maximum safe index (Script->Num()) */
	int32 ScriptMaxIndex;

	// ========== Safe Reading Methods ==========

	/** Check if we can safely read N bytes */
	FORCEINLINE bool CanRead(int32 NumBytes) const
	{
		return (ScriptIndex + NumBytes) <= ScriptMaxIndex;
	}

	/** Read a single byte from bytecode */
	uint8 ReadByte();

	/** Read a 16-bit unsigned integer */
	uint16 ReadUInt16();

	/** Read a 32-bit signed integer */
	int32 ReadInt32();

	/** Read a 32-bit unsigned integer */
	uint32 ReadUInt32();

	/** Read a 64-bit unsigned integer */
	uint64 ReadUInt64();

	/** Read an FName from bytecode */
	FName ReadName();

	/** Read a pointer from bytecode (templated for different pointer types) */
	template <typename T>
	T* ReadPointer()
	{
		return (T*)ReadUInt64();
	}

	/** Read a code offset (used for jumps) */
	CodeSkipSizeType ReadSkipCount();

	// ========== Expression Parsing ==========

	/**
	 * Parse a single expression/instruction
	 * @param Opcode - The expression token (if already read, pass it; otherwise reads it)
	 * @return The opcode that was processed
	 */
	EExprToken ParseExpression(EExprToken Opcode = EX_Nothing);

	/**
	 * Skip over an expression without parsing details
	 * Reads the next opcode byte and skips that expression
	 */
	void SkipExpression();

	/**
	 * Skip over an expression with a known opcode
	 * Used when the opcode has already been read
	 */
	void SkipExpression(EExprToken Opcode);

	// ========== Function Call Handlers ==========

	/** Handle EX_VirtualFunction */
	void HandleVirtualFunction(TArray<FString>& OutFunctionCalls);

	/** Handle EX_FinalFunction */
	void HandleFinalFunction(TArray<FString>& OutFunctionCalls);

	/** Handle EX_LocalVirtualFunction */
	void HandleLocalVirtualFunction(TArray<FString>& OutFunctionCalls);

	/** Handle EX_LocalFinalFunction */
	void HandleLocalFinalFunction(TArray<FString>& OutFunctionCalls);

	/** Handle EX_CallMath (stack function) */
	void HandleCallMath(TArray<FString>& OutFunctionCalls);

	// ========== Variable Access Handlers ==========

	/** Handle variable access (local, instance, default) */
	void HandleVariableAccess(EExprToken Opcode, TArray<FString>& OutVariableAccesses);

	/** Safely read property name with SEH protection - returns true if successful */
	static bool TryReadPropertyName(FProperty* Property, FName& OutName);

	// ========== Utility ==========

	/** Reset parser state for a new function */
	void Reset();

	/** Log parsing error with current context */
	void LogError(const FString& Message);
};
