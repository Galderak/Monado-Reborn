// Optional offline Ultra add-on. The standard downloaded worker remains available independently.
#ifdef MONADO_ULTRA
static constexpr bool ultra_on_demand = true;
#else
static constexpr bool ultra_on_demand = false;
#endif
static TextureJob ultra_pid;
static bool ultra_busy;
static std::string ultra_message;

static bool ultra_file_locked(const char *name) {
#ifdef _WIN32
    auto file = CreateFileW(WPath(path(name)).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    OVERLAPPED region{};
    bool acquired = LockFileEx(file, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &region);
    bool held = !acquired && GetLastError() == ERROR_LOCK_VIOLATION;
    if (acquired) UnlockFileEx(file, 0, 1, 0, &region);
    CloseHandle(file);
#else
    int fd = open(path(name).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    bool held = flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(fd);
#endif
    return held;
}

static bool ultra_locked() {
    return ultra_file_locked("build/ultra-cache/job.lock") || ultra_file_locked("mods/.ultra-work/lock");
}

static void ultra_poll() {
    bool was_busy = ultra_busy;
    bool failed = false;
    if (ultra_pid) {
#ifdef _WIN32
        if (WaitForSingleObject(ultra_pid, 0) != WAIT_TIMEOUT) {
            DWORD status;
            failed = !GetExitCodeProcess(ultra_pid, &status) || status;
            CloseHandle(ultra_pid);
            ultra_pid = nullptr;
        }
#else
        int status = 0;
        pid_t ended = waitpid(ultra_pid, &status, WNOHANG);
        if (ended > 0 || (ended < 0 && errno != EINTR)) {
            ultra_pid = 0;
            failed = ended < 0 || !WIFEXITED(status) || WEXITSTATUS(status);
        }
#endif
    }
    ultra_busy = ultra_pid || ultra_locked();
    if (ultra_busy || was_busy) {
        auto msg = read_line(path("mods/.ultra-work/status"));
        if (!msg.empty()) ultra_message = msg;
    }
    if (was_busy && !ultra_busy) {
        scan_mods();
        g_conflicts_dirty = true;
        if (failed) ultra_message = "Ultra generation failed. See build/ultra.log.";
    }
}

static void ultra_controls(bool other_busy) {
    constexpr const char *names[] = {"characters", "world", "npcs", "enemies", "props", "weapons"};
    constexpr const char *labels[] = {"Main characters", "World", "NPCs", "Enemies", "Props", "Weapons"};
    static int mask = -1;
    if (mask < 0) {
        mask = 63;
        int saved = 0;
        if (sscanf(read_line(path("build/ultra.selection")).c_str(), "%d", &saved) == 1 && saved >= 0 && saved <= 63)
            mask = saved;
    }
    ImGui::TextUnformatted("Ultra textures");
    ImGui::TextDisabled("Offline generation  /  UltraSharp 4x to BC7 2x");
    if (ultra_busy) {
        int units = 0, offset = 0;
        if (ultra_message.rfind("D|", 0) == 0)
            sscanf(ultra_message.c_str(), "D|%d|%n", &units, &offset);
        else if (ultra_message.rfind("P|", 0) == 0)
            offset = 2;
        else
            sscanf(ultra_message.c_str(), "%d|%n", &units, &offset);
        ImGui::ProgressBar(units / 1000.f, ImVec2(-1, 0));
        ImGui::TextWrapped("%s", ultra_message.c_str()+offset);
        if (ImGui::Button("Stop and keep progress")) texture_command("mods/.ultra-work/stop", false);
        if (!g_texture_error.empty()) ImGui::TextWrapped("%s", g_texture_error.c_str());
        ImGui::Separator();
        return;
    }
    int old = mask;
    if (ImGui::BeginTable("Ultra categories", 3, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < 6; ++i) {
            ImGui::TableNextColumn();
            bool enabled = mask & (1 << i);
            if (ImGui::Checkbox(labels[i], &enabled)) mask ^= 1 << i;
        }
        ImGui::EndTable();
    }
    if (ImGui::SmallButton("Select all")) mask = 63;
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear selection")) mask = 0;
    if (old != mask) {
        if (FILE *f = xcde_utf8_fopen(path("build/ultra.selection").c_str(), "w")) {
            fprintf(f, "%d\n", mask);
            fclose(f);
        }
    }
    const auto dump = effective_dump_dir();
    const bool packaged = exists("build/ultra/ULTRA.txt");
    const std::string prefix = packaged ? "build/ultra/" : "";
    const auto worker = prefix + "tools/texture_pack/ultra_worker.py";
    bool valid = abs_is_dir(dump + "/romfs") && abs_is_file(dump + "/exefs/main");
    bool fitted = exists("mods/upscaled-textures/summary.json") && abs_is_dir(path("mods/upscaled-textures/textures"));
    if ((mask & 1) && !fitted) {
        ImGui::TextWrapped("Main characters require the fitted pack. Build it below first or uncheck Main characters.");
        other_busy = true;
    }
#ifdef _WIN32
    auto python = WPath(path((prefix + "build/ultra-python/python.exe").c_str()));
    bool ready = exists((prefix + "build/ultra-python/python.exe").c_str())
        && exists((prefix + "texture_codec.dll").c_str()) && exists((prefix + "build/native-ultra/ultra-vulkan.exe").c_str());
#else
    bool ready = (!packaged || exists("build/ultra/build/ultra-python/bin/python3.13"))
        && exists((prefix + "build/native-ultra/ultra-vulkan").c_str());
#endif
    if (ultra_on_demand) {
        ready = true;
        if (!abs_is_file(path("build/ultra-cache/") + ultra_sha + ".tar.gz"))
            ImGui::TextWrapped("Downloads the Ultra worker from GitHub on first use (%llu MiB). Requires Vulkan. Noncommercial use only.",
                (strtoull(ultra_bytes, nullptr, 10) + 1048575ULL) / 1048576ULL);
    }
    if (!ready) ImGui::TextWrapped("Ultra installation incomplete. Extract the full add-on again.");
    other_busy |= !ready;
    ImGui::BeginDisabled(!mask || !valid || other_busy || pc_running() || gc_running());
    if (ImGui::Button("Generate selected textures")) {
        if (ultra_on_demand) {
            ultra_pid = texture_worker(("ultra-" + std::to_string(mask)).c_str());
        } else {
#ifdef _WIN32
        std::vector<texture_win::Path> args = {L"-X", L"utf8", WPath(worker),
                                                WPath(dump), WPath(path("mods"))};
        for (int i = 0; i < 6; ++i) if (mask & (1 << i)) args.emplace_back(names[i]);
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE log = CreateFileW(WPath(path("build/ultra.log")).c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                 &sa, CREATE_ALWAYS, 0, nullptr);
        if (log != INVALID_HANDLE_VALUE) {
            ultra_pid = texture_win::spawn(python, args, log, WPath(g_root).c_str());
            CloseHandle(log);
        }
#else
        std::vector<std::string> args = {"/usr/bin/env", "-u", "LD_LIBRARY_PATH",
            packaged ? path("build/ultra/build/ultra-python/bin/python3.13") : "python3", "-E", "-s", "-B",
            worker, dump, path("mods")};
        for (int i = 0; i < 6; ++i) if (mask & (1 << i)) args.push_back(names[i]);
        ultra_pid = spawn_logged(args, path("build/ultra.log"), true);
#endif
        }
        ultra_busy = ultra_pid != 0;
        ultra_message = ultra_busy ? "Checking cached textures..." : "Could not start Ultra.";
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("%s", !valid ? "Select an extracted game folder containing romfs and exefs/main." :
        "Reuses verified files. Unselected packs stay installed. Enable or disable each pack below.");
    if (!ultra_message.empty()) ImGui::TextWrapped("%s", ultra_message.c_str());
    ImGui::Separator();
}
