#include <cstdio>
#include <cstring>
#include <cstdlib>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <windows.h>
#endif
#include "tests.h"

struct CLIArgs {
    const char* pe_path   = nullptr;
    uint64_t    entry_rva = 0;
    uint64_t    trace_after = 0;
    const char* output    = nullptr;
    bool        show_help = false;
};

static CLIArgs ParseCLI(int argc, char* argv[]) {
    CLIArgs a;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            a.show_help = true; return a;
        }
        if (!strcmp(argv[i], "--trace-after") && i + 1 < argc) {
            a.trace_after = strtoull(argv[++i], nullptr, 0);
        } else if (!strcmp(argv[i], "--output") && i + 1 < argc) {
            a.output = argv[++i];
        } else if (argv[i][0] == '-') {
            printf("Unknown flag: %s\n", argv[i]);
            a.show_help = true; return a;
        } else if (!a.pe_path) {
            a.pe_path = argv[i];
        } else {
            a.entry_rva = strtoull(argv[i], nullptr, 0);
        }
    }
    return a;
}

int main(int argc, char* argv[]) {
#ifdef _MSC_VER
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc == 1) return RunAllTests();

    CLIArgs a = ParseCLI(argc, argv);
    if (a.show_help) {
        printf("Usage: test_x64 <pe_path> [rva] [--trace-after N] [--output file]\n");
        printf("       test_x64                          run built-in tests\n");
        return a.pe_path ? 0 : 1;
    }
    if (!a.pe_path) {
        printf("Error: PE path required\n");
        return 1;
    }

    return RunTraceCLI(a.pe_path, a.entry_rva, a.trace_after, a.output);
}
