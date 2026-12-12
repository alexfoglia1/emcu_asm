#pragma once

#include "cpu.h"
#include "mem.h"

#include <QString>
#include <QVariant>

namespace assembler
{
	static const char* KEYWORD_TEXT   = "text";
	static const char* KEYWORD_DATA   = "data";
	static const char* KEYWORD_BASE	  = "base";
	static const char* KEYWORD_BYTE   = "byte";
	static const char* KEYWORD_WORD   = "word";
	static const char* KEYWORD_LONG   = "long";
	static const char* KEYWORD_STRING = "string";

	typedef enum : quint8
	{
		ASM_ERR_NOERROR = 0,
		ASM_ERR_INVALID_TOKEN,
		ASM_ERR_UNEXPECTED_TOKEN_SEQUENCE,
		ASM_ERR_INVALID_SEGMENT_DEFINITION,
		ASM_ERR_EXPECTED_SEGMENT_DEFINITION,
		ASM_ERR_INVALID_DECLARATION,
		ASM_ERR_INVALID_OPCODE_FOR_SEQUENCE,
		ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE,
		ASM_ERR_INTERNAL,
		ASM_ERR_INVALID_DATA_TYPE,
		ASM_ERR_MISSING_NEWLINE,
		ASM_ERR_UNDEFINED_SYMBOL,
		ASM_ERR_INVALID_OPERAND,
		ASM_ERR_TEXT_OVERFLOW,
		ASM_ERR_DATA_OVERFLOW,
		ASM_ERR_RESERVED_REGION
	} ASM_ERR;

	typedef enum : quint8
	{
		LABEL_TOKEN = 0,
		DECLARATION_TOKEN,
		SEGMENT_TOKEN,
		OPCODE_TOKEN,
		IMMEDIATE_VALUE_TOKEN,
		REGISTER_TOKEN,
		NEWLINE_TOKEN,
		DATATYPE_TOKEN,
		ARRAY_TOKEN,
		FILE_TOKEN,
		SYMBOL_TOKEN,
		COMMENT_TOKEN,
		INVALID_TOKEN
	} ASM_TOKEN;

	typedef enum : quint8
	{
		LABEL_DEFINITION = 0,
		SEGMENT_DEFINITION,
		SCALAR_DECLARATION,
		ARRAY_DECLARATION,
		FILE_DECLARATION,
		ERR_NOP_RET_TST_RST,
		JMPIM_JALIM_SYS_INT,
		JMPREG,
		JMPSYM_JALSYM,
		PSH_POP_MFR,
		LIM_MAL,
		LIM_SYMBOL,
		MOV_NOT_STORE_LOAD,
		CONDJUMP_IMMEDIATE,
		CONDJUMP_SYMBOL,
		ALU_OPERATION
	} ASM_USER_OPERATION;

	typedef enum : quint8
	{
		WAIT_SEGMENT = 0,
		WAIT_DECLARATION,
		WAIT_INSTRUCTION,
	} ASM_FSM_STATE;

	typedef enum : quint8
	{
		BYTE = 0,
		WORD = 1,
		LONG = 2,
		STRING = 3
	} ASM_SCALAR_TYPE;

	typedef enum : quint8
	{
		MEM_REF_SYMBOL,
		SYMBOL_REGISTER,
		SYMBOL_IMMEDIATE
	} ASM_SYMBOL_T;

	typedef struct
	{
		QString symbol;
		ASM_SCALAR_TYPE type;
		QVariant value;
		uint32_t resolved_address;
	} asm_scalar_def_t;

	typedef struct
	{
		QString symbol;
		ASM_SCALAR_TYPE type;
		QVariantList values;
		uint32_t resolved_address;
	} asm_array_def_t;

	typedef struct
	{
		QString symbol;
		size_t size;
		uint8_t* raw_bytes;
		uint32_t resolved_address;
	} asm_file_def_t;

	typedef struct
	{
		QString symbol;
		quint32 line_index;
		uint32_t resolved_address;
	} asm_label_def_t;

	typedef struct
	{
		ecpu_opcode_t opcode;
		ASM_SYMBOL_T op1_symbol;
		ASM_SYMBOL_T op2_symbol;
		ASM_SYMBOL_T op3_symbol;
		QVariant op1;
		QVariant op2;
		QVariant op3;
	} asm_symbolic_instr_t;

	ASM_ERR submit_line(uint32_t line_index, QString& text_line);
	ASM_ERR resolve_symbols();
	ASM_ERR build_elf(bool text_only);
	bool write_elf(QString path);
	bool write_text_only(QString path);
	bool write_hex(const QString& path, const QByteArray& file_written);
}