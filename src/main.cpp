#include "assembler.h"

#include <cerrno>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

static int help(const std::string& executable, int status)
{
    std::cout << "Usage: " << executable << " [options] <source.S>\n"
              << "EMCU Assembler\n\nOptions:\n"
              << "  -h, --help               Displays this help.\n"
              << "  --help-all               Displays all options.\n"
              << "  -v, --version            Displays version information.\n"
              << "  -o, --output <filename>  Output EELF file.\n"
              << "  --text-only              Export only the .text section.\n"
              << "\nArguments:\n  source                   Assembly source file.\n";
    return status;
}

int main(int argc, char** argv)
{
    std::vector<std::string> args;
    std::string outputFile = "a.eelf";
    bool onlyText = false;
    bool positional = false;
    bool forceReserved = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (positional || arg.empty() || arg[0] != '-' || arg == "-")
            args.push_back(arg);
        else if (arg == "--")
            positional = true;
        else if (arg == "-h" || arg == "--help" || arg == "--help-all" || arg == "-?")
            return help(argv[0], 0);
        else if (arg == "-v" || arg == "--version")
        {
            std::cout << "emcu-asm 0.1.0\n";
            return 0;
        }
        else if (arg == "--text-only")
            onlyText = true;
        else if (arg == "--force-reserved")
            forceReserved = true;
        else if (arg == "-o" || arg == "--output")
        {
            if (++i == argc)
            {
                std::cerr << "emcu-asm: Missing value after '" << arg << "'.\n";
                return 1;
            }
            outputFile = argv[i];
        }
        else if (arg.rfind("--output=", 0) == 0)
            outputFile = arg.substr(9);
        else if (arg.rfind("-o", 0) == 0)
            outputFile = arg.substr(arg[2] == '=' ? 3 : 2);
        else
        {
            std::cerr << "emcu-asm: Unknown option '" << arg << "'.\n";
            return 1;
        }
    }

    if (args.size() != 1)
    {
        std::cerr << "Expected exactly one source file." << std::endl;
        return help(argv[0], 1);
    }

    const std::string sourceFile = args.at(0);
    std::cout << "Source:" << sourceFile << std::endl;
    std::cout << "Output:" << outputFile << std::endl;

    std::ifstream file(std::filesystem::u8path(sourceFile), std::ios::binary);
    if (!file)
    {
        std::cerr << "Cannot open input file " << sourceFile << " : " << std::error_code(errno, std::generic_category()).message() << std::endl;
        return 1;
    }

    int line_idx = 0;
    std::string line;
    while (std::getline(file, line))
    {
        line.push_back('\n');
        assembler::ASM_ERR error = assembler::submit_line(++line_idx, line);

        if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
        {
            std::cerr << "Stopping at line " << line_idx << std::endl;
            return 1;
        }
    }

    assembler::ASM_ERR error = assembler::resolve_symbols();

    if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
    {
        std::cerr << "Couldn't resolve symbols" << std::endl;
        return 1;
    }

    error = assembler::build_elf(onlyText, forceReserved);
    if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
    {
        std::cerr << "Couldn't create elf map" << std::endl;
        return 1;
    }

    if (onlyText)
    {
        if (!assembler::write_text_only(outputFile))
        {
            std::cerr << "Cannot write output file " << sourceFile << " : Unknown error" << std::endl;
        }
    }
    else
    {
        if (!assembler::write_elf(outputFile))
        {
            std::cerr << "Cannot write output file " << sourceFile << " : Unknown error" << std::endl;
        }
    }

    return 0;
}
