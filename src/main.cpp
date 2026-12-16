#include "types.h"
#include "privilege_awe.h"
#include "hw_info.h"
#include "cli.h"
#include "gui.h"
#include <shellapi.h>
#include <string>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    ramtest::LoadLanguageSetting();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool isCli = false;
    bool noElevate = false;
    bool selftest = false;
    std::wstring forwardArgs;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--cli") isCli = true;
        else if (a == L"--noelevate") noElevate = true;
        else if (a == L"--selftest") selftest = true;
        if (i > 1) forwardArgs += L" ";
        forwardArgs += L"\"" + a + L"\"";
    }

    if (isCli) {
        int code = ramtest::RunCliMode(argc, argv);
        if (argv) LocalFree(argv);
        return code;
    }

    if (!noElevate && !ramtest::IsRunningAsAdmin()) {
        if (ramtest::RelaunchAsAdmin(forwardArgs)) {
            if (argv) LocalFree(argv);
            return 0;
        }
    }

    if (argv) LocalFree(argv);
    return ramtest::RunGuiMode(hInstance, nCmdShow, selftest);
}
