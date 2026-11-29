#include <QCoreApplication>
#include <QCommandLineParser>
#include <QCommandLineOption>
#include <QFile>
#include <iostream>

#include "assembler.h"

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    app.setApplicationName("emcu-asm");
    app.setApplicationVersion("0.1.0");

    QCommandLineParser parser;

    parser.setApplicationDescription("EasyMCU Assembler");
    parser.addHelpOption();
    parser.addVersionOption();

    parser.addPositionalArgument(
        "source",
        "Assembly source file.",
        "<source.S>");

    QCommandLineOption outputOption(
        QStringList{ "o", "output" },
        "Output EELF file.",
        "filename",
        "a.eelf");

    QCommandLineOption stackSize(
        QStringList{ "ss", "stack-size" },
        "Size of stack (in bytes)",
        "stack",
        "2048");

    parser.addOption(outputOption);
    parser.addOption(stackSize);
    parser.process(app);

    const QStringList args = parser.positionalArguments();

    if (args.size() != 1)
    {
        std::cerr << "Expected exactly one source file." << std::endl;
        parser.showHelp(1);
    }

    QString sourceFile = args.at(0);
    QString outputFile = parser.value(outputOption);
    QString stack = parser.value(stackSize);

    std::cout << "Source:" << sourceFile.toStdString() << std::endl;
    std::cout << "Output:" << outputFile.toStdString() << std::endl;
    std::cout << "Stack size:" << stack.toStdString() << std::endl;

    assembler::init();

    QFile file(sourceFile);
    if (!file.open(QIODevice::ReadOnly))
    {
        std::cerr << "Cannot open input file " << sourceFile.toStdString() << " : " << file.errorString().toStdString() << std::endl;
        return 1;
    }

    int line_idx = 0;
    while (!file.atEnd())
    {
        assembler::ASM_ERR error = assembler::submit_line(line_idx++, QString(file.readLine()));

        if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
        {
            std::cerr << "Stopping at line " << line_idx - 1 << std::endl;
            return 1;
        }
    }

    assembler::ASM_ERR error = assembler::resolve_symbols();

    if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
    {
        std::cerr << "Couldn't resolve symbols" << std::endl;
        return 1;
    }

    error = assembler::build_elf(stack.toUInt());
    if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
    {
        std::cerr << "Couldn't create elf map" << std::endl;
        return 1;
    }

    if (!assembler::write_elf(outputFile))
    {
        std::cerr << "Cannot write output file " << sourceFile.toStdString() << " : " << file.errorString().toStdString() << std::endl;
    }

    return 0;
}