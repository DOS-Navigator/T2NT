// t2nt - TASM to NASM transpiler
//
//   t2nt <input.tasm> [output.nasm] [options]
//
//   -v, --verbose   report symbol classification and translation diagnostics
//   -q, --quiet     suppress diagnostics
//       --stdout    write result to stdout instead of a file
//   -h, --help      this text

#include "t2nt.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>

using namespace t2nt;

static void usage() {
    std::cout <<
        "t2nt - TASM to NASM transpiler\n"
        "\n"
        "Usage:\n"
        "  t2nt <input.tasm> [output.nasm] [options]\n"
        "\n"
        "Options:\n"
        "  -v, --verbose   report diagnostics and symbol classification\n"
        "  -q, --quiet     suppress diagnostics\n"
        "      --stdout    write to stdout instead of a file\n"
        "  -h, --help      show this help\n"
        "\n"
        "If output is omitted, the input name is used with a .nasm extension.\n"
        "Exit codes: 0 clean, 1 usage/IO error, 3 translated with diagnostics.\n";
}

int main(int argc, char** argv) {
    std::string inPath, outPath;
    bool verbose = false, quiet = false, toStdout = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "--help")          { usage(); return 0; }
        else if (a == "-v" || a == "--verbose")  verbose = true;
        else if (a == "-q" || a == "--quiet")    quiet = true;
        else if (a == "--stdout")                toStdout = true;
        else if (!a.empty() && a[0] == '-') {
            std::cerr << "t2nt: unknown option '" << a << "'\n";
            return 1;
        }
        else if (inPath.empty())  inPath = a;
        else if (outPath.empty()) outPath = a;
        else { std::cerr << "t2nt: too many arguments\n"; return 1; }
    }

    if (inPath.empty()) { usage(); return 1; }

    std::ifstream f(inPath, std::ios::binary);
    if (!f) { std::cerr << "t2nt: cannot open '" << inPath << "'\n"; return 1; }
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string src = ss.str();
    f.close();

    if (outPath.empty() && !toStdout) {
        size_t dot = inPath.find_last_of('.');
        size_t sep = inPath.find_last_of("/\\");
        if (dot != std::string::npos && (sep == std::string::npos || dot > sep))
            outPath = inPath.substr(0, dot) + ".nasm";
        else
            outPath = inPath + ".nasm";
    }

    // `t2nt file.nasm` would otherwise replace the source with its translation
    std::error_code ec;
    if (!toStdout && std::filesystem::equivalent(inPath, outPath, ec)) {
        std::cerr << "t2nt: output '" << outPath << "' is the input file; name another output\n";
        return 1;
    }

    std::vector<std::string> diags;
    SymbolTable syms;

    std::string dir = std::filesystem::path(inPath).parent_path().string();
    std::vector<Line> lines = loadLines(src, dir, diags);
    lines = expandMacros(lines, diags);
    scopeLocals(lines, syms, diags);
    std::vector<Stmt> prog = parse(lines, syms, diags);
    std::string out        = generateNasm(prog, syms, inPath, diags);

    if (toStdout) {
        std::cout << out;
    } else {
        std::ofstream g(outPath, std::ios::binary);
        if (!g) { std::cerr << "t2nt: cannot write '" << outPath << "'\n"; return 1; }
        g << out;
        g.close();
        if (!g) { std::cerr << "t2nt: cannot write '" << outPath << "'\n"; return 1; }
        if (!quiet)
            std::cerr << "t2nt: " << inPath << " -> " << outPath
                      << "  (" << lines.size() << " lines, "
                      << diags.size() << " diagnostics)\n";
    }

    if (!quiet && (verbose || !diags.empty())) {
        for (const std::string& d : diags)
            std::cerr << "t2nt: warning: " << d << "\n";
    }

    return diags.empty() ? 0 : 3;
}
