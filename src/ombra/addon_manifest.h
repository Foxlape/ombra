// Add-on manifests (addon.json) and the installed add-ons folder.
//
// An add-on is a folder, `<data_dir>\addons\<id>\<version>\`, holding addon.json and its files.
// Ombra reads every manifest at start and nothing else: an installed add-on costs nothing until one
// of its triggers fires. Everything a manifest declares (name, access, what it adds) can be shown
// without starting the add-on.
//
// Parsing is strict where a field decides what runs or what is allowed (id, entry, scopes,
// triggers, access): an unknown value refuses the whole manifest rather than guessing. Fields this
// Ombra doesn't know are ignored, so a newer manifest still loads where it asks for nothing new.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ombra {

// Longest add-on id. Its AppContainer profile name (addon_launch.h) is a prefix, the id and an
// instance suffix, and Windows caps that name at 64 characters.
inline constexpr size_t kAddonIdMaxChars = 40;
// A manifest larger than this is refused unread.
inline constexpr uint64_t kAddonManifestMaxBytes = 64 * 1024;

struct AddonVersion {
    uint32_t major = 0, minor = 0, patch = 0;
    friend auto operator<=>(const AddonVersion&, const AddonVersion&) = default;
};
// "MAJOR.MINOR.PATCH", each a plain decimal number without leading zeros (semver's core).
std::optional<AddonVersion> ParseAddonVersion(const std::string& text);
std::string                 AddonVersionText(const AddonVersion& v);

// Lowercase ASCII letters and digits in parts joined by single dots or hyphens, 1 to
// kAddonIdMaxChars: "motion-blur", "ombra.league".
bool ValidAddonId(const std::string& id);

// What an add-on may do through its connection. The first four are the public API's (spec-app-api
// "Scopes"); the rest are add-on only.
enum class AddonScope : uint32_t {
    kClips      = 1u << 0,  // save clips
    kRecording  = 1u << 1,  // start/stop its own recordings, markers
    kObserve    = 1u << 2,  // status and events
    kControl    = 1u << 3,  // Instant Replay on/off
    kClipRead   = 1u << 4,  // read the clip it was started for
    kClipWrite  = 1u << 5,  // write a clip derived from it
    kProgress   = 1u << 6,  // report progress on a toast Ombra owns
};
using AddonScopes = uint32_t;  // AddonScope bits
const char* AddonScopeName(AddonScope scope);
inline bool HasScope(AddonScopes set, AddonScope s) { return (set & static_cast<uint32_t>(s)) != 0; }

enum class AddonAccess {
    kConfined,  // AppContainer (default)
    kFull,      // a normal process with the user's rights
};

// What starts the add-on. Nothing else ever does.
enum class AddonTrigger : uint32_t {
    kClipAction = 1u << 0,  // the user picked one of its clip actions
    kClipSaved  = 1u << 1,  // a clip was saved
    kGame       = 1u << 2,  // one of its games is running
};
using AddonTriggers = uint32_t;
inline bool HasTrigger(AddonTriggers set, AddonTrigger t) { return (set & static_cast<uint32_t>(t)) != 0; }

struct AddonClipAction {
    std::string id;     // ValidAddonId's rules
    std::string title;  // what the clip's menu shows
};

struct AddonManifest {
    std::string                  id;
    std::string                  name;
    AddonVersion                 version;
    std::string                  author;
    std::string                  description;
    int                          api = 0;      // lowest Ombra API version it needs
    std::string                  entry;        // the exe, relative to its folder, '\' separated
    AddonScopes                  scopes = 0;
    AddonAccess                  access = AddonAccess::kConfined;
    AddonTriggers                triggers = 0;
    std::vector<AddonClipAction> clip_actions;  // non-empty exactly when kClipAction
    std::vector<std::string>     games;         // non-empty exactly when kGame
};

// Parses addon.json's text. nullopt with `error` set (one plain sentence) when it isn't a valid
// manifest. Skins (`"type":"skin"`) are refused for now: nothing reads them yet.
std::optional<AddonManifest> ParseAddonManifest(const std::string& text, std::string& error);

// Reads and parses `<dir>\addon.json`, as ParseAddonManifest.
std::optional<AddonManifest> ReadAddonManifest(const std::wstring& dir, std::string& error);

struct InstalledAddon {
    AddonManifest manifest;
    std::wstring  dir;         // <root>\<id>\<version>; a developer's add-on: its copy (addon_dev.h)
    std::wstring  entry_path;  // dir + '\' + entry
    std::wstring  dev_source;  // a developer's add-on: the folder it is linked to; else empty
};

// The add-ons under `root` (`<root>\<id>\<version>\addon.json`), the highest valid version of
// each id, sorted by id. A folder whose manifest is invalid, names another id or version than its
// folders, or needs a newer API than `api_max` is skipped with a log line. A missing root is no
// add-ons.
std::vector<InstalledAddon> ScanAddons(const std::wstring& root, int api_max);

// `<data_dir>\addons`, or empty when data_dir is unresolvable.
std::wstring AddonsRoot();

}  // namespace ombra
