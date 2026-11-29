#include "assembler.h"
#include "mem.h"

#include <QStringList>
#include <QRegularExpression>
#include <QFile>
#include <QByteArray>
#include <QSaveFile>
#include <QDebug>
#include <cstring>

#include <iostream>

static QList<QString> _opcodes;
static const QMap<assembler::ASM_TOKEN, QRegularExpression> _tokenValidator =
{
	{assembler::ASM_TOKEN::LABEL_TOKEN, QRegularExpression(R"(^[a-zA-Z]+:$)")},
	{assembler::ASM_TOKEN::SEGMENT_TOKEN, QRegularExpression(R"(^\.[a-zA-Z]+:$)") },
	{assembler::ASM_TOKEN::DECLARATION_TOKEN, QRegularExpression(R"(^\.[a-zA-Z]+$)")},
	{assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN, QRegularExpression(R"(^(?:-?[0-9]+|[0-9a-fA-F]+h|"[^"]*"|'[^']*')$)")},
	{assembler::ASM_TOKEN::REGISTER_TOKEN, QRegularExpression(R"(^(?:ra|[lg](?:[0-9]|[12][0-9]|3[01]))$)")},
	{assembler::ASM_TOKEN::NEWLINE_TOKEN, QRegularExpression(R"(\r?\n)")},
	{assembler::ASM_TOKEN::DATATYPE_TOKEN, QRegularExpression(R"(^(?:byte|word|long|string)$)")},
	{assembler::ASM_TOKEN::ARRAY_TOKEN, QRegularExpression(R"(^\[(?:-?[0-9]+|[0-9a-fA-F]+h)(?:,(?:-?[0-9]+|[0-9a-fA-F]+h))*\]$)")},
	{assembler::ASM_TOKEN::FILE_TOKEN, QRegularExpression(R"(^\[file:///(.+)\]$)")},
	{assembler::ASM_TOKEN::SYMBOL_TOKEN, QRegularExpression(R"(^[a-zA-Z_][a-zA-Z0-9_]*$)")},
};

static const QMap<assembler::ASM_USER_OPERATION, QList<assembler::ASM_TOKEN>> _tokenSequenceValidator =
{
	{assembler::ASM_USER_OPERATION::LABEL_DEFINITION,
		{assembler::ASM_TOKEN::LABEL_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION,
		{assembler::ASM_TOKEN::SEGMENT_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::SCALAR_DECLARATION,
		{assembler::ASM_TOKEN::DECLARATION_TOKEN,
		assembler::ASM_TOKEN::DATATYPE_TOKEN,
		assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::ARRAY_DECLARATION,
		{assembler::ASM_TOKEN::DECLARATION_TOKEN,
		assembler::ASM_TOKEN::DATATYPE_TOKEN,
		assembler::ASM_TOKEN::ARRAY_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::FILE_DECLARATION,
		{assembler::ASM_TOKEN::DECLARATION_TOKEN,
		assembler::ASM_TOKEN::FILE_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::ERR_NOP_RET_TST_RST,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::JMPIM_JALIM_SYS_INT,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::JMPSYM_JALSYM,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::SYMBOL_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::PSH_POP_MFR,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::LIM_MAL,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::LIM_SYMBOL,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::SYMBOL_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::MOV_NOT_STORE_LOAD,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::CONDJUMP_IMMEDIATE,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::CONDJUMP_SYMBOL,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::SYMBOL_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::ALU_OPERATION,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	}
};

static QList<assembler::asm_scalar_def_t> _mScalars;
static QList<assembler::asm_array_def_t> _mArrays;
static QList<assembler::asm_file_def_t> _mFiles;
static QList<assembler::asm_label_def_t> _mLabels;
static QList<assembler::asm_symbolic_instr_t> _mInstructions;
static QList<ecpu_instr_t> _program;
static emem_elf_hdr_t _elf;
static size_t _data_size;

static assembler::ASM_FSM_STATE _fsm;

static QString sequence_to_string(const QList<assembler::ASM_TOKEN>& token_sequence)
{
	QStringList tokens;

	for (assembler::ASM_TOKEN token : token_sequence)
	{
		switch (token)
		{
		case assembler::ASM_TOKEN::LABEL_TOKEN:           tokens.append("LABEL"); break;
		case assembler::ASM_TOKEN::SEGMENT_TOKEN:         tokens.append("SEGMENT"); break;
		case assembler::ASM_TOKEN::DECLARATION_TOKEN:     tokens.append("DECLARATION"); break;
		case assembler::ASM_TOKEN::DATATYPE_TOKEN:        tokens.append("DATATYPE"); break;
		case assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN: tokens.append("IMMEDIATE"); break;
		case assembler::ASM_TOKEN::ARRAY_TOKEN:           tokens.append("ARRAY"); break;
		case assembler::ASM_TOKEN::FILE_TOKEN:            tokens.append("FILE"); break;
		case assembler::ASM_TOKEN::OPCODE_TOKEN:          tokens.append("OPCODE"); break;
		case assembler::ASM_TOKEN::REGISTER_TOKEN:        tokens.append("REGISTER"); break;
		case assembler::ASM_TOKEN::SYMBOL_TOKEN:          tokens.append("SYMBOL"); break;
		case assembler::ASM_TOKEN::NEWLINE_TOKEN:         tokens.append("NEWLINE"); break;
		default:                                          tokens.append("UNKNOWN"); break;
		}
	}

	return tokens.join(" ");
}

static QList<assembler::ASM_TOKEN> decode_token(uint32_t line_index, QStringList& tokens)
{
	QList<assembler::ASM_TOKEN> decoded;
	size_t n_tokens = tokens.size();

	for (size_t i = 0; i < n_tokens; i++)
	{
		QString token = tokens.at(i);
		if (_opcodes.contains(token))
		{
			decoded.push_back(assembler::ASM_TOKEN::OPCODE_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::LABEL_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::LABEL_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::SEGMENT_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::SEGMENT_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::DECLARATION_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::DECLARATION_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::REGISTER_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::REGISTER_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::NEWLINE_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::NEWLINE_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::DATATYPE_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::DATATYPE_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::ARRAY_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::ARRAY_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::FILE_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::FILE_TOKEN);
		}
		else if (_tokenValidator[assembler::ASM_TOKEN::SYMBOL_TOKEN].match(token).hasMatch())
		{
			decoded.push_back(assembler::ASM_TOKEN::SYMBOL_TOKEN);
		}
		else
		{
			std::cerr << "Error on line " << line_index << " : invalid token " << token.toStdString() << std::endl;
			decoded.push_back(assembler::ASM_TOKEN::INVALID_TOKEN);
		}
	}

	return decoded;
}

static bool handle_segment_definition(uint32_t line_index, QStringList tokens)
{
	if (tokens.at(0).compare(assembler::KEYWORD_TEXT) == 0)
	{
		_fsm = assembler::ASM_FSM_STATE::WAIT_INSTRUCTION;

		return true;
	}
	else if (tokens.at(0).compare(assembler::KEYWORD_DATA) == 0)
	{
		_fsm = assembler::ASM_FSM_STATE::WAIT_DECLARATION;

		return true;
	}

	std::cerr << "Error on line  " << line_index << " : invalid segment name " << tokens.at(0).toStdString() << std::endl;
	return false;
}

static int64_t parse_immediate(QString valueString, bool* ok)
{
	if (valueString.endsWith("h", Qt::CaseInsensitive))
	{
		valueString.chop(1);
		return valueString.toLongLong(ok, 16);
	}

	return valueString.toLongLong(ok, 10);
}

static QVariantList parse_array(QString valueString, bool* ok)
{
	QVariantList values;
	*ok = false;

	if (!valueString.startsWith('[') || !valueString.endsWith(']'))
		return {};

	valueString = valueString.mid(1, valueString.size() - 2);

	for (const QString& token : valueString.split(','))
	{
		bool conversionOk;
		int64_t value = parse_immediate(token, &conversionOk);

		if (!conversionOk)
			return {};

		values.append(QVariant::fromValue(value));
	}

	*ok = true;
	return values;
}

static bool declare_scalar(uint32_t line_index, QStringList tokens)
{
	if (tokens.at(1).compare(assembler::KEYWORD_BYTE) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];
		QString valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT8_MIN || value > UINT8_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString.toStdString() << " cannot be stored in a byte" << std::endl;
			return false;
		}

		uint8_t wrapped_value = static_cast<uint8_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::BYTE, QVariant(wrapped_value), 0xffffffff});
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_WORD) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];
		QString valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT16_MIN || value > UINT16_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString.toStdString() << " cannot be stored in a word" << std::endl;
			return false;
		}

		uint16_t wrapped_value = static_cast<uint16_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::WORD, QVariant(wrapped_value), 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_LONG) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];
		QString valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT32_MIN || value > UINT32_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString.toStdString() << " cannot be stored in a long" << std::endl;
			return false;
		}

		uint32_t wrapped_value = static_cast<uint32_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::LONG, QVariant(wrapped_value), 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_STRING) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];
		QString valueString = tokens.at(2);

		if (valueString.size() < 2 ||
			!((valueString.startsWith('"') && valueString.endsWith('"')) ||
				(valueString.startsWith('\'') && valueString.endsWith('\''))))
		{
			std::cerr << "Error on line " << line_index << " : invalid string literal" << std::endl;
			return false;
		}

		valueString = valueString.mid(1, valueString.size() - 2);

		valueString.replace("\\n", "\n");
		valueString.replace("\\r", "\r");
		valueString.replace("\\t", "\t");

		QByteArray wrapped_value = valueString.toUtf8();
		wrapped_value.append('\0');

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::STRING, QVariant(wrapped_value), 0xffffffff });
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid data type " << tokens.at(1).toStdString() << std::endl;
	}

	return true;
}

static bool declare_array(uint32_t line_index, QStringList tokens)
{
	if (tokens.at(1).compare(assembler::KEYWORD_BYTE) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];

		bool ok;
		QVariantList values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2).toStdString() << " cannot be stored in a byte array" << std::endl;
			return false;
		}
		_mArrays.push_back({symbol, assembler::ASM_SCALAR_TYPE::BYTE, values, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_WORD) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];

		bool ok;
		QVariantList values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2).toStdString() << " cannot be stored in a word array" << std::endl;
			return false;
		}
		_mArrays.push_back({ symbol, assembler::ASM_SCALAR_TYPE::WORD, values, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_LONG) == 0)
	{
		QString symbol = tokens.at(0).split(".")[1];

		bool ok;
		QVariantList values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2).toStdString() << " cannot be stored in a long array" << std::endl;
			return false;
		}
		_mArrays.push_back({ symbol, assembler::ASM_SCALAR_TYPE::LONG, values, 0xffffffff });
	}

	return true;
}

static bool declare_file(uint32_t line_index, QStringList tokens)
{
	QString symbol = tokens.at(0).split(".")[1];

	QRegularExpression reFile(R"(^\[file:///(.+)\]$)");
	QRegularExpressionMatch match = reFile.match(tokens.at(1));

	if (!match.hasMatch())
	{
		std::cerr << "Error on line " << line_index << " : invalid file declaration" << std::endl;
		return false;
	}

	QString path = match.captured(1);

	QFile file(path);

	if (!file.open(QIODevice::ReadOnly))
	{
		std::cerr << "Error on line " << line_index << " : cannot open file " << path.toStdString() << " : " << file.errorString().toStdString() << std::endl;
		return false;
	}

	QByteArray content = file.readAll();

	if (file.error() != QFileDevice::NoError)
	{
		std::cerr << "Error on line " << line_index << " : cannot read file " << path.toStdString() << " : " << file.errorString().toStdString() << std::endl;
		return false;
	}

	size_t size = static_cast<size_t>(content.size());
	uint8_t* raw_bytes = new uint8_t[size];

	if (size > 0)
		memcpy(raw_bytes, content.constData(), size);

	_mFiles.push_back({ symbol, size, raw_bytes, 0xffffffff });

	return true;
}

static void declare_label(uint32_t line_index, QStringList tokens)
{
	_mLabels.push_back({tokens.at(0).split(":")[0], line_index, 0xffffffff });
}

static int64_t parse_register(QString valueString, bool* ok)
{
	if (valueString.compare("ra") == 0)
	{
		*ok = true;
		return 64;
	}

	QRegularExpression re(R"(^([lg])([0-9]|[12][0-9]|3[01])$)");
	QRegularExpressionMatch match = re.match(valueString);

	if (!match.hasMatch())
	{
		*ok = false;
		return false;
	}

	QChar valueCharReg = match.captured(1).at(0);
	int64_t reg_index = match.captured(2).toInt(ok);
	int64_t reg_type = (valueCharReg == 'g') ? 1 : 0;

	if (ok && reg_index < 32 && valueCharReg == 'g')
	{
		reg_type = 1;
	}
	else if (ok && reg_index < 32 && valueCharReg == "l")
	{
		reg_type = 0;
	}
	else
	{
		*ok = false;
		return 0;
	}

	*ok = true;
	return 32 * reg_type + reg_index;
}

static bool add_instruction(uint32_t line_index, QStringList tokens, QList<assembler::ASM_TOKEN> decoded_tokens, assembler::ASM_SYMBOL_T accepted_symbol_op1, assembler::ASM_SYMBOL_T accepted_symbol_op2, assembler::ASM_SYMBOL_T accepted_symbol_op3)
{
	assembler::asm_symbolic_instr_t instruction;

	int opcode = _opcodes.indexOf(tokens.at(0));
	if (opcode < 0)
	{
		std::cerr << "Error on line " << line_index << " : invalid opcode " << tokens.at(9).toStdString() << std::endl;
		return false;
	}
	
	instruction.opcode = static_cast<ecpu_opcode_t>(opcode);
	if (decoded_tokens.at(1) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op1 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op1_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op1 = QVariant(parse_immediate(tokens.at(1), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(1).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(1) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op1 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op1_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op1 = QVariant(parse_register(tokens.at(1), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(1).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(1) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op1_symbol = accepted_symbol_op1;
		instruction.op1 = QVariant(tokens.at(1));
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(1).toStdString() << "]" << std::endl;
		return false;
	}

	if (decoded_tokens.at(2) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op2 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op2_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op2 = QVariant(parse_immediate(tokens.at(2), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(2).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(2) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op2 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op2_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op2 = QVariant(parse_register(tokens.at(2), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(2).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(2) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op2_symbol = accepted_symbol_op2;
		instruction.op2 = QVariant(tokens.at(2));
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(2).toStdString() << "]" << std::endl;
		return false;
	}

	if (decoded_tokens.at(3) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op3 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op3_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op3 = QVariant(parse_immediate(tokens.at(3), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(3).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(3) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op3 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op3_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op3 = QVariant(parse_register(tokens.at(3), &ok));

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(3).toStdString() << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(3) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op3_symbol = accepted_symbol_op3;
		instruction.op3 = QVariant(tokens.at(3));
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(3).toStdString() << "]" << std::endl;
		return false;
	}

	_mInstructions.push_back(instruction);
	return true;
}

void assembler::init()
{
	for (uint8_t opcode = 0; opcode < OPCODE_SIZE; opcode++)
	{
		_opcodes.push_back(QString(cpu_opcode_to_name(static_cast<ecpu_opcode_t>(opcode))).toLower());
	}

	_fsm = assembler::WAIT_SEGMENT;
}


assembler::ASM_ERR assembler::submit_line(uint32_t line_index, QString& text_line)
{
	QString line(text_line);

	if (!line.endsWith("\n"))
	{
		std::cerr << "Error on line " << line_index << " : missing \'\\n\' at the end of line" << std::endl;

		return assembler::ASM_ERR::ASM_ERR_MISSING_NEWLINE;
	}

	line.chop(1);

	if (line.endsWith('\r'))
		line.chop(1);

	QStringList tokens = line.split(
		QRegularExpression(R"([ \t]+(?=(?:[^"']|"[^"]*"|'[^']*')*$))"),
		Qt::SkipEmptyParts);

	tokens.append("\n");

	QList<assembler::ASM_TOKEN> decoded_tokens = decode_token(line_index, tokens);

	if (decoded_tokens.contains(assembler::ASM_TOKEN::INVALID_TOKEN))
	{
		return assembler::ASM_ERR::ASM_ERR_INVALID_TOKEN;
	}

	if (decoded_tokens.size() == 1 && decoded_tokens.at(0) == assembler::ASM_TOKEN::NEWLINE_TOKEN)
	{
		return assembler::ASM_ERR::ASM_ERR_NOERROR;
	}

	if (!_tokenSequenceValidator.values().contains(decoded_tokens))
	{
		std::cerr << "Error on line " << line_index << " : " << line.trimmed().toStdString() << " is not a valid token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
		return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
	}
	
	switch (_fsm)
	{
	case assembler::ASM_FSM_STATE::WAIT_SEGMENT:
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION] == decoded_tokens)
		{
			if (!handle_segment_definition(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
			}
		}
		else
		{
			std::cerr << "Error on line " << line_index << " : must define segment name before " << sequence_to_string({ decoded_tokens[0] }).toLower().toStdString() << " token" << std::endl;
			return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
		}
		break;
	case assembler::ASM_FSM_STATE::WAIT_DECLARATION:
	{
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::SCALAR_DECLARATION] == decoded_tokens)
		{
			if (!declare_scalar(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
			}
		}
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::ARRAY_DECLARATION] == decoded_tokens)
		{
			if (!declare_array(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
			}
		}
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::FILE_DECLARATION] == decoded_tokens)
		{
			if (!declare_file(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
			}
		}
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION] == decoded_tokens)
		{
			if (!handle_segment_definition(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN;
			}
		}
		break;
	}
	case assembler::ASM_FSM_STATE::WAIT_INSTRUCTION:
	{
		if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::LABEL_DEFINITION] == decoded_tokens)
		{
			declare_label(_mInstructions.size(), tokens);
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::ERR_NOP_RET_TST_RST] == decoded_tokens)
		{
			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			tokens.push_back("0");
			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::JMPIM_JALIM_SYS_INT] == decoded_tokens)
		{
			if (!QStringList({ "jmp", "jal", "sys", "int" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::JMPSYM_JALSYM] == decoded_tokens)
		{
			if (!QStringList({ "jmp", "jal" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::LABEL_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::PSH_POP_MFR] == decoded_tokens)
		{
			if (!QStringList({ "psh", "pop", "mfr" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::LIM_MAL] == decoded_tokens)
		{
			if (!QStringList({ "lim", "mal" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::LIM_SYMBOL] == decoded_tokens)
		{
			if (!QStringList({ "lim" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::DATA_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::MOV_NOT_STORE_LOAD] == decoded_tokens)
		{
			if (!QStringList({ "mov", "not", "sby", "lby", "swd", "lwd", "sln", "lln" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::CONDJUMP_IMMEDIATE] == decoded_tokens)
		{
			if (!QStringList({ "jlt", "jgt", "jeq", "jne"}).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::CONDJUMP_SYMBOL] == decoded_tokens)
		{
			if (!QStringList({ "jlt", "jgt", "jeq", "jne" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::LABEL_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else if (_tokenSequenceValidator[assembler::ASM_USER_OPERATION::ALU_OPERATION] == decoded_tokens)
		{
			if (!QStringList({ "sum", "sub", "mul", "div", "orr", "xor", "nor", "and", "nnd" }).contains(tokens.at(0)))
			{
				std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0).toStdString() << " for token sequence [" << sequence_to_string(decoded_tokens).toLower().toStdString() << "]" << std::endl;
				return assembler::ASM_ERR::ASM_ERR_OPCODE;
			}

			tokens.removeLast();
			decoded_tokens.removeLast();

			bool ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_OPCODE;
		}
		else
		{
			std::cerr << "Internal SW Error on parsing " << line_index << " : " << line.trimmed().toStdString() << std::endl;
			return assembler::ASM_ERR_INTERNAL;
		}
		break;
	}
	default:
		std::cerr << "Internal SW Error on parsing " << line_index << " : " << line.trimmed().toStdString() << std::endl;
		return assembler::ASM_ERR::ASM_ERR_INTERNAL;
	}

	return assembler::ASM_ERR::ASM_ERR_NOERROR;
}

assembler::ASM_ERR assembler::resolve_symbols()
{
	_data_size = 0;

	for (uint32_t i = 0; i < _mScalars.size(); i++)
	{
		_mScalars[i].resolved_address = DATA() + _data_size;

		if (_mScalars[i].type == assembler::ASM_SCALAR_TYPE::BYTE)
		{
			_data_size += 1;
		}
		else if (_mScalars[i].type == assembler::ASM_SCALAR_TYPE::WORD)
		{
			_data_size += 2;
		}
		else if (_mScalars[i].type == assembler::ASM_SCALAR_TYPE::LONG)
		{
			_data_size += 4;
		}
		else if (_mScalars[i].type == assembler::ASM_SCALAR_TYPE::STRING)
		{
			QVariant value = _mScalars[i].value;
			QString valueWrapped = value.value<QString>();
			_data_size += valueWrapped.size() + 1; // NULL terminator must be included
		}
		else
		{
			std::cerr << "Invalid data type for symbol " << _mScalars[i].symbol.toStdString() << std::endl;

			return ASM_ERR_INVALID_TOKEN;
		}
	}

	for (uint32_t i = 0; i < _mArrays.size(); i++)
	{
		_mArrays[i].resolved_address = DATA() + _data_size;

		if (_mArrays[i].type == assembler::ASM_SCALAR_TYPE::BYTE)
		{
			_data_size += _mArrays[i].values.size();
		}
		else if (_mArrays[i].type == assembler::ASM_SCALAR_TYPE::WORD)
		{
			_data_size += 2 * _mArrays[i].values.size();
		}
		else if (_mArrays[i].type == assembler::ASM_SCALAR_TYPE::LONG)
		{
			_data_size += 4 * _mArrays[i].values.size();
		}
		else
		{
			std::cerr << "Invalid data type for symbol " << _mArrays[i].symbol.toStdString() << std::endl;

			return ASM_ERR_INVALID_TOKEN;
		}
	}

	for (uint32_t i = 0; i < _mFiles.size(); i++)
	{
		_mFiles[i].resolved_address = DATA() + _data_size;
		_data_size += _mFiles[i].size;
	}

	for (uint32_t i = 0; i < _mLabels.size(); i++)
	{
		_mLabels[i].resolved_address = TEXT() + _mLabels[i].line_index * sizeof(ecpu_instr_t);
	}

	return ASM_ERR_NOERROR;
}

static ecpu_operand_t resolve_operand(assembler::ASM_SYMBOL_T symbol_type, QVariant operand, bool* ok)
{
	ecpu_operand_t bin_op;
	bin_op.Val = 0x00;

	switch (symbol_type)
	{
	case assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE:
		bin_op.Val = static_cast<uint32_t>(operand.value<int64_t>() & 0xffffffff);
		*ok = true;
		return bin_op;
	case assembler::ASM_SYMBOL_T::SYMBOL_REGISTER:
	{
		int64_t wrapped = operand.value<int64_t>();
		if (wrapped == 64)
		{
			bin_op.Reg.reg_ra = 1;
			*ok = true;
			return bin_op;
		}
		else if (wrapped < 64 && wrapped >= 32)
		{
			bin_op.Reg.reg_type = 1;
			bin_op.Reg.reg_number = static_cast<uint32_t>(wrapped - 32);
			*ok = true;
			return bin_op;
		}
		else if (wrapped < 32)
		{
			bin_op.Reg.reg_type = 0;
			bin_op.Reg.reg_number = static_cast<uint32_t>(wrapped);
			*ok = true;
			return bin_op;
		}
		break;
	}
	case assembler::ASM_SYMBOL_T::LABEL_SYMBOL:
	{
		QString symbolToFind = operand.value<QString>();
		for (int i = 0; i < _mLabels.count(); i++)
		{
			if (_mLabels[i].symbol.compare(symbolToFind) == 0)
			{
				bin_op.Val = _mLabels[i].resolved_address;
				*ok = true;
				return bin_op;
			}
		}
		break;
	}
	case assembler::ASM_SYMBOL_T::DATA_SYMBOL:
	{
		QString symbolToFind = operand.value<QString>();
		for (int i = 0; i < _mScalars.count(); i++)
		{
			if (_mScalars[i].symbol.compare(symbolToFind) == 0)
			{
				bin_op.Val = _mScalars[i].resolved_address;
				*ok = true;
				return bin_op;
			}
		}

		for (int i = 0; i < _mArrays.count(); i++)
		{
			if (_mArrays[i].symbol.compare(symbolToFind) == 0)
			{
				bin_op.Val = _mArrays[i].resolved_address;
				*ok = true;
				return bin_op;
			}
		}

		for (int i = 0; i < _mFiles.count(); i++)
		{
			if (_mFiles[i].symbol.compare(symbolToFind) == 0)
			{
				bin_op.Val = _mFiles[i].resolved_address;
				*ok = true;
				return bin_op;
			}
		}
		break;
	}
	}

	*ok = false;
	return bin_op;
}

assembler::ASM_ERR assembler::build_elf(uint32_t stack_size)
{
	size_t text_size = 0;
	for (int i = 0; i < _mInstructions.size(); i++)
	{
		asm_symbolic_instr_t sym_instr = _mInstructions.at(i);
		ecpu_instr_t bin_instr;

		bool ok = false;
		bin_instr.opcode = sym_instr.opcode;
		bin_instr.op1 = resolve_operand(sym_instr.op1_symbol, sym_instr.op1, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode).toStdString() << " : " << sym_instr.op1.value<QString>().toStdString() << std::endl;
			return ASM_ERR_INVALD_OPERAND;
		}

		bin_instr.op2 = resolve_operand(sym_instr.op2_symbol, sym_instr.op2, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode).toStdString() << " : " << sym_instr.op2.value<QString>().toStdString() << std::endl;
			return ASM_ERR_INVALD_OPERAND;
		}

		bin_instr.op3 = resolve_operand(sym_instr.op3_symbol, sym_instr.op3, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode).toStdString() << " : " << sym_instr.op3.value<QString>().toStdString() << std::endl;
			return ASM_ERR_INVALD_OPERAND;
		}

		_program.append(bin_instr);
	}

	text_size = _program.size() * sizeof(ecpu_instr_t);

	if (text_size >= DATA())
	{
		std::cerr << "Text file too long: " << static_cast<float>(text_size) / 1024.f << " KiB exceeds " << DATA() / 1024 << " KiB available for text";
		return ASM_ERR_TEXT_OVERFLOW;
	}
	else
	{
		std::cout << "Text uses " << static_cast<float>(text_size) / 1024.f << " KiB (" << 100.f * static_cast<float>(text_size) / static_cast<float>(DATA()) << "% of " << DATA()/1024 << "KiB text memory)" << std::endl;
	}

	if (_data_size + DATA() >= VMEM())
	{
		std::cerr << "Data overflow: " << static_cast<float>(_data_size) / 1024.f << " KiB exceeds " << (VMEM() - DATA()) / 1024 << " KiB available for data";
		return ASM_ERR_DATA_OVERFLOW;
	}
	else
	{
		std::cout << "Data uses " << static_cast<float>(_data_size) / 1024.f << " KiB (" << 100.f * static_cast<float>(_data_size) / static_cast<float>(VMEM() - DATA()) << "% of " << (VMEM()-DATA()) / 1024 << "KiB data memory)" << std::endl;
	}

	if (_data_size + stack_size + DATA() > VMEM())
	{
		std::cerr << "Stack overflow: " << static_cast<float>(_data_size + stack_size) / 1024.f << " KiB exceeds " << (VMEM() - DATA() - _data_size) / 1024 << " KiB available for stack";
		return ASM_ERR_STACK_OVERFLOW;
	}
	else
	{
		std::cout << "Stack uses " << static_cast<float>(stack_size) / 1024.f << " KiB (" << 100.f * static_cast<float>(stack_size) / static_cast<float>(VMEM() - DATA() - _data_size) << "% of " << (VMEM() - DATA() - _data_size) / 1024 << "KiB data memory available for stack)" << std::endl;
	}

	std::cout << "Remaining " << (VMEM() - DATA() - _data_size - stack_size) / 1024 << " KiB for heap" << std::endl;

	ecpu_instr_t* text_bin = new ecpu_instr_t[text_size];
	std::copy(_program.cbegin(), _program.cend(), text_bin);

	_elf.text = reinterpret_cast<uint8_t*>(text_bin);
	_elf.data = new uint8_t[_data_size];
	_elf.data_size = _data_size;

	for (auto& scalar : _mScalars)
	{
		uint32_t offset = scalar.resolved_address - DATA();

		switch (scalar.type)
		{
		case ASM_SCALAR_TYPE::BYTE:
		{
			uint8_t value = scalar.value.value<uint8_t>();
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::WORD:
		{
			uint16_t value = scalar.value.value<uint16_t>();
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::LONG:
		{
			uint32_t value = scalar.value.value<uint32_t>();
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::STRING:
		{
			QByteArray value = scalar.value.toByteArray();
			memcpy(&_elf.data[offset], value.constData(), value.size());
			break;
		}
		}
	}
	
	for (auto& array : _mArrays)
	{
		uint32_t offset = array.resolved_address - DATA();

		for (const QVariant& element : array.values)
		{
			switch (array.type)
			{
			case ASM_SCALAR_TYPE::BYTE:
			{
				uint8_t value = static_cast<uint8_t>(element.toLongLong());
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			case ASM_SCALAR_TYPE::WORD:
			{
				uint16_t value = static_cast<uint16_t>(element.toLongLong());
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			case ASM_SCALAR_TYPE::LONG:
			{
				uint32_t value = static_cast<uint32_t>(element.toLongLong());
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			}
		}
	}

	for (auto& file : _mFiles)
	{
		uint32_t offset = file.resolved_address - DATA();

		if (file.size > 0 && file.raw_bytes)
		{
			memcpy(&_elf.data[offset], file.raw_bytes, file.size);
			delete[] file.raw_bytes;
			file.raw_bytes = nullptr;
		}
	}
	
	_elf.stack_size = stack_size;
	_elf.elf_size = text_size + _elf.data_size;
	return ASM_ERR_NOERROR;
}

bool assembler::write_elf(QString path)
{
	QSaveFile file(path);

	if (!file.open(QIODevice::WriteOnly))
	{
		std::cerr << "Cannot open output file: "
			<< file.errorString().toStdString() << std::endl;
		return false;
	}

	uint32_t text_size = _elf.elf_size - _elf.data_size;

	if (file.write(reinterpret_cast<const char*>(&_elf.elf_size), sizeof(uint32_t)) != sizeof(uint32_t) ||
		file.write(reinterpret_cast<const char*>(&_elf.data_size), sizeof(uint32_t)) != sizeof(uint32_t) ||
		file.write(reinterpret_cast<const char*>(&_elf.stack_size), sizeof(uint32_t)) != sizeof(uint32_t))
	{
		std::cerr << "Error writing EELF header" << std::endl;
		return false;
	}

	if (file.write(reinterpret_cast<const char*>(_elf.text), text_size) != text_size)
	{
		std::cerr << "Error writing TEXT segment" << std::endl;
		return false;
	}

	if (file.write(reinterpret_cast<const char*>(_elf.data), _elf.data_size) != _elf.data_size)
	{
		std::cerr << "Error writing DATA segment" << std::endl;
		return false;
	}

	if (!file.commit())
	{
		std::cerr << "Cannot save EELF file: "
			<< file.errorString().toStdString() << std::endl;
		return false;
	}

	std::cout << "Successfully write EELF file " << path.toStdString()
		<< " (" << _elf.elf_size + 3 * sizeof(uint32_t)
		<< " bytes)" << std::endl;

	return true;
}