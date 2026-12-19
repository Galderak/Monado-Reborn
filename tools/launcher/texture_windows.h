// Run a separate bootstrap process so closing the launcher leaves a resumable job.
#pragma once
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <shellapi.h>
#include <wincrypt.h>

namespace texture_win {
namespace fs = std::filesystem;
using Path = fs::path;

static HANDLE spawn(const Path &exe, const std::vector<Path>& args, HANDLE log, const wchar_t* cwd = nullptr) {
    std::wstring cmd = L"\"" + exe.native() + L"\"";
    for (const auto &arg : args) {
        auto s = arg.native();
        if (s.find(L'"') != std::wstring::npos) return nullptr;
        auto last = s.find_last_not_of(L'\\');
        cmd += L" \"" + s + s.substr(last + 1) + L"\"";
    }
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, cwd, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static HANDLE start(const char *action, const std::string &dump, const std::string &mods,
                    const std::string &cache, const std::string &log) {
    wchar_t exe[32768];
    DWORD n = GetModuleFileNameW(nullptr, exe, 32768);
    if (!n || n >= 32768) return nullptr;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE file = CreateFileW(WPath(log).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE child = spawn(exe, {L"--texture-worker", W(action), WPath(dump), WPath(mods), WPath(cache)}, file);
    CloseHandle(file);
    return child;
}

static bool verified(const Path &file, const char *digest, const char *size_str) {
    DWORD attr = GetFileAttributesW(file.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        fs::file_size(file) != std::stoull(size_str)) return false;
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return false;
    bool ok = CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash);
    std::ifstream input(file, std::ios::binary);
    char block[65536];
    while (ok && input) {
        input.read(block, sizeof block);
        ok = CryptHashData(hash, reinterpret_cast<BYTE *>(block), (DWORD)input.gcount(), 0);
    }
    BYTE bytes[32];
    DWORD count = sizeof bytes;
    ok = ok && input.eof() && CryptGetHashParam(hash, HP_HASHVAL, bytes, &count, 0) && count == sizeof bytes;
    if (hash) CryptDestroyHash(hash);
    CryptReleaseContext(provider, 0);
    if (!ok) return false;
    char hex[65];
    for (int i = 0; i < 32; ++i) snprintf(hex + i*2, 3, "%02x", bytes[i]);
    return !strcmp(hex, digest);
}

static int run() {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 6) return 1;
    Path action(argv[2]), dump(argv[3]), mods(argv[4]), cache(argv[5]);
    LocalFree(argv);
    HANDLE log = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE lock = INVALID_HANDLE_VALUE;
    Path work;
    struct DownloadStopped {};
    int result = 1;
    try {
        bool ultra = action.native().rfind(L"ultra-", 0) == 0;
        auto mask = ultra ? action.native().substr(6) : L"";
        if (ultra && (mask.empty() || mask.size() > 3 || mask.find_first_not_of(L"0123456789") != std::wstring::npos ||
                      std::stoi(mask) < 1 || std::stoi(mask) > 256))
            throw std::runtime_error("Invalid Ultra selection.");
        const char *url = ultra ? ultra_url : texture_url;
        const char *digest = ultra ? ultra_sha : texture_sha;
        const char *size_str = ultra ? ultra_bytes : texture_bytes;
        bool build = ultra || action == L"generate";
        if (!build && action != L"upscaled-textures" && action != L".xcde-hd-staging")
            throw std::runtime_error("Invalid texture action.");
        if (build && mask != L"256" && !(ultra && fs::is_regular_file(dump)) && (!fs::is_regular_file(dump/L"exefs/main") || !fs::is_directory(dump/L"romfs")))
            throw std::runtime_error("Select an extracted Switch 1 game first.");
        fs::create_directories(cache);
        fs::create_directories(mods);
        lock = CreateFileW((cache/L"job.lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (lock == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock cache. Check for another job.");
        if (build && !ultra && fs::exists(mods/L"upscaled-textures")) throw std::runtime_error("Existing mod preserved.");
        if (build && !ultra && !fs::exists(mods/L".xcde-hd-staging") && fs::space(mods).available < (9ULL<<30))
            throw std::runtime_error("Allow 9 GiB free for textures.");
        if (build && fs::space(cache).available < (640ULL<<20)) throw std::runtime_error("Allow 640 MiB free in the launcher folder.");
        auto dir = cache / (L"job-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        if (!fs::create_directory(dir)) throw std::runtime_error("Cannot create worker directory.");
        work = dir;
        if (ultra) fs::create_directories(mods/L".ultra-work");
        auto cancel = ultra ? mods/L".ultra-work/stop" : cache/L"cancel";
        auto report = ultra ? mods/L".ultra-work/status" : mods/L".xcde-hd-status";
        auto bundle = cache/(std::string(digest)+".tar.gz");
        fs::remove(cancel);
        auto status = [&](const std::string &s) {
            if (!build) return;
            auto tmp = mods / (L".xcde-hd-status-" + std::to_wstring(GetCurrentProcessId()));
            HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            DWORD written;
            WriteFile(f, s.data(), (DWORD)s.size(), &written, nullptr);
            CloseHandle(f);
            if (!MoveFileExW(tmp.c_str(), report.c_str(), MOVEFILE_REPLACE_EXISTING))
                DeleteFileW(tmp.c_str());
        };
        wchar_t system[MAX_PATH];
        UINT n = GetSystemDirectoryW(system, MAX_PATH);
        if (!n || n >= MAX_PATH) throw std::runtime_error("Cannot locate Windows tools.");
        auto execute = [&](HANDLE child, const char *error, bool downloading = false) {
            if (!child) throw std::runtime_error(error);
            if (downloading) {
                while (WaitForSingleObject(child, 500) == WAIT_TIMEOUT) {
                    if (GetFileAttributesW(cancel.c_str()) != INVALID_FILE_ATTRIBUTES) {
                        TerminateProcess(child, 1);
                        break;
                    }
                    std::error_code ec;
                    auto size = fs::file_size(work/L"download", ec);
                    if (!ec) status("D|" + std::to_string(size*1000/std::stoull(size_str)) + "|Downloading upscaler from GitHub...");
                }
            }
            DWORD code = 1;
            WaitForSingleObject(child, INFINITE);
            GetExitCodeProcess(child, &code);
            CloseHandle(child);
            if (downloading && fs::exists(cancel)) throw DownloadStopped{};
            if (code) throw std::runtime_error(error);
        };
        try {
            status("P|Checking the upscaler cache...");
            if (!verified(bundle, digest, size_str)) {
                if (!build) throw std::runtime_error("Cached worker missing or damaged. Cannot safely delete.");
                auto part = work/L"download";
                status("D|0|Downloading upscaler from GitHub...");
                execute(spawn(Path(system)/L"curl.exe", {"-q","--proto","=https","--proto-redir","=https","-fsSL",
                    "--retry","2","--connect-timeout","20","--speed-limit","1024","--speed-time","90",
                    "--max-filesize",size_str,"-o",part,url}, log), "GitHub download failed. Check connection and Windows curl.", true);
                status("P|Verifying upscaler download...");
                if (!verified(part, digest, size_str)) throw std::runtime_error("Upscaler checksum failed.");
                if (!MoveFileExW(part.c_str(), bundle.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Cannot replace damaged upscaler cache.");
            }
            status("P|Preparing the verified upscaler...");
            execute(spawn(Path(system)/L"tar.exe", {"-xzf",bundle,"-C",work}, log), "Extraction failed. Check Windows tar and disk space.");
            auto python = work/L"python.exe", scripts = work/L"tools/texture_pack";
            if (build && fs::exists(cancel)) throw DownloadStopped{};
            if (ultra) {
                execute(spawn(work/L"build/ultra-python/python.exe",
                              {"-X","utf8","-B",scripts/L"ultra_worker.py",dump,mods,"--mask",mask}, log, work.c_str()),
                        "Ultra generation failed. See preceding log entry.");
            } else execute(build ? spawn(python, {"-X","utf8","-B",scripts/L"generate.py",dump,"--mods",mods,"--enable"}, log)
                          : spawn(python, {"-X","utf8","-B",scripts/L"remove.py",mods,dump,action}, log),
                    "Texture worker failed. See preceding log entry.");
        } catch (const DownloadStopped &) {
            status("Download stopped. Click Upscale textures to retry.");
        }
        result = 0;
    } catch (const std::exception &e) {
        std::string line = std::string(e.what()) + "\r\n";
        DWORD written;
        WriteFile(log, line.data(), (DWORD)line.size(), &written, nullptr);
    }
    std::error_code ec;
    if (!work.empty()) fs::remove_all(work, ec);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    return result;
}
}
