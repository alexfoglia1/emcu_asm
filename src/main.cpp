#include <QCoreApplication>
#include <QCommandLineParser>
#include <QCommandLineOption>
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

    parser.addOption(outputOption);
    parser.process(app);

    const QStringList args = parser.positionalArguments();

    //if (args.size() != 1)
    //{
        //std::cerr << "Expected exactly one source file." << std::endl;
        //parser.showHelp(1);
    //}

    //QString sourceFile = args.at(0);
    //QString outputFile = parser.value(outputOption);

    //std::cout << "Source:" << sourceFile.toStdString() << std::endl;
    //std::cout << "Output:" << outputFile.toStdString() << std::endl;

    // TODO: Assemble source file
    assembler::init();

    assembler::submit_line(0,  QString(".data:\n"));
    assembler::submit_line(1,  QString(".message string \"Hello, World!\n\"\n"));
    assembler::submit_line(3,  QString(".myval long 2500\n"));
    assembler::submit_line(4,  QString(".text:\n"));
    assembler::submit_line(5,  QString("lim g0 message\n"));
    assembler::submit_line(6,  QString("sys 0\n"));
    assembler::submit_line(7,  QString("testlabel:\n"));
    assembler::submit_line(8,  QString("lim l2 40\n"));
    assembler::submit_line(9,  QString("lim l3 20h\n"));
    assembler::submit_line(10, QString("sum l4 l4 l3\n"));
    assembler::submit_line(11, QString("lim l5 10\n"));
    assembler::submit_line(12, QString("lim l6 28\n"));
    assembler::submit_line(13, QString("psh l5\n"));
    assembler::submit_line(14, QString("psh l6\n"));
    assembler::submit_line(15, QString("jal mult\n"));
    assembler::submit_line(16, QString("sys 0\n"));
    assembler::submit_line(17, QString("rst\n"));
    assembler::submit_line(18, QString("mult:\n"));
    assembler::submit_line(19, QString("pop l28\n"));
    assembler::submit_line(20, QString("pop l29\n"));
    assembler::submit_line(21, QString("mul l30 l28 l29\n"));
    assembler::submit_line(22, QString("mov g31 l30\n"));
    assembler::submit_line(23, QString("ret\n"));

    assembler::resolve_symbols();
    assembler::build_elf(16384);
    assembler::write_elf("C:\\Users\\alex1\\git\\EasyMCUEmulator\\build\\test.eelf");
    
    // TODO: Generate EELF

    return 0;
}