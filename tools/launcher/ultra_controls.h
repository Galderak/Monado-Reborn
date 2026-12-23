// Optional offline Ultra add-on. The standard downloaded worker remains available independently.
#ifdef MONADO_ULTRA
static constexpr bool ultra_on_demand = true;
#else
static constexpr bool ultra_on_demand = false;
#endif
#ifdef MONADO_ULTRA_UNIFIED
static constexpr bool ultra_unified_build = true;
#else
static constexpr bool ultra_unified_build = false;
#endif
static bool ultra_unified() {
    if (ultra_on_demand) return ultra_unified_build;
    const std::string root = exists("build/ultra/ULTRA.txt") ? "build/ultra/" : "";
    return exists((root + "build/texture-model/pack.json").c_str()) &&
           exists((root + "tools/texture_pack/ultra_worker.py").c_str());
}
static constexpr const char *locales[] = {"gb", "gb", "sp", "fr", "ge", "it", "jp", "kr", "cn", "tw", "all"};

static std::string ultra_version() {
    auto root = effective_dump_dir();
    return std::string(ultra_sha) + "-" + std::to_string(SDL_crc32(0, root.data(), root.size()));
}

static bool ultra_ready() {
    if (!ultra_unified() || exists("mods/.ultra-work/resume")) return false;
    int lang = ultra_language ? ultra_language : std::clamp(g.lang, 1, 9);
    for (int i = 0; i < 8; ++i) if (ultra_mask() & (1 << i)) {
        auto folder = path((std::string("mods/zzzzzzz-ultra-") + ultra_names[i]).c_str());
        if (!abs_is_dir(folder + "/textures") ||
            read_line(folder + "/.ultra-ready") != ultra_version() + " " + (i == 6 ? locales[lang] : "-")) return false;
    }
    return true;
}

static constexpr const char *ultra_labels[] = {"Main characters", "World", "NPCs", "Enemies", "Props", "Weapons", "Interface & fonts", "Character materials"};

static int ultra_index(const std::string &name) {
    return ultra_component_index(name.c_str());
}

static int ultra_saved(const char *file, int fallback = 0) {
    int value;
    return sscanf(read_line(path(file)).c_str(), "%d", &value) == 1 && value >= 0 && value <= 255 ? value : fallback;
}

static TextureJob ultra_pid;
static bool ultra_busy;
static int ultra_peak;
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
        if (!failed && !preflight_dump.empty() && !preflight_manage && ultra_ready()
            && ultra_message.rfind("Ultra ready.", 0) == 0 && !exists("mods/.ultra-work/retry"))
            preflight_play = true;
        if (failed) ultra_message = "Ultra generation failed. See build/ultra.log.";
    }
}

static void ultra_controls(bool other_busy) {
    const bool unified = ultra_unified();
    const int full_mask = unified ? 255 : 63;
    const char *selection = unified ? "build/ultra.components" : "build/ultra.selection";
    static int mask = ultra_saved(selection, full_mask) & full_mask;
    static int preset = mask == 255 ? 1 : mask == 193 ? 0 : 2;
    static bool initialized = false;
    if (unified && !initialized) {
        initialized = true;
        if (ultra_configured || !preflight_dump.empty()) {
            mask = ultra_mask();
            preset = ultra_preset - 1;
        }
    }
    ImGui::TextUnformatted("Ultra Textures");
    if (ultra_busy) {
        int units = 0, offset = 0;
        if (ultra_message.rfind("D|", 0) == 0)
            sscanf(ultra_message.c_str(), "D|%d|%n", &units, &offset);
        else if (ultra_message.rfind("P|", 0) == 0)
            offset = 2;
        else
            sscanf(ultra_message.c_str(), "%d|%n", &units, &offset);
        if (unified) {
            units = ultra_message.rfind("D|", 0) == 0 ? units / 20 :
                    ultra_message.rfind("P|", 0) == 0 ? 0 : 50 + units * 95 / 100;
            units = ultra_peak = std::max(ultra_peak, units);
        }
        ImGui::ProgressBar(units / 1000.f, ImVec2(-1, 0));
        ImGui::TextWrapped("%s", ultra_message.c_str()+offset);
        const bool downloading = ultra_message.rfind("D|", 0) == 0;
        if (ImGui::Button(downloading ? "Cancel download" : unified ? "Pause and save progress" : "Stop and keep progress")) texture_command("mods/.ultra-work/stop", false);
        if (!g_texture_error.empty()) ImGui::TextWrapped("%s", g_texture_error.c_str());
        ImGui::Separator();
        return;
    }
    int old = mask, previous_preset = preset;
    if (unified) {
        if (ImGui::RadioButton("Off", preset == -1)) { preset = -1; mask = 0; }
        ImGui::SameLine();
        if (ImGui::RadioButton("Essential", preset == 0)) { preset = 0; mask = 193; }
        ImGui::SameLine();
        if (ImGui::RadioButton("Complete", preset == 1)) { preset = 1; mask = 255; }
        ImGui::SameLine();
        if (ImGui::RadioButton("Custom", preset == 2)) { preset = 2; mask = ultra_custom; }
        if (preset == 0) ImGui::TextWrapped("Interface, fonts, main characters and character materials.");
        if (preset == 1) ImGui::TextWrapped("All components, including the world, NPCs, enemies, props and weapons.");
    }
    if (!unified || preset == 2) {
        if (ImGui::BeginTable("Ultra categories", 3, ImGuiTableFlags_SizingStretchSame)) {
            for (int i = 0; i < (unified ? 8 : 6); ++i) {
                ImGui::TableNextColumn();
                bool enabled = mask & (1 << i);
                if (ImGui::Checkbox(ultra_labels[i], &enabled)) mask ^= 1 << i;
            }
            ImGui::EndTable();
        }
        if (ImGui::SmallButton("Select all")) mask = full_mask;
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear selection")) mask = 0;
    }
    if (unified && (old != mask || previous_preset != preset)) {
        ultra_preset = preset + 1;
        if (preset == 2) ultra_custom = mask;
        for (auto &mod : g_mods) {
            int index = ultra_index(mod.name);
            if (index >= 0) mod.on = (mask & (1 << index)) != 0;
        }
        g_conflicts_dirty = true;
        g_mod_dirty = true;
    }
    if (old != mask) {
        if (FILE *f = xcde_utf8_fopen(path(selection).c_str(), "w")) {
            fprintf(f, "%d\n", mask);
            fclose(f);
        }
    }
    const auto dump = effective_dump_dir();
    const bool packaged = exists("build/ultra/ULTRA.txt");
    const std::string prefix = packaged ? "build/ultra/" : "";
    const auto worker = prefix + "tools/texture_pack/ultra_worker.py";
    bool valid = (unified && is_nup_package(dump)) || (abs_is_dir(dump + "/romfs") && abs_is_file(dump + "/exefs/main"));
    bool fitted = exists("mods/upscaled-textures/summary.json") && abs_is_dir(path("mods/upscaled-textures/textures"));
    if (!unified && (mask & 1) && !fitted) {
        ImGui::TextWrapped("Main characters require the fitted pack. Build it below first or uncheck Main characters.");
        other_busy = true;
    }
    int &language = ultra_language;
    const int game_language = std::clamp(g.lang, 1, 9);
    if (unified && (mask & 64)) {
        auto choices = TL(k_lang_ui, 10);
        std::string automatic = std::string("Game language (") + choices.p[game_language] + ")";
        choices.p[0] = automatic.c_str();
        choices.p[10] = "All languages";
        if (monado_combo("Interface language", &language, choices.p, 11)) {
            g_mod_dirty = true;
        }
        ImGui::TextDisabled("Applies to tutorials, localized artwork and fonts. Shared textures stay installed.");
    }
    int installed = 0;
    if (unified) {
        for (const Mod &m : g_mods) {
            int i = ultra_index(m.name);
            if (m.present && i >= 0) installed |= 1 << i;
        }
        // Rounded estimates for the current model, assuming hard-link support.
        constexpr float gib[] = {2.5f, 4.8f, 1.3f, 0.9f, 0.8f, 0.2f, 5.5f, 1.5f};
        float size = 0;
        for (int i = 0; i < 8; ++i) if (mask & (1 << i)) size += (i == 6 && language != 10) ? 2.0f : gib[i];
        ImGui::Text("Estimated size  %.1f GiB + 3 GiB temporary", size);
        if (mask & 63) {
            ensure_adapters();
            auto gpu = xcde_gpu_preference(adapters, adapter_count, g.gpu_uuid, g.gpu_index);
            ImGui::TextWrapped("Vulkan GPU (launcher)  %s", gpu ? gpu->name : "Automatic");
        }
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
        const bool cached = abs_is_file(path("build/ultra-cache/") + ultra_sha + ".tar.gz");
        if (unified && cached)
            ImGui::TextDisabled("Worker cached locally. Noncommercial use only.");
        if (!cached)
            ImGui::TextWrapped("Downloads the Ultra worker from GitHub on first use (%llu MiB). Noncommercial use only.",
                (strtoull(ultra_bytes, nullptr, 10) + 1048575ULL) / 1048576ULL);
    }
    if (!ready) ImGui::TextWrapped("Ultra installation incomplete. Extract the full add-on again.");
    other_busy |= !ready;
    int request = 0;
    ImGui::BeginDisabled(other_busy || pc_running() || gc_running());
    ImGui::BeginDisabled(!valid);
    ImGui::BeginDisabled(!mask);
    if (ImGui::Button(unified ? "Generate Ultra Textures" : "Generate selected textures")) request = mask;
    ImGui::EndDisabled();
    if (unified) {
        int resume = ultra_saved("mods/.ultra-work/resume");
        int retry = ultra_saved("mods/.ultra-work/retry");
        if (resume) {
            ImGui::SameLine();
            if (ImGui::Button("Resume")) request = resume;
        }
        if (retry) {
            ImGui::SameLine();
            if (ImGui::Button("Retry failed textures")) request = retry;
        }
    }
    ImGui::EndDisabled();
    if (unified && installed && preflight_manage) ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    if (unified && installed && ImGui::CollapsingHeader("Installed  /  Manage components")) {
        ImGui::PushID("installed");
        ImGui::TextWrapped("Ultra loads after other mods and takes priority where files overlap.");
        auto changed = [&](int bits, bool on) {
            if (!preflight_dump.empty()) {
                ultra_set_components(bits, on);
                mask = ultra_mask();
                preset = ultra_preset - 1;
            }
            sync_mod_order();
        };
        bool enabled = false;
        for (auto &m : g_mods) if (m.present && ultra_index(m.name) >= 0) enabled |= m.on;
        if (ImGui::Checkbox("Enable Ultra Textures", &enabled)) {
            for (auto &m : g_mods) if (m.present && ultra_index(m.name) >= 0) m.on = enabled;
            changed(installed, enabled);
        }
        for (auto &m : g_mods) {
            int i = ultra_index(m.name);
            if (m.present && i >= 0 && ImGui::Checkbox(ultra_labels[i], &m.on)) changed(1 << i, m.on);
        }
        ImGui::BeginDisabled(!valid);
        if (ImGui::Button("Repair")) request = installed;
        ImGui::SameLine();
        if (ImGui::Button("Update")) request = installed | mask;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Verify installed components and add selected ones using this launcher's worker.");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Uninstall")) ImGui::OpenPopup("Uninstall Ultra?");
        if (ImGui::BeginPopupModal("Uninstall Ultra?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Remove managed textures and character bases? Legacy packs are preserved.");
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (ImGui::Button("Remove generated files")) { request = 256; ImGui::CloseCurrentPopup(); }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (request) {
        if (unified && request == mask && ultra_preset != preset + 1) {
            ultra_preset = preset + 1;
            g_mod_dirty = true;
        }
        if (request == 256) { ultra_preset = 0; preset = -1; mask = 0; g_mod_dirty = true; }
        ultra_peak = 0;
        const int mask = request;
        texture_command("mods/.ultra-work/stop", true);
        std::string previous, previous_version;
        bool had_version = env_get_u8("XCDE_ULTRA_VERSION", previous_version);
        env_set_u8("XCDE_ULTRA_VERSION", ultra_version());
        const bool localized = unified && (mask & 64);
        const bool had_language = localized && env_get_u8("XCDE_ULTRA_LANGUAGE", previous);
        if (localized) env_set_u8("XCDE_ULTRA_LANGUAGE", locales[language ? language : game_language]);
        if (ultra_on_demand) {
            ultra_pid = texture_worker(("ultra-" + std::to_string(mask)).c_str());
        } else {
#ifdef _WIN32
        std::vector<texture_win::Path> args = {L"-X", L"utf8", WPath(worker),
                                                WPath(dump), WPath(path("mods"))};
        if (unified) {
            args.emplace_back(L"--mask");
            args.emplace_back(std::to_wstring(mask));
        } else {
            for (int i = 0; i < 6; ++i) if (mask & (1 << i)) args.emplace_back(ultra_names[i]);
        }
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
        if (unified) {
            args.push_back("--mask");
            args.push_back(std::to_string(mask));
        } else {
            for (int i = 0; i < 6; ++i) if (mask & (1 << i)) args.push_back(ultra_names[i]);
        }
        ultra_pid = spawn_logged(args, path("build/ultra.log"), true);
#endif
        }
        if (had_version) env_set_u8("XCDE_ULTRA_VERSION", previous_version);
        else env_unset_u8("XCDE_ULTRA_VERSION");
        if (localized) {
            if (had_language) env_set_u8("XCDE_ULTRA_LANGUAGE", previous);
            else env_unset_u8("XCDE_ULTRA_LANGUAGE");
        }
        ultra_busy = ultra_pid != 0;
        ultra_message = ultra_busy ? "Checking cached textures..." : "Could not start Ultra.";
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("%s", !valid ? "Select an extracted game folder or uncompressed .nup." :
        unified ? "Verified files are reused. Unselected components stay installed." :
        "Reuses verified files. Unselected packs stay installed. Enable or disable each pack below.");
    if (unified && ultra_message.empty() && exists("mods/.ultra-work/status")) {
        auto report = read_line(path("mods/.ultra-work/status"));
        if (report.find('|') == std::string::npos) ultra_message = report;
    }
    if (!ultra_message.empty()) ImGui::TextWrapped("%s", ultra_message.c_str());
    ImGui::Separator();
}
