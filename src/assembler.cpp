#include "assembler.h"
#include "cpu.h"
#include "mem.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <initializer_list>
#include <map>
#include <random>
#include <regex>
#include <sstream>
#include <system_error>

namespace {
namespace fs = std::filesystem;
using Strings = std::vector<std::string>;

template<class T>
int index_of(const std::vector<T>& items, const T& value)
{
    const auto it = std::find(items.begin(), items.end(), value);
    return it == items.end() ? -1 : static_cast<int>(it - items.begin());
}

bool one_of(const std::string& value, std::initializer_list<const char*> names)
{
    return std::find(names.begin(), names.end(), value) != names.end();
}

std::string lower(std::string text)
{
    for (auto& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trimmed(const std::string& s)
{
    const char* whitespace = " \t\r\n\v\f";
    const auto start = s.find_first_not_of(whitespace);
    return start == std::string::npos ? "" : s.substr(start, s.find_last_not_of(whitespace) - start + 1);
}

std::string hex_number(std::uint64_t value, int width = 8)
{
    std::ostringstream stream;
    stream << std::uppercase << std::hex << std::setw(width) << std::setfill('0') << value;
    return stream.str();
}

template<class T>
T parse_number(const std::string& s, bool* ok, int base)
{
    T result{};
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, result, base);
    *ok = parsed.ec == std::errc{} && parsed.ptr == end;
    return *ok ? result : T{};
}

Strings split(const std::string& s, char delimiter)
{
    Strings parts;
    std::istringstream input(s);
    for (std::string part; std::getline(input, part, delimiter); )
        parts.push_back(part);
    return parts;
}

void replace_all(std::string& s, const std::string& from, const std::string& to)
{
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

// Original symbol offsets count UTF-16 code units up to the NUL.
// The data writer still copies the stored UTF-8 bytes.
std::size_t string_units(const std::string& bytes)
{
    std::size_t n = 0;
    for (unsigned char c : bytes) {
        if (c == 0) break;
        if ((c & 0xC0) != 0x80) n += (c >= 0xF0 ? 2 : 1);
    }
    return n;
}

// Stage beside the destination, then replace it only after a successful close.
class OutputFile {
    fs::path target, directory, staged;
    std::ofstream output;
    std::error_code error;
public:
    explicit OutputFile(const std::string& path) : target(fs::u8path(path)) {}
    ~OutputFile()
    {
        if (output.is_open()) output.close();
        if (!directory.empty()) {
            std::error_code ignored;
            fs::remove(staged, ignored);
            fs::remove(directory, ignored);
        }
    }

    bool open()
    {
        if (target.filename().empty() || fs::is_directory(target, error)) {
            error = std::make_error_code(std::errc::is_a_directory);
            return false;
        }
        std::random_device random;
        for (int attempt = 0; attempt < 16; ++attempt) {
            auto tmp = target.parent_path() / (".emcu-asm-" + std::to_string(random()));
            if (fs::create_directory(tmp, error)) {
                directory = tmp;
                staged = tmp / "output";
                output.open(staged, std::ios::binary);
                if (!output) error = std::error_code(errno, std::generic_category());
                return output.is_open();
            }
            if (error) return false;
        }
        error = std::make_error_code(std::errc::file_exists);
        return false;
    }

    std::size_t write(const char* data, std::size_t size)
    {
        output.write(data, static_cast<std::streamsize>(size));
        return output ? size : 0;
    }

    bool commit()
    {
        output.close();
        if (!output) {
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
        fs::rename(staged, target, error);
        return !error;
    }

    std::string errorString() const { return error.message(); }
};
} // namespace


static std::vector<std::string> _opcodes =
{
	"err",
	"nop",
	"sum",
	"sub",
	"mul",
	"div",
	"mov",
	"jmp",
	"jlt",
	"jeq",
	"jne",
	"jgt",
	"jal",
	"nor",
	"orr",
	"and",
	"not",
	"xor",
	"nnd",
	"lim",
	"sby",
	"lby",
	"swd",
	"lwd",
	"sln",
	"lln",
	"sys",
	"int",
	"ret",
	"tst",
	"rst",
	"psh",
	"pop",
	"jrg",
	"shl",
	"shr"
};

static const std::map<assembler::ASM_TOKEN, std::regex> _tokenValidator =
{
	{assembler::ASM_TOKEN::LABEL_TOKEN, std::regex(R"(^[a-zA-Z_][a-zA-Z0-9_]*:$)")},
	{assembler::ASM_TOKEN::SEGMENT_TOKEN, std::regex(R"(^\.[a-zA-Z]+:$)")},
	{assembler::ASM_TOKEN::DECLARATION_TOKEN, std::regex(R"(^\.[a-zA-Z]+[0-9]*$)")},
	{assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN, std::regex(R"(^(?:-?[0-9]+|[0-9a-fA-F]+h|"[^"]*"|'[^']*'|IVT\((?:[0-9]+|[0-9a-fA-F]+h)\))$)")},
	{assembler::ASM_TOKEN::REGISTER_TOKEN, std::regex(R"(^(?:ra|fp|[lg](?:[0-9]|[12][0-9]|3[01]))$)")},
	{assembler::ASM_TOKEN::NEWLINE_TOKEN, std::regex(R"(\r?\n)")},
	{assembler::ASM_TOKEN::DATATYPE_TOKEN, std::regex(R"(^(?:byte|word|long|string)$)")},
	{assembler::ASM_TOKEN::ARRAY_TOKEN, std::regex(R"(^\[(?:(?:-?[0-9]+|[0-9a-fA-F]+h)(?:,(?:-?[0-9]+|[0-9a-fA-F]+h))*|[1-9][0-9]*:(?:-?[0-9]+|[0-9a-fA-F]+h))\]$)")},
	{assembler::ASM_TOKEN::FILE_TOKEN, std::regex(R"(^\[file:///(.+)\]$)")},
	{assembler::ASM_TOKEN::SYMBOL_TOKEN, std::regex(R"(^[a-zA-Z_][a-zA-Z0-9_]*$)")},
	{assembler::ASM_TOKEN::COMMENT_TOKEN,  std::regex(R"(//.*$)")}
};

static const std::map<assembler::ASM_USER_OPERATION, std::vector<assembler::ASM_TOKEN>> _tokenSequenceValidator =
{
	{assembler::ASM_USER_OPERATION::LABEL_DEFINITION,
		{assembler::ASM_TOKEN::LABEL_TOKEN,
		assembler::ASM_TOKEN::NEWLINE_TOKEN}
	},
	{assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION,
		{assembler::ASM_TOKEN::SEGMENT_TOKEN,
		assembler::ASM_TOKEN::SYMBOL_TOKEN,
		assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN,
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
	{assembler::ASM_USER_OPERATION::JMPREG,
		{assembler::ASM_TOKEN::OPCODE_TOKEN,
		assembler::ASM_TOKEN::REGISTER_TOKEN,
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

static std::vector<assembler::asm_scalar_def_t> _mScalars;
static std::vector<assembler::asm_array_def_t> _mArrays;
static std::vector<assembler::asm_file_def_t> _mFiles;
static std::vector<assembler::asm_label_def_t> _mLabels;
static std::vector<assembler::asm_symbolic_instr_t> _mInstructions;
static uint32_t _text_base = 0;
static uint32_t _data_base = 0;
static bool _haveData = false;
static bool _haveText = false;
static std::vector<ecpu_instr_t> _program;
static emem_elf_hdr_t _elf{};
static size_t _data_size = 0;

static assembler::ASM_FSM_STATE _fsm  = assembler::WAIT_SEGMENT;

static std::string sequence_to_string(const std::vector<assembler::ASM_TOKEN>& token_sequence)
{
	Strings tokens;

	for (assembler::ASM_TOKEN token : token_sequence)
	{
		switch (token)
		{
		case assembler::ASM_TOKEN::LABEL_TOKEN:           tokens.push_back("LABEL"); break;
		case assembler::ASM_TOKEN::SEGMENT_TOKEN:         tokens.push_back("SEGMENT"); break;
		case assembler::ASM_TOKEN::DECLARATION_TOKEN:     tokens.push_back("DECLARATION"); break;
		case assembler::ASM_TOKEN::DATATYPE_TOKEN:        tokens.push_back("DATATYPE"); break;
		case assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN: tokens.push_back("IMMEDIATE"); break;
		case assembler::ASM_TOKEN::ARRAY_TOKEN:           tokens.push_back("ARRAY"); break;
		case assembler::ASM_TOKEN::FILE_TOKEN:            tokens.push_back("FILE"); break;
		case assembler::ASM_TOKEN::OPCODE_TOKEN:          tokens.push_back("OPCODE"); break;
		case assembler::ASM_TOKEN::REGISTER_TOKEN:        tokens.push_back("REGISTER"); break;
		case assembler::ASM_TOKEN::SYMBOL_TOKEN:          tokens.push_back("SYMBOL"); break;
		case assembler::ASM_TOKEN::NEWLINE_TOKEN:         tokens.push_back("NEWLINE"); break;
		case assembler::ASM_TOKEN::COMMENT_TOKEN:	      tokens.push_back("COMMENT"); break;
		default:                                          tokens.push_back("UNKNOWN"); break;
		}
	}

	std::string result;
    for (const auto& token : tokens) {
        if (!result.empty()) result += ' ';
        result += token;
    }
    return result;
}

static std::vector<assembler::ASM_TOKEN> decode_token(uint32_t line_index, Strings& tokens)
{
	std::vector<assembler::ASM_TOKEN> decoded;
	size_t n_tokens = tokens.size();

	for (size_t i = 0; i < n_tokens; i++)
	{
		std::string token = tokens.at(i);
		if (index_of(_opcodes, token) >= 0)
		{
			decoded.push_back(assembler::ASM_TOKEN::OPCODE_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::LABEL_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::LABEL_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::SEGMENT_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::SEGMENT_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::DECLARATION_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::DECLARATION_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::REGISTER_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::REGISTER_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::NEWLINE_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::NEWLINE_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::DATATYPE_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::DATATYPE_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::ARRAY_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::ARRAY_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::FILE_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::FILE_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::SYMBOL_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::SYMBOL_TOKEN);
		}
		else if (std::regex_search(token, _tokenValidator.at(assembler::ASM_TOKEN::COMMENT_TOKEN)))
		{
			decoded.push_back(assembler::ASM_TOKEN::COMMENT_TOKEN);
			return decoded;
		}
		else
		{
			std::cerr << "Error on line " << line_index << " : invalid token " << token << std::endl;
			decoded.push_back(assembler::ASM_TOKEN::INVALID_TOKEN);
		}
	}
	
	return decoded;
}

static int64_t parse_immediate(std::string valueString, bool* ok)
{
	static const std::regex asciiRegex(R"(^'[\x20-\x7E]'$)");
	static const std::regex ivtRegex(R"(^IVT\(([0-9]+|[0-9a-fA-F]+h)\)$)");

	if (std::regex_search(valueString, asciiRegex))
	{
		*ok = true;
		return valueString.at(1);
	}

	std::smatch matchIvt;
	if (std::regex_search(valueString, matchIvt, ivtRegex))
	{
		std::string n = matchIvt[1].str();

		const bool hex = !n.empty() && n.back() == 'h';

		if (hex)
			n.pop_back();

		const uint32_t index = parse_number<uint32_t>(n, ok, hex ? 16 : 10);
		const uint32_t address = MEM_ADDR_IVT_BASE + index * 4;

		if (!ok || index > 255)
		{
			return 0;
		}
		else
		{
			return address;
		}
	}

	if (!valueString.empty() && (valueString.back() == 'h' || valueString.back() == 'H'))
	{
		valueString.pop_back();
		return parse_number<int64_t>(valueString, ok, 16);
	}

	return parse_number<int64_t>(valueString, ok, 10);
}


static bool handle_segment_definition(uint32_t line_index, Strings tokens)
{
	std::string segmentName = tokens.at(0);
	segmentName = segmentName.substr(1, segmentName.size() - 2);
	std::string keyword_base = tokens.at(1);

	if (keyword_base.compare(assembler::KEYWORD_BASE) != 0)
	{
		std::cerr << "Error on line " << line_index << " : wrong syntax " << keyword_base << std::endl;
		return false;
	}
	std::string base = tokens.at(2);

	bool ok;
	int64_t baseValue = parse_immediate(base, &ok);
	/** Questi check li metto ma già la regex iniziale li escluderebbe **/
	if (!ok)
	{
		std::cerr << "Error on line " << line_index << " : cannot parse base value " << base << std::endl;
		return false;
	}
	if (baseValue < 0 || baseValue > UINT32_MAX)
	{
		std::cerr << "Error on line " << line_index << " : invalid base value " << base << std::endl;
		return false;
	}
	uint32_t iBaseValue = static_cast<uint32_t>(baseValue);

	if (segmentName.compare(assembler::KEYWORD_TEXT) == 0)
	{
		if (_haveText)
		{
			std::cerr << "Error on line  " << line_index << " : already defined segment text" << std::endl;
			return false;
		}
		_haveText = true;
		_text_base = iBaseValue;
		_fsm = assembler::ASM_FSM_STATE::WAIT_INSTRUCTION;

		return true;
	}
	else if (segmentName.compare(assembler::KEYWORD_DATA) == 0)
	{
		if (_haveData)
		{
			std::cerr << "Error on line  " << line_index << " : already defined segment data" << std::endl;
			return false;
		}
		_haveData = true;
		_data_base = iBaseValue;
		_fsm = assembler::ASM_FSM_STATE::WAIT_DECLARATION;

		return true;
	}

	std::cerr << "Error on line  " << line_index << " : wrong syntax " << segmentName << std::endl;
	return false;
}

static std::vector<int64_t> parse_array(std::string valueString, bool* ok)
{
	std::vector<int64_t> values;
	*ok = false;

	if (valueString.empty() || valueString.front() != '[' || valueString.back() != ']')
		return {};

	static const std::regex reList(
		R"(^\[(?:-?[0-9]+|[0-9a-fA-F]+h)(?:,(?:-?[0-9]+|[0-9a-fA-F]+h))*\]$)");

	static const std::regex reRepeat(
		R"(^\[([1-9][0-9]*):(-?[0-9]+|[0-9a-fA-F]+h)\]$)");

	if (std::regex_search(valueString, reList))
	{
		valueString = valueString.substr(1, valueString.size() - 2);

		for (const std::string& token : split(valueString, ','))
		{
			bool conversionOk;
			int64_t value = parse_immediate(token, &conversionOk);

			if (!conversionOk)
				return {};

			values.push_back(value);
		}
	}
	else if (std::regex_search(valueString, reRepeat))
	{
		valueString = valueString.substr(1, valueString.size() - 2);

		Strings sizeValue = split(valueString, ':');
		std::string size = sizeValue.at(0);
		std::string value = sizeValue.at(1);

		bool conversionOk;
		int64_t isize = parse_immediate(size, &conversionOk);
		if (!conversionOk)
			return {};

		int64_t ivalue = parse_immediate(value, &conversionOk);
		if (!conversionOk)
			return {};

		int64_t toAppend = ivalue;
		for (int64_t i = 0; i < isize; i++)
		{
			values.push_back(toAppend);
		}
	}
	else
	{
		return {};
	}

	*ok = true;
	return values;
}

static bool declare_scalar(uint32_t line_index, Strings tokens)
{
	if (tokens.at(1).compare(assembler::KEYWORD_BYTE) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);
		std::string valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT8_MIN || value > UINT8_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString << " cannot be stored in a byte" << std::endl;
			return false;
		}

		uint8_t wrapped_value = static_cast<uint8_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::BYTE, wrapped_value, 0xffffffff});
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_WORD) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);
		std::string valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT16_MIN || value > UINT16_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString << " cannot be stored in a word" << std::endl;
			return false;
		}

		uint16_t wrapped_value = static_cast<uint16_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::WORD, wrapped_value, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_LONG) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);
		std::string valueString = tokens.at(2);

		bool ok;
		int64_t value = parse_immediate(valueString, &ok);

		if (!ok || value < INT32_MIN || value > UINT32_MAX)
		{
			std::cerr << "Error on line " << line_index << " : value " << valueString << " cannot be stored in a long" << std::endl;
			return false;
		}

		uint32_t wrapped_value = static_cast<uint32_t>(value);

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::LONG, wrapped_value, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_STRING) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);
		std::string valueString = tokens.at(2);

		if (valueString.size() < 2 ||
			!((valueString.front() == '"' && valueString.back() == '"') ||
				(valueString.front() == '\'' && valueString.back() == '\'')))
		{
			std::cerr << "Error on line " << line_index << " : invalid string literal" << std::endl;
			return false;
		}

		valueString = valueString.substr(1, valueString.size() - 2);

		replace_all(valueString, "\\n", "\n");
		replace_all(valueString, "\\r", "\r");
		replace_all(valueString, "\\t", "\t");

		std::string wrapped_value = valueString;
		wrapped_value.push_back('\0');

		_mScalars.push_back({ symbol, assembler::ASM_SCALAR_TYPE::STRING, wrapped_value, 0xffffffff });
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid data type " << tokens.at(1) << std::endl;
	}

	return true;
}

static bool declare_array(uint32_t line_index, Strings tokens)
{
	if (tokens.at(1).compare(assembler::KEYWORD_BYTE) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);

		bool ok;
		std::vector<int64_t> values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2) << " cannot be stored in a byte array" << std::endl;
			return false;
		}
		_mArrays.push_back({symbol, assembler::ASM_SCALAR_TYPE::BYTE, values, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_WORD) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);

		bool ok;
		std::vector<int64_t> values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2) << " cannot be stored in a word array" << std::endl;
			return false;
		}
		_mArrays.push_back({ symbol, assembler::ASM_SCALAR_TYPE::WORD, values, 0xffffffff });
	}
	else if (tokens.at(1).compare(assembler::KEYWORD_LONG) == 0)
	{
		std::string symbol = tokens.at(0).substr(1);

		bool ok;
		std::vector<int64_t> values = parse_array(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : value " << tokens.at(2) << " cannot be stored in a long array" << std::endl;
			return false;
		}
		_mArrays.push_back({ symbol, assembler::ASM_SCALAR_TYPE::LONG, values, 0xffffffff });
	}

	return true;
}

static bool declare_file(uint32_t line_index, Strings tokens)
{
	std::string symbol = tokens.at(0).substr(1);

	std::regex reFile(R"(^\[file:///(.+)\]$)");
	std::smatch match;

	if (!std::regex_search(tokens.at(1), match, reFile))
	{
		std::cerr << "Error on line " << line_index << " : invalid file declaration" << std::endl;
		return false;
	}

	std::string path = match[1].str();

	std::ifstream file(fs::u8path(path), std::ios::binary);

	if (!file)
	{
		std::cerr << "Error on line " << line_index << " : cannot open file " << path << " : " << std::error_code(errno, std::generic_category()).message() << std::endl;
		return false;
	}

	std::string content(std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{});

	if (file.bad())
	{
		std::cerr << "Error on line " << line_index << " : cannot read file " << path << " : " << std::error_code(errno, std::generic_category()).message() << std::endl;
		return false;
	}

	size_t size = static_cast<size_t>(content.size());
	uint8_t* raw_bytes = new uint8_t[size];

	if (size > 0)
		memcpy(raw_bytes, content.data(), size);

	_mFiles.push_back({ symbol, size, raw_bytes, 0xffffffff });

	return true;
}

static void declare_label(uint32_t line_index, Strings tokens)
{
	_mLabels.push_back({tokens.at(0).substr(0, tokens.at(0).find(':')), line_index, 0xffffffff });
}

static int64_t parse_register(std::string valueString, bool* ok)
{
	if (valueString.compare("fp") == 0)
	{
		*ok = true;
		return 128;
	}

	if (valueString.compare("ra") == 0)
	{
		*ok = true;
		return 64;
	}

	static const std::regex re(R"(^([lg])([0-9]|[12][0-9]|3[01])$)");
	std::smatch match;

	if (!std::regex_search(valueString, match, re))
	{
		*ok = false;
		return false;
	}

	char valueCharReg = match[1].str().at(0);
	int64_t reg_index = parse_number<int>(match[2].str(), ok, 10);
	int64_t reg_type = (valueCharReg == 'g') ? 1 : 0;

	if (ok && reg_index < 32 && valueCharReg == 'g')
	{
		reg_type = 1;
	}
	else if (ok && reg_index < 32 && valueCharReg == 'l')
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

static bool add_instruction(uint32_t line_index, Strings tokens, std::vector<assembler::ASM_TOKEN> decoded_tokens, assembler::ASM_SYMBOL_T accepted_symbol_op1, assembler::ASM_SYMBOL_T accepted_symbol_op2, assembler::ASM_SYMBOL_T accepted_symbol_op3)
{
	assembler::asm_symbolic_instr_t instruction;

	int opcode = index_of(_opcodes, tokens.at(0));
	if (opcode < 0)
	{
		std::cerr << "Error on line " << line_index << " : invalid opcode " << tokens.at(9) << std::endl;
		return false;
	}
	
	instruction.opcode = static_cast<ecpu_opcode_t>(opcode);
	if (decoded_tokens.at(1) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op1 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op1_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op1 = parse_immediate(tokens.at(1), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(1) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(1) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op1 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op1_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op1 = parse_register(tokens.at(1), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(1) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(1) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op1_symbol = accepted_symbol_op1;
		instruction.op1 = tokens.at(1);
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(1) << "]" << std::endl;
		return false;
	}

	if (decoded_tokens.at(2) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op2 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op2_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op2 = parse_immediate(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(2) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(2) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op2 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op2_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op2 = parse_register(tokens.at(2), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(2) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(2) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op2_symbol = accepted_symbol_op2;
		instruction.op2 = tokens.at(2);
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(2) << "]" << std::endl;
		return false;
	}

	if (decoded_tokens.at(3) == assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN && accepted_symbol_op3 == assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE)
	{
		instruction.op3_symbol = assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE;

		bool ok = false;
		instruction.op3 = parse_immediate(tokens.at(3), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid immediate value " << tokens.at(3) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(3) == assembler::ASM_TOKEN::REGISTER_TOKEN && accepted_symbol_op3 == assembler::ASM_SYMBOL_T::SYMBOL_REGISTER)
	{
		instruction.op3_symbol = assembler::ASM_SYMBOL_T::SYMBOL_REGISTER;

		bool ok = false;
		instruction.op3 = parse_register(tokens.at(3), &ok);

		if (!ok)
		{
			std::cerr << "Error on line " << line_index << " : invalid register " << tokens.at(3) << std::endl;
			return false;
		}
	}
	else if (decoded_tokens.at(3) == assembler::ASM_TOKEN::SYMBOL_TOKEN)
	{
		instruction.op3_symbol = accepted_symbol_op3;
		instruction.op3 = tokens.at(3);
	}
	else
	{
		std::cerr << "Error on line " << line_index << " : invalid symbol [" << tokens.at(3) << "]" << std::endl;
		return false;
	}

	_mInstructions.push_back(instruction);
	return true;
}


assembler::ASM_ERR assembler::submit_line(uint32_t line_index, std::string& text_line)
{
	std::string line(text_line);

	if (line.empty() || line.back() != '\n')
	{
		std::cerr << "Error on line " << line_index << " : missing \'\\n\' at the end of line" << std::endl;
		
		return assembler::ASM_ERR::ASM_ERR_MISSING_NEWLINE;
	}

	line.pop_back();

	if (!line.empty() && line.back() == '\r')
		line.pop_back();

	static const std::regex separators(R"([ \t]+(?=(?:[^"']|"[^"]*"|'[^']*')*$))");
    Strings tokens;
    for (std::sregex_token_iterator it(line.begin(), line.end(), separators, -1), end; it != end; ++it)
    {
        if (it->length()) tokens.push_back(it->str());
    }

	tokens.push_back("\n");

	std::vector<assembler::ASM_TOKEN> decoded_tokens = decode_token(line_index, tokens);

	if (index_of(decoded_tokens, assembler::ASM_TOKEN::INVALID_TOKEN) >= 0)
	{
		return assembler::ASM_ERR::ASM_ERR_INVALID_TOKEN;
	}

	if (decoded_tokens.size() == 1 && decoded_tokens.at(0) == assembler::ASM_TOKEN::NEWLINE_TOKEN)
	{
		return assembler::ASM_ERR::ASM_ERR_NOERROR;
	}

	if (decoded_tokens.at(0) == assembler::ASM_TOKEN::COMMENT_TOKEN)
	{
		return assembler::ASM_ERR::ASM_ERR_NOERROR;
	}
	else
	{
		while (index_of(decoded_tokens, assembler::ASM_TOKEN::COMMENT_TOKEN) >= 0)
		{
			int indexOfComment = index_of(decoded_tokens, assembler::ASM_TOKEN::COMMENT_TOKEN);
			decoded_tokens.erase(decoded_tokens.begin() + indexOfComment);
			tokens.erase(tokens.begin() + indexOfComment);
		}
	}

	if (!std::any_of(_tokenSequenceValidator.begin(), _tokenSequenceValidator.end(),
        [&](const auto& entry) { return entry.second == decoded_tokens; }))
	{
		std::cerr << "Error on line " << line_index << " : " << trimmed(line) << " is not a valid token sequence [" << lower(sequence_to_string(decoded_tokens)) << "]" << std::endl;
		return assembler::ASM_ERR::ASM_ERR_UNEXPECTED_TOKEN_SEQUENCE;
	}
	
	bool ok = false;
	switch (_fsm)
	{
	case assembler::ASM_FSM_STATE::WAIT_SEGMENT:
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION) == decoded_tokens)
		{
			if (!handle_segment_definition(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_INVALID_SEGMENT_DEFINITION;
			}
		}
		else
		{
			std::cerr << "Error on line " << line_index << " : must define segment name before " << lower(sequence_to_string({ decoded_tokens[0] })) << " token" << std::endl;
			return assembler::ASM_ERR::ASM_ERR_EXPECTED_SEGMENT_DEFINITION;
		}
		ok = true;
		break;
	case assembler::ASM_FSM_STATE::WAIT_DECLARATION:
	{
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::SCALAR_DECLARATION) == decoded_tokens)
		{
			if (!declare_scalar(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_INVALID_DECLARATION;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::ARRAY_DECLARATION) == decoded_tokens)
		{
			if (!declare_array(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_INVALID_DECLARATION;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::FILE_DECLARATION) == decoded_tokens)
		{
			if (!declare_file(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_INVALID_DECLARATION;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::SEGMENT_DEFINITION) == decoded_tokens)
		{
			if (!handle_segment_definition(line_index, tokens))
			{
				return assembler::ASM_ERR::ASM_ERR_INVALID_SEGMENT_DEFINITION;
			}
		}
		ok = true;
		break;
	}
	case assembler::ASM_FSM_STATE::WAIT_INSTRUCTION:
	{
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::LABEL_DEFINITION) == decoded_tokens)
		{
			declare_label(_mInstructions.size(), tokens);
			ok = true;
			break;
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::ERR_NOP_RET_TST_RST) == decoded_tokens)
		{
			tokens.pop_back();
			decoded_tokens.pop_back();

			tokens.push_back("0");
			tokens.push_back("0");
			tokens.push_back("0");
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
			decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

			ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
			if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
			else break;
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::JMPIM_JALIM_SYS_INT) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "jmp", "jal", "sys", "int" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::JMPREG) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "jrg" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::JMPSYM_JALSYM) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "jmp", "jal" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::MEM_REF_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::PSH_POP_MFR) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "psh", "pop", "mfr" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::LIM_MAL) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "lim", "mal" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::LIM_SYMBOL) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "lim" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::MEM_REF_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::MOV_NOT_STORE_LOAD) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "mov", "not", "sby", "lby", "swd", "lwd", "sln", "lln" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				tokens.push_back("0");
				decoded_tokens.push_back(assembler::ASM_TOKEN::IMMEDIATE_VALUE_TOKEN);

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::CONDJUMP_IMMEDIATE) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "jlt", "jgt", "jeq", "jne"}))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::CONDJUMP_SYMBOL) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "jlt", "jgt", "jeq", "jne" }))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::MEM_REF_SYMBOL, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		if (_tokenSequenceValidator.at(assembler::ASM_USER_OPERATION::ALU_OPERATION) == decoded_tokens)
		{
			if (!one_of(tokens.at(0), { "sum", "sub", "mul", "div", "orr", "xor", "nor", "and", "nnd", "shl", "shr"}))
			{

			}
			else
			{
				tokens.pop_back();
				decoded_tokens.pop_back();

				ok = add_instruction(line_index, tokens, decoded_tokens, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER, assembler::ASM_SYMBOL_T::SYMBOL_REGISTER);
				if (!ok) return assembler::ASM_ERR::ASM_ERR_INVALID_SYMBOL_TYPE_FOR_OPCODE;
				else break;
			}
		}
		break;
	}
	default:
		std::cerr << "Internal SW Error on parsing " << line_index << " : " << trimmed(line) << std::endl;
		return assembler::ASM_ERR::ASM_ERR_INTERNAL;
	}

	if (!ok)
	{
		std::cerr << "Error on line " << line_index << " : Wrong opcode " << tokens.at(0) << " for token sequence [" << lower(sequence_to_string(decoded_tokens)) << "]" << std::endl;
		return assembler::ASM_ERR::ASM_ERR_INVALID_OPCODE_FOR_SEQUENCE;
	}
	else
	{
		return assembler::ASM_ERR::ASM_ERR_NOERROR;
	}
}

assembler::ASM_ERR assembler::resolve_symbols()
{
	_data_size = 0;

	for (uint32_t i = 0; i < _mScalars.size(); i++)
	{
		_mScalars[i].resolved_address = _data_base + _data_size;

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
			const auto& valueWrapped = std::get<std::string>(_mScalars[i].value);
			_data_size += string_units(valueWrapped) + 1; // NULL terminator must be included
		}
		else
		{
			std::cerr << "Invalid data type for symbol " << _mScalars[i].symbol << std::endl;

			return ASM_ERR_INVALID_DATA_TYPE;
		}
	}

	for (uint32_t i = 0; i < _mArrays.size(); i++)
	{
		_mArrays[i].resolved_address = _data_base + _data_size;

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
			std::cerr << "Invalid data type for symbol " << _mArrays[i].symbol << std::endl;

			return ASM_ERR_INVALID_DATA_TYPE;
		}
	}

	for (uint32_t i = 0; i < _mFiles.size(); i++)
	{
		_mFiles[i].resolved_address = _data_base + _data_size;
		_data_size += _mFiles[i].size;
	}

	for (uint32_t i = 0; i < _mLabels.size(); i++)
	{
		_mLabels[i].resolved_address = _text_base + _mLabels[i].line_index * sizeof(ecpu_instr_t);
	}

	return ASM_ERR_NOERROR;
}

static ecpu_operand_t resolve_operand(assembler::ASM_SYMBOL_T symbol_type, std::variant<int64_t, std::string> operand, bool* ok)
{
	ecpu_operand_t bin_op;
	bin_op.Val = 0x00;

	switch (symbol_type)
	{
		case assembler::ASM_SYMBOL_T::SYMBOL_IMMEDIATE:
			bin_op.Val = static_cast<uint32_t>(std::get<int64_t>(operand) & 0xffffffff);
			*ok = true;
			return bin_op;
		case assembler::ASM_SYMBOL_T::SYMBOL_REGISTER:
		{
			int64_t wrapped = std::get<int64_t>(operand);
			if (wrapped == 128)
			{
				bin_op.Reg.reg_fp = 1;
				*ok = true;
				return bin_op;
			}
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
		case assembler::ASM_SYMBOL_T::MEM_REF_SYMBOL:
		{
			std::string symbolToFind = std::get<std::string>(operand);
			for (size_t i = 0; i < _mLabels.size(); i++)
			{
				if (_mLabels[i].symbol.compare(symbolToFind) == 0)
				{
					bin_op.Val = _mLabels[i].resolved_address;
					*ok = true;
					return bin_op;
				}
			}

			for (size_t i = 0; i < _mScalars.size(); i++)
			{
				if (_mScalars[i].symbol.compare(symbolToFind) == 0)
				{
					bin_op.Val = _mScalars[i].resolved_address;
					*ok = true;
					return bin_op;
				}
			}

			for (size_t i = 0; i < _mArrays.size(); i++)
			{
				if (_mArrays[i].symbol.compare(symbolToFind) == 0)
				{
					bin_op.Val = _mArrays[i].resolved_address;
					*ok = true;
					return bin_op;
				}
			}

			for (size_t i = 0; i < _mFiles.size(); i++)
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

assembler::ASM_ERR assembler::build_elf(bool text_only, bool force_reserved)
{
	size_t text_size = 0;
	for (size_t i = 0; i < _mInstructions.size(); i++)
	{
		asm_symbolic_instr_t sym_instr = _mInstructions.at(i);
		ecpu_instr_t bin_instr;

		bool ok = false;
		bin_instr.opcode = sym_instr.opcode;
		bin_instr.op1 = resolve_operand(sym_instr.op1_symbol, sym_instr.op1, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode) << " : " << std::get<std::string>(sym_instr.op1) << std::endl;
			return ASM_ERR_INVALID_OPERAND;
		}

		bin_instr.op2 = resolve_operand(sym_instr.op2_symbol, sym_instr.op2, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode) << " : " << std::get<std::string>(sym_instr.op2) << std::endl;
			return ASM_ERR_INVALID_OPERAND;
		}

		bin_instr.op3 = resolve_operand(sym_instr.op3_symbol, sym_instr.op3, &ok);
		if (!ok)
		{
			std::cerr << "Wrong operand for opcode " << _opcodes.at(sym_instr.opcode) << " : " << std::get<std::string>(sym_instr.op3) << std::endl;
			return ASM_ERR_INVALID_OPERAND;
		}

		_program.push_back(bin_instr);
	}

	text_size = _program.size() * sizeof(ecpu_instr_t);

	size_t text_start = _text_base;
	size_t text_end = _text_base + text_size;

	size_t data_start = _data_base;
	size_t data_end = _data_base + _data_size;


	if (!text_only && !force_reserved)
	{
		if ((text_start < MEM_ADDR_APP_BASE))
		{
			std::cerr << "Text file overlaps with reserved region [" << hex_number(emem_reserved_addr_t::MEM_ADDR_BOOTLOADER_BASE) << "h - " << hex_number(emem_reserved_addr_t::MEM_ADDR_APP_BASE - 1) << "h]";
			return ASM_ERR_RESERVED_REGION;
		}
		else if ((data_start < emem_reserved_addr_t::MEM_ADDR_APP_BASE) && _haveData)
		{
			std::cerr << "Data segment overlaps with reserved region [" << hex_number(emem_reserved_addr_t::MEM_ADDR_BOOTLOADER_BASE) << "h - " << hex_number(emem_reserved_addr_t::MEM_ADDR_APP_BASE - 1) << "h]";
			return ASM_ERR_RESERVED_REGION;
		}
	}

	if ((text_end >= data_start && text_start <= data_start && (text_end != data_start)) && (_haveData && _data_size))
	{
		std::cerr << "Text file overlaps with data segment" << std::endl;
		std::cerr << "Text: [" << hex_number(text_start) << "h - " << hex_number(text_end) << "h]" << std::endl;
		std::cerr << "Data: [" << hex_number(data_start) << "h - " << hex_number(data_end) << "h]" << std::endl;
		std::cerr << "Overlap: " << (text_end - data_start) << " bytes starting at " << hex_number(data_start) << "h"  <<
															   " ending at " << hex_number(text_end) << "h" << std::endl;
		return ASM_ERR_TEXT_OVERFLOW;
	}
	else
	{
		std::cout << "Text uses " << static_cast<float>(text_size) / 1024.f << " KiB" << std::endl;
	}

	if ((data_end >= text_start && data_start <= text_start && (data_end != text_start)) && (_haveText && text_size))
	{
		std::cerr << "Data section overlaps with text segment" << std::endl;
		std::cerr << "Data: [" << hex_number(data_start) << "h - " << hex_number(data_end) << "h]" << std::endl;
		std::cerr << "Text: [" << hex_number(text_start) << "h - " << hex_number(text_end) << "h]" << std::endl;
		std::cerr << "Overlap: " << (data_end - text_start) << " bytes starting at " << hex_number(text_start) << "h" <<
															   " ending at " << hex_number(data_end) << "h" << std::endl;
		return ASM_ERR_DATA_OVERFLOW;
	}
	else
	{
		std::cout << "Data uses " << static_cast<float>(_data_size) / 1024.f << " KiB" << std::endl;
	}

	ecpu_instr_t* text_bin = new ecpu_instr_t[text_size];
	std::copy(_program.cbegin(), _program.cend(), text_bin);

	_elf.text = reinterpret_cast<uint8_t*>(text_bin);
	_elf.data = new uint8_t[_data_size];
	_elf.data_size = _data_size;

	for (auto& scalar : _mScalars)
	{
		uint32_t offset = scalar.resolved_address - _data_base;

		switch (scalar.type)
		{
		case ASM_SCALAR_TYPE::BYTE:
		{
			uint8_t value = std::get<uint8_t>(scalar.value);
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::WORD:
		{
			uint16_t value = std::get<uint16_t>(scalar.value);
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::LONG:
		{
			uint32_t value = std::get<uint32_t>(scalar.value);
			memcpy(&_elf.data[offset], &value, sizeof(value));
			break;
		}
		case ASM_SCALAR_TYPE::STRING:
		{
			std::string value = std::get<std::string>(scalar.value);
			memcpy(&_elf.data[offset], value.data(), value.size());
			break;
		}
		}
	}
	
	for (auto& array : _mArrays)
	{
		uint32_t offset = array.resolved_address - _data_base;

		for (const int64_t& element : array.values)
		{
			switch (array.type)
			{
			case ASM_SCALAR_TYPE::BYTE:
			{
				uint8_t value = static_cast<uint8_t>(element);
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			case ASM_SCALAR_TYPE::WORD:
			{
				uint16_t value = static_cast<uint16_t>(element);
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			case ASM_SCALAR_TYPE::LONG:
			{
				uint32_t value = static_cast<uint32_t>(element);
				memcpy(&_elf.data[offset], &value, sizeof(value));
				offset += sizeof(value);
				break;
			}
			}
		}
	}

	for (auto& file : _mFiles)
	{
		uint32_t offset = file.resolved_address - _data_base;

		if (file.size > 0 && file.raw_bytes)
		{
			memcpy(&_elf.data[offset], file.raw_bytes, file.size);
			delete[] file.raw_bytes;
			file.raw_bytes = nullptr;
		}
	}
	
	_elf.elf_size = text_size + _elf.data_size;
	_elf.data_base = _data_base;
	_elf.text_base = _text_base;
	return ASM_ERR_NOERROR;
}

bool assembler::write_elf(std::string path)
{
	OutputFile file(path);

	if (!file.open())
	{
		std::cerr << "Cannot open output file: "
			<< file.errorString() << std::endl;
		return false;
	}

	uint32_t text_size = _elf.elf_size - _elf.data_size;


	if (file.write(reinterpret_cast<const char*>(&_elf.elf_size), sizeof(uint32_t)) != sizeof(uint32_t)  ||
		file.write(reinterpret_cast<const char*>(&_elf.data_size), sizeof(uint32_t)) != sizeof(uint32_t) ||
		file.write(reinterpret_cast<const char*>(&_elf.text_base), sizeof(uint32_t)) != sizeof(uint32_t) ||
		file.write(reinterpret_cast<const char*>(&_elf.data_base), sizeof(uint32_t)) != sizeof(uint32_t))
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
			<< file.errorString() << std::endl;
		return false;
	}

	std::cout << "Successfully write EELF file " << path
		<< " (" << _elf.elf_size + 4 * sizeof(uint32_t)
		<< " bytes)" << std::endl;


	return true;
}

bool assembler::write_text_only(std::string path)
{
	uint32_t text_size = _elf.elf_size - _elf.data_size;
	OutputFile file(path);

	if (!file.open())
	{
		std::cerr << "Cannot open output file: "
			<< file.errorString() << std::endl;
		return false;
	}

	if (file.write(reinterpret_cast<const char*>(_elf.text), text_size) != text_size)
	{
		std::cerr << "Error writing TEXT segment" << std::endl;
		return false;
	}

	if (!file.commit())
	{
		std::cerr << "Cannot save EELF file: "
			<< file.errorString() << std::endl;
		return false;
	}

	std::cout << "Successfully write text only file " << path
		<< " (" << text_size
		<< " bytes)" << std::endl;

	std::string qba(reinterpret_cast<const char*>(_elf.text), text_size);
	return assembler::write_hex(path + ".hex", qba);

}

bool assembler::write_hex(const std::string& path, const std::string& qba)
{
	OutputFile file(path);

	if (!file.open())
		return false;

	for (auto x : qba)
	{
		std::string line = hex_number(static_cast<uint8_t>(x), 2) + '\n';

		if (file.write(line.data(), line.size()) != line.size())
			return false;
	}

	if (!file.commit())
		return false;

	std::cout << "Generated Quartus loadable hex "
		<< path << std::endl;

	return true;
}
