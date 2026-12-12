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

    parser.setApplicationDescription("EMCU Assembler");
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

    QCommandLineOption onlyTextOption(
        "text-only",
        "Export only the .text section."
    );

    parser.addOption(outputOption);
    parser.addOption(onlyTextOption);

    parser.process(app);

    bool onlyText = parser.isSet(onlyTextOption);

    parser.process(app);

    const QStringList args = parser.positionalArguments();

    if (args.size() != 1)
    {
        std::cerr << "Expected exactly one source file." << std::endl;
        parser.showHelp(1);
    }

    QString sourceFile = args.at(0);
    QString outputFile = parser.value(outputOption);

    std::cout << "Source:" << sourceFile.toStdString() << std::endl;
    std::cout << "Output:" << outputFile.toStdString() << std::endl;

    QFile file(sourceFile);
    if (!file.open(QIODevice::ReadOnly))
    {
        std::cerr << "Cannot open input file " << sourceFile.toStdString() << " : " << file.errorString().toStdString() << std::endl;
        return 1;
    }

    int line_idx = 0;
    while (!file.atEnd())
    {
        QString line = file.readLine();
        if (!line.endsWith('\n'))
            line.append('\n');

        assembler::ASM_ERR error = assembler::submit_line(++line_idx, QString(line));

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

    error = assembler::build_elf(onlyText);
    if (error != assembler::ASM_ERR::ASM_ERR_NOERROR)
    {
        std::cerr << "Couldn't create elf map" << std::endl;
        return 1;
    }

    if (onlyText)
    {
        if (!assembler::write_text_only(outputFile))
        {
            std::cerr << "Cannot write output file " << sourceFile.toStdString() << " : " << file.errorString().toStdString() << std::endl;
        }
    }
    else
    {
        if (!assembler::write_elf(outputFile))
        {
            std::cerr << "Cannot write output file " << sourceFile.toStdString() << " : " << file.errorString().toStdString() << std::endl;
        }
    }

    return 0;
}
