#include <stdinclude.hpp>
#include "modelBundles.hpp"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <span>
#include <chrono>
#include <optional>

namespace model_bundles {
namespace {
    namespace fs = std::filesystem;
    using Bytes = std::span<const unsigned char>;
    // Unity 6 passes a ManagedSpanWrapper by reference for both strings and byte arrays.
    struct Span { const void* begin; int length; };
    using FileLoad = void* (*)(const Span*, uint32_t, uint64_t);
    using MemoryLoad = void* (*)(const Span*, uint32_t);
    FileLoad loadFile;
    MemoryLoad loadMemory, loadMemoryAsync;

    using Json = nlohmann::json;
    constexpr auto tag = "[SCSP ModelOverride]";
    struct Edit {
        std::string label;
        std::vector<unsigned char> data;
    };
    // Immutable after startup. Both file and memory loads use the same CAB identity.
    using Edits = std::unordered_map<std::string, Edit>;
    Edits edits;

    std::vector<unsigned char> Read(const fs::path& path, size_t offset, size_t size) {
        std::ifstream file(path, std::ios::binary);
        std::vector<unsigned char> bytes(size);
        if (!file.seekg(offset).read(reinterpret_cast<char*>(bytes.data()), size)) return {};
        return bytes;
    }

    // Match Unity's own serialized file name (CAB-...), not a digest of either
    // the edited file or the game request. Only unpack the small directory block.
    constexpr size_t maxHeader = 512, maxTable = 256 * 1024;
    bool Directory(Bytes input, std::span<unsigned char> output) {
        // UnityFS uses raw LZ4/LZ4HC blocks, with overlapping match copies.
        size_t in = 0, out = 0;
        auto length = [&](size_t n) {
            if (n == 15) {
                while (in < input.size()) {
                    const auto b = input[in++];
                    n += b;
                    if (b != 255) return n;
                }
                return maxTable + 1;
            }
            return n;
        };
        while (in < input.size()) {
            const auto token = input[in++];
            const auto literals = length(token >> 4);
            if (literals > input.size() - in || literals > output.size() - out) return false;
            memcpy(output.data() + out, input.data() + in, literals);
            in += literals;
            out += literals;
            if (in == input.size()) return out == output.size();
            if (input.size() - in < 2) return false;
            const size_t offset = input[in] | (input[in + 1] << 8);
            in += 2;
            const auto match = length(token & 15) + 4;
            if (!offset || offset > out || match > output.size() - out) return false;
            for (size_t n = 0; n < match; ++n, ++out) output[out] = output[out - offset];
        }
        return false;
    }

    uint64_t Number(Bytes bytes) {
        uint64_t value = 0;
        for (auto byte : bytes) value = (value << 8) | byte;
        return value;
    }

    std::string AssetName(Bytes bytes, uint64_t size, std::ifstream* file = nullptr) {
        if (bytes.size() < 12 || memcmp(bytes.data(), "UnityFS\0", 8)) return {};
        auto header = bytes.first(std::min<size_t>(bytes.size(), maxHeader)).subspan(12);
        for (int i = 0; i < 2; ++i) {
            auto end = std::find(header.begin(), header.end(), 0);
            if (end == header.end()) return {};
            header = header.subspan(end - header.begin() + 1);
        }
        if (header.size() < 20 || Number(header.first(8)) != size) return {};
        const auto packed = Number(header.subspan(8, 4));
        const auto unpacked = Number(header.subspan(12, 4));
        const auto flags = Number(header.subspan(16, 4));
        if (!packed || packed > maxTable || unpacked < 48 || unpacked > maxTable) return {};
        size_t start = header.data() - bytes.data() + 20;
        if (Number(bytes.subspan(8, 4)) >= 7) start = (start + 15) & ~size_t(15);
        if (start > size || packed > size - start) return {};
        if (flags & 128) start = size - packed;
        std::vector<unsigned char> block;
        Bytes table;
        if (start <= bytes.size() && packed <= bytes.size() - start) {
            table = bytes.subspan(start, packed);
        } else {
            if (!file) return {};
            // The bundle ends at EOF even when Unity skips a leading file prefix.
            block.resize(packed);
            if (!file->seekg(-std::streamoff(size - start), std::ios::end)
                     .read(reinterpret_cast<char*>(block.data()), packed)) return {};
            table = block;
        }
        std::vector<unsigned char> scratch;
        const auto codec = flags & 63;
        if (codec == 2 || codec == 3) {
            scratch.resize(unpacked);
            if (!Directory(table, scratch)) return {};
            table = scratch;
        } else if (codec || packed != unpacked) return {};
        const auto count = Number(table.subspan(16, 4));
        if (!count || count > (table.size() - 24) / 10) return {};
        table = table.subspan(20 + 10 * count);
        auto entries = Number(table.first(4));
        table = table.subspan(4);
        while (entries-- && table.size() > 20) {
            table = table.subspan(20);
            const auto end = std::find(table.begin(), table.end(), 0);
            if (end == table.end()) break;
            const auto length = end - table.begin();
            if (length == 36 && !memcmp(table.data(), "CAB-", 4))
                return std::string(reinterpret_cast<const char*>(table.data()), length);
            table = table.subspan(length + 1);
        }
        return {};
    }

    const Edit* Match(Bytes source, uint64_t size = 0, std::ifstream* file = nullptr) {
        try {
            auto it = edits.find(AssetName(source, size ? size : source.size(), file));
            return it == edits.end() ? nullptr : &it->second;
        } catch (const std::exception&) {
            return nullptr;
        }
    }

    void* Replace(const Edit& edit, MemoryLoad loader, bool async) {
        Span replacement{edit.data.data(), int(edit.data.size())};
        auto result = loader(&replacement, 0);
        const char* status = result ? (async ? "Async request accepted" : "Loaded") : "Rejected, using original";
        printf("%s %s: %s\n", tag, status, edit.label.c_str());
        return result;
    }

    void* FromFile(const Span* path, uint32_t crc, uint64_t offset) {
        const Edit* edit = nullptr;
        if (path && path->begin && path->length > 0 && !crc && offset <= 4) {
            try {
                fs::path name(std::wstring_view(static_cast<const wchar_t*>(path->begin), path->length));
                const auto size = fs::file_size(name);
                if (size > offset) {
                    const auto length = size - offset;
                    std::ifstream file(name, std::ios::binary);
                    unsigned char header[maxHeader];
                    const auto count = std::min<uint64_t>(length, maxHeader);
                    if (file.seekg(offset).read(reinterpret_cast<char*>(header), count))
                        edit = Match({header, count}, length, &file);
                }
            } catch (const std::exception&) {} // Unity also accepts non-filesystem paths.
        }
        if (edit) {
            if (auto result = Replace(*edit, loadMemory, false)) return result;
        }
        return loadFile(path, crc, offset);
    }

    template<MemoryLoad& Original>
    void* FromMemory(const Span* bytes, uint32_t crc) {
        if (bytes && bytes->begin && bytes->length > 0 && !crc) {
            if (auto edit = Match({static_cast<const unsigned char*>(bytes->begin), size_t(bytes->length)})) {
                if (auto result = Replace(*edit, Original, &Original == &loadMemoryAsync)) return result;
            }
        }
        return Original(bytes, crc);
    }

    template<class Loader>
    bool Hook(const char* name, Loader hook, Loader& original) {
        auto target = il2cpp_resolve_icall(name);
        if (target && MH_CreateHook(target, hook, reinterpret_cast<void**>(&original)) == MH_OK) {
            if (MH_EnableHook(target) == MH_OK) return true;
            MH_RemoveHook(target);
        }
        printf("%s Hook unavailable: %s\n", tag, name);
        return false;
    }

    void Require(bool valid, const char* reason) {
        if (!valid) throw std::runtime_error(reason);
    }

    std::string Text(const Json& obj, const char* field) {
        auto value = obj.at(field).get<std::string>();
        Require(!value.empty() && value.find('\0') == std::string::npos, field);
        return value;
    }

    fs::path File(const fs::path& folder, const std::string& relative) {
        Require(relative.find_first_of("\\:") == std::string::npos && relative.find('\0') == std::string::npos,
                "invalid path");
        const auto path = fs::u8path(relative);
        Require(!path.has_root_path() && (path.parent_path().empty() || path.parent_path() == "textures"),
                "expected a relative model path");
        const auto file = folder / path;
        Require(fs::is_regular_file(file) && fs::canonical(file) == file, "missing file or link outside model");
        return file;
    }

    // Only descend into real directories. Windows junctions can lead outside
    // the override root or back to an ancestor.
    std::vector<fs::path> Discover(const fs::path& root) {
        std::vector<fs::path> folders;
        std::vector<fs::path> todo{root};
        while (!todo.empty()) {
            auto dir = std::move(todo.back());
            todo.pop_back();
            std::error_code error;
            for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
                const auto& path = it->path();
                if (dir != root && path.filename() == L"metadata.json") {
                    folders.push_back(dir);
                } else if (it->is_directory(error)) {
                    const auto attributes = GetFileAttributesW(path.c_str());
                    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
                        todo.push_back(path);
                }
            }
            if (error) printf("%s Cannot scan %ls: %s\n", tag, dir.c_str(), error.message().c_str());
        }
        std::sort(folders.begin(), folders.end());
        return folders;
    }

    struct TrackedFile {
        fs::path path;
        fs::file_time_type stamp = fs::last_write_time(path);

        void Verify() const {
            Require(fs::is_regular_file(path) && fs::canonical(path) == path
                    && fs::last_write_time(path) == stamp, "file changed during preparation");
        }
    };

    struct Input {
        TrackedFile file;
        std::string relative, member;
        size_t job = std::string::npos;
    };

    struct Model {
        std::string name;
        TrackedFile metadata;
        std::optional<TrackedFile> archive;
        std::vector<Input> inputs;
    };

    Model Collect(const fs::path& root, const fs::path& folder) {
        Require(!fs::exists(folder / "metadata.lock"), "export in progress");
        const auto name = folder.lexically_relative(root).generic_u8string();
        Model model{{name.begin(), name.end()}, {File(folder, "metadata.json")}};
        std::ifstream file(model.metadata.path, std::ios::binary);
        const auto metadata = Json::parse(file);
        for (const auto group : {"parts", "textures"}) {
            const auto& entries = metadata.at(group);
            Require(entries.is_object(), "invalid parts or textures");
            const bool mesh = std::string_view(group) == "parts";
            for (const auto& [key, item] : entries.items()) {
                const auto relative = Text(item, "path");
                try {
                    const auto path = File(folder, relative);
                    Input input{{path}, relative};
                    if (path.extension() != ".unity3d") {
                        Require(path.extension() == (mesh ? ".blend" : ".png"), "unsupported file type");
                        if (!model.archive) model.archive = TrackedFile{File(folder, "source.scsp")};
                        input.member = mesh ? "parts/" + key : key;
                        Require(!key.empty(), "empty archive key");
                    }
                    model.inputs.push_back(std::move(input));
                } catch (const std::exception& e) {
                    throw std::runtime_error(relative + ": " + e.what());
                }
            }
        }
        Require(!model.inputs.empty(), "no recorded inputs");
        return model;
    }

    // Always start the companion beside the game, never a program from the index
    // or a script supplied by a model. One offline process covers the whole scan.
    bool RunConverter(const fs::path& batch) {
        std::wstring module(32768, L'\0');
        const auto n = GetModuleFileNameW(nullptr, module.data(), DWORD(module.size()));
        if (!n || n >= module.size()) return false;
        module.resize(n);
        const auto game = fs::path(module).parent_path();
        const auto tool = game / "scsp-models.exe";
        if (!fs::is_regular_file(tool) || fs::canonical(tool) != fs::canonical(game) / "scsp-models.exe")
            return false;
        auto args = L"\"" + tool.wstring() + L"\" --prepare \"" + batch.wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        const auto job = CreateJobObjectW(nullptr, nullptr);
        if (!job) return false;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
            || !CreateProcessW(tool.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                               nullptr, game.c_str(), &startup, &process)) {
            CloseHandle(job);
            return false;
        }
        // The launcher must not spawn uv or Python before the job owns it.
        const bool assigned = AssignProcessToJobObject(job, process.hProcess) != FALSE;
        const bool started = assigned && ResumeThread(process.hThread) == 1;
        CloseHandle(process.hThread);
        DWORD code = 1;
        const bool exited = started && WaitForSingleObject(process.hProcess, 90000) == WAIT_OBJECT_0;
        const bool success = exited && GetExitCodeProcess(process.hProcess, &code) && code == 0;
        const bool stopping = !success && assigned && TerminateJobObject(job, 1);
        if (!exited) {
            if (!stopping) TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
        }
        CloseHandle(process.hProcess);
        if (stopping) {
            // Give descendants a bounded interval to release the batch files.
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            for (int i = 0; i < 100; ++i) {
                if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr)
                    || !info.ActiveProcesses) break;
                Sleep(10);
            }
        }
        CloseHandle(job);
        return success;
    }

    struct Batch {
        fs::path folder;
        ~Batch() {
            std::error_code error;
            if (!folder.empty()) fs::remove_all(folder, error);
        }
        bool Prepare(const fs::path& root, const Json& jobs) {
            if (jobs.empty()) return true;
            const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto dir = root / (".prepare-" + std::to_string(nonce));
            if (!fs::create_directory(dir)) return false;
            folder = dir;
            std::ofstream file(dir / "request.json", std::ios::binary);
            file << jobs.dump();
            file.close();
            return file && RunConverter(dir);
        }
    };

    void Stage(Edits& pending, const Input& input, const std::string& label, const fs::path& batch) {
        auto file = input.file.path;
        if (input.job != std::string::npos) {
            Require(!batch.empty(), "converter unavailable");
            const auto name = std::to_string(input.job);
            if (fs::exists(batch / (name + ".error"))) {
                std::ifstream error(File(batch, name + ".error"));
                std::string reason;
                std::getline(error, reason);
                throw std::runtime_error(reason);
            }
            file = File(batch, name + ".bin");
        }
        const auto length = fs::file_size(file);
        Require(length && length <= INT_MAX, "invalid bundle length");
        auto data = Read(file, 0, length);
        input.file.Verify();
        const auto cab = AssetName(data, length);
        Require(!cab.empty(), "cannot identify Unity asset");
        if (auto it = edits.find(cab); it != edits.end()) {
            if (it->second.data != data)
                throw std::runtime_error("conflicting shared asset with " + it->second.label);
            return;
        }
        auto [it, inserted] = pending.try_emplace(cab, label, std::move(data));
        Require(inserted || it->second.data == data, "conflicting assets in model");
    }

    void Register(const Model& model, const fs::path& batch) {
        Edits pending;
        for (const auto& input : model.inputs) {
            try {
                Stage(pending, input, model.name + " / " + input.relative, batch);
            } catch (const std::exception& e) {
                throw std::runtime_error(input.relative + ": " + e.what());
            }
        }
        if (model.archive) model.archive->Verify();
        model.metadata.Verify();
        Require(!fs::exists(model.metadata.path.parent_path() / "metadata.lock"), "export in progress");
        edits.merge(pending);
    }
}

void Install() {
    if (!il2cpp_resolve_icall) return;
    try {
        if (!fs::exists(g_model_override_path)) return;
        const auto root = fs::canonical(g_model_override_path);
        Json jobs = Json::array();
        std::vector<Model> models;
        for (const auto& folder : Discover(root)) {
            try {
                auto model = Collect(root, folder);
                for (auto& input : model.inputs) {
                    if (input.member.empty()) continue;
                    input.job = jobs.size();
                    jobs.push_back({model.name, input.relative, input.member});
                }
                models.push_back(std::move(model));
            } catch (const std::exception& e) {
                printf("%s Skipped %ls: %s\n", tag, folder.c_str(), e.what());
            }
        }
        Batch batch;
        bool prepared = false;
        try {
            prepared = batch.Prepare(root, jobs);
        } catch (const std::exception& e) {
            printf("%s Preparation failed: %s\n", tag, e.what());
        }
        if (!prepared) printf("%s Preparation incomplete. Checking for complete models.\n", tag);
        for (const auto& model : models) {
            try {
                Register(model, batch.folder);
                printf("%s Ready: %s (%zu files)\n", tag, model.name.c_str(), model.inputs.size());
            } catch (const std::exception& e) {
                printf("%s Skipped %s: %s\n", tag, model.name.c_str(), e.what());
            }
        }
    } catch (const std::exception& e) {
        edits.clear();
        printf("%s Cannot scan %ls: %s\n", tag, g_model_override_path.c_str(), e.what());
        return;
    }
    if (edits.empty()) return;
    if (Hook("UnityEngine.AssetBundle::LoadFromMemory_Internal_Injected", FromMemory<loadMemory>, loadMemory))
        Hook("UnityEngine.AssetBundle::LoadFromFile_Internal_Injected", FromFile, loadFile);
    Hook("UnityEngine.AssetBundle::LoadFromMemoryAsync_Internal_Injected", FromMemory<loadMemoryAsync>, loadMemoryAsync);
}
}
