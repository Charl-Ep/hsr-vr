#pragma once

#include <hksr_vr/VrSettings.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace hksr::vr {

// Persistent INI store co-located beside the executable (<exe_dir>\hksr-vr-settings.ini)
// for easy user editing, with human-readable enum names (legacy numeric compatible),
// debounced atomic writes, external-edit hot-reload, and per-key validation fallback.
class SettingsStore {
  public:
    explicit SettingsStore(std::filesystem::path file_path = DefaultSettingsPath());

    static std::filesystem::path DefaultSettingsPath(const wchar_t* filename = L"hksr-vr-settings.ini");

    const std::filesystem::path& FilePath() const noexcept { return path_; }
    bool FileExists() const noexcept { return QueryFileStamp(path_).exists; }

    // Loads settings from disk. Missing, empty, or mid-write files return false without clobbering state.
    // Records observed file metadata so subsequent PollExternalReload only fires on genuine external changes.
    bool Load(VrSettings& out) const;

    // Immediately writes settings atomically via temp file + MoveFileExW(REPLACE_EXISTING).
    // Updates observed file metadata so self-writes never trigger an external reload.
    bool SaveAtomic(const VrSettings& settings) const;

    // Marks settings dirty for debounced disk persistence (e.g. 400ms after last VR panel tweak).
    void MarkDirty(const VrSettings& settings, std::uint64_t now_ms);
    // Flushes pending writes after debounce; if the file changed externally in the meantime, merges
    // locally mutated fields onto the external snapshot and (when io_merged_out != nullptr) writes it back,
    // returning true when io_merged_out received externally modified keys.
    bool Tick(std::uint64_t now_ms, VrSettings* io_merged_out = nullptr);
    void FlushNow();

    // Checks if an external editor modified the INI on disk (throttled to poll_interval_ms, skipped while dirty).
    // Returns true and updates io_settings ONLY when a valid external change was reloaded.
    bool PollExternalReload(VrSettings& io_settings, std::uint64_t now_ms,
                            std::uint64_t poll_interval_ms = 500u);

  private:
    struct FileStamp {
        bool exists = false;
        std::uint64_t write_time = 0;
        std::uint64_t file_size = 0;
        bool operator==(const FileStamp& o) const noexcept {
            return exists == o.exists && write_time == o.write_time && file_size == o.file_size;
        }
        bool operator!=(const FileStamp& o) const noexcept { return !(*this == o); }
    };

    static FileStamp QueryFileStamp(const std::filesystem::path& p) noexcept;
    static VrSettings MergeLocalDiffOntoDisk(const VrSettings& base, const VrSettings& local,
                                             const VrSettings& disk) noexcept;

    std::filesystem::path path_;
    mutable FileStamp observed_stamp_{};
    mutable VrSettings synced_{};
    mutable bool has_synced_ = false;
    std::uint64_t last_poll_ms_ = 0;
    bool dirty_ = false;
    std::uint64_t dirty_since_ms_ = 0;
    VrSettings pending_{};
};

} // namespace hksr::vr
