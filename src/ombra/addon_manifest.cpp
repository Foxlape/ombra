#include "ombra/addon_manifest.h"

#include "ombra/app_name.h"
#include "ombra/json.h"
#include "ombra/log.h"
#include "ombra/paths.h"
#include "ombra/util.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string_view>

namespace ombra {

namespace {

namespace fs = std::filesystem;

constexpr size_t kDescriptionMaxBytes = 500;
constexpr size_t kEntryMaxChars       = 200;
constexpr size_t kGameMaxChars        = 260;
constexpr size_t kListMax             = 32;  // clip actions, games

struct ScopeName {
    AddonScope  scope;
    const char* name;
};
constexpr ScopeName kScopeNames[] = {
    {AddonScope::kClips, "clips"},          {AddonScope::kRecording, "recording"},
    {AddonScope::kObserve, "observe"},      {AddonScope::kControl, "control"},
    {AddonScope::kClipRead, "clip_read"},   {AddonScope::kClipWrite, "clip_write"},
    {AddonScope::kProgress, "progress"},
};

struct TriggerName {
    AddonTrigger trigger;
    const char*  name;
};
constexpr TriggerName kTriggerNames[] = {
    {AddonTrigger::kClipAction, "clip_action"},
    {AddonTrigger::kClipSaved, "clip_saved"},
    {AddonTrigger::kGame, "game"},
};

bool IsLowerAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

// A string field: absent -> "" (nullopt with `error` when required); wrong type -> nullopt with `error`.
std::optional<std::string> StringOf(const JsonValue& root, const char* key, std::string& error, bool required) {
    const JsonValue* v = root.Find(key);
    if (!v) {
        if (required) error = std::string("\"") + key + "\" is missing";
        return required ? std::nullopt : std::optional<std::string>(std::string());
    }
    if (v->type != JsonValue::Type::String) {
        error = std::string("\"") + key + "\" must be a string";
        return std::nullopt;
    }
    return v->str;
}

// A relative path inside the add-on's folder to an .exe: printable ASCII, no drive, no "." or ".."
// parts, no empty parts. '/' becomes '\'.
std::optional<std::string> NormalizeEntry(std::string entry) {
    if (entry.empty() || entry.size() > kEntryMaxChars) return std::nullopt;
    for (char& c : entry) {
        if (c == '/') c = '\\';
        if (c < 0x20 || c > 0x7e) return std::nullopt;
        if (std::string_view(":*?\"<>|").find(c) != std::string_view::npos) return std::nullopt;
    }
    size_t start = 0;
    for (;;) {
        const size_t end  = entry.find('\\', start);
        const std::string part = entry.substr(start, end == std::string::npos ? std::string::npos : end - start);
        // Windows drops trailing dots and spaces from names, so "x." would reach another file.
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ' ||
            part.front() == ' ')
            return std::nullopt;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (entry.size() < 5) return std::nullopt;
    std::string ext = entry.substr(entry.size() - 4);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".exe") return std::nullopt;
    return entry;
}

std::string ReadSmallFile(const std::wstring& path, bool& ok) {
    ok = false;
    std::error_code ec;
    const uintmax_t size = fs::file_size(path, ec);
    if (ec || size > kAddonManifestMaxBytes) return {};
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in) return {};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ok = !in.bad();
    return text;
}

}  // namespace

std::optional<AddonVersion> ParseAddonVersion(const std::string& text) {
    uint32_t parts[3]{};
    size_t   i = 0;
    for (int n = 0; n < 3; ++n) {
        if (n > 0) {
            if (i >= text.size() || text[i] != '.') return std::nullopt;
            ++i;
        }
        const size_t start = i;
        uint64_t     value = 0;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            value = value * 10 + static_cast<uint64_t>(text[i] - '0');
            if (value > 0xFFFFFFFFull) return std::nullopt;
            ++i;
        }
        if (i == start || (i - start > 1 && text[start] == '0')) return std::nullopt;
        parts[n] = static_cast<uint32_t>(value);
    }
    if (i != text.size()) return std::nullopt;
    return AddonVersion{parts[0], parts[1], parts[2]};
}

std::string AddonVersionText(const AddonVersion& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

bool ValidAddonId(const std::string& id) {
    if (id.empty() || id.size() > kAddonIdMaxChars) return false;
    bool after_separator = true;  // the start counts: no leading separator
    for (char c : id) {
        if (IsLowerAlnum(c)) {
            after_separator = false;
        } else if (c == '.' || c == '-') {
            if (after_separator) return false;
            after_separator = true;
        } else {
            return false;
        }
    }
    return !after_separator;
}

const char* AddonScopeName(AddonScope scope) {
    for (const ScopeName& s : kScopeNames)
        if (s.scope == scope) return s.name;
    return "?";
}

std::optional<AddonManifest> ParseAddonManifest(const std::string& text, std::string& error) {
    JsonValue root;
    try {
        root = ParseJson(text);
    } catch (const std::string& err) {
        error = "not valid JSON: " + err;
        return std::nullopt;
    }
    if (root.type != JsonValue::Type::Object) {
        error = "the manifest must be a JSON object";
        return std::nullopt;
    }

    AddonManifest m;
    const std::optional<std::string> type = StringOf(root, "type", error, false);
    if (!type) return std::nullopt;
    if (*type == "skin") {
        error = "skins aren't supported yet";
        return std::nullopt;
    }
    if (!type->empty() && *type != "addon") {
        error = "\"type\" must be \"addon\" or \"skin\"";
        return std::nullopt;
    }

    const std::optional<std::string> id = StringOf(root, "id", error, true);
    if (!id) return std::nullopt;
    if (!ValidAddonId(*id)) {
        error = "\"id\" must be 1-" + std::to_string(kAddonIdMaxChars) +
                " lowercase letters and digits, in parts joined by single dots or hyphens";
        return std::nullopt;
    }
    m.id = *id;

    const std::optional<std::string> name = StringOf(root, "name", error, true);
    if (!name) return std::nullopt;
    if (!ValidAppName(*name)) {
        error = "\"name\" must be 1-64 bytes of visible UTF-8 without spaces at the ends";
        return std::nullopt;
    }
    m.name = *name;

    const std::optional<std::string> version = StringOf(root, "version", error, true);
    if (!version) return std::nullopt;
    const std::optional<AddonVersion> parsed_version = ParseAddonVersion(*version);
    if (!parsed_version) {
        error = "\"version\" must be MAJOR.MINOR.PATCH";
        return std::nullopt;
    }
    m.version = *parsed_version;

    const std::optional<std::string> author = StringOf(root, "author", error, true);
    if (!author) return std::nullopt;
    if (!ValidAppName(*author)) {
        error = "\"author\" must be 1-64 bytes of visible UTF-8 without spaces at the ends";
        return std::nullopt;
    }
    m.author = *author;

    const std::optional<std::string> description = StringOf(root, "description", error, false);
    if (!description) return std::nullopt;
    if (description->size() > kDescriptionMaxBytes) {
        error = "\"description\" is longer than " + std::to_string(kDescriptionMaxBytes) + " bytes";
        return std::nullopt;
    }
    m.description = *description;

    const JsonValue* api = root.Find("api");
    if (!api || api->type != JsonValue::Type::Number || !(api->num >= 1 && api->num <= 1e6) ||
        api->num != static_cast<double>(static_cast<int>(api->num))) {
        error = "\"api\" must be the lowest Ombra API version the add-on needs, a whole number from 1";
        return std::nullopt;
    }
    m.api = static_cast<int>(api->num);

    const std::optional<std::string> entry = StringOf(root, "entry", error, true);
    if (!entry) return std::nullopt;
    const std::optional<std::string> normalized = NormalizeEntry(*entry);
    if (!normalized) {
        error = "\"entry\" must be a relative path to an .exe inside the add-on's folder";
        return std::nullopt;
    }
    m.entry = *normalized;

    if (const JsonValue* scopes = root.Find("scopes")) {
        if (scopes->type != JsonValue::Type::Array) {
            error = "\"scopes\" must be a list of scope names";
            return std::nullopt;
        }
        for (const JsonValue& s : scopes->arr) {
            const ScopeName* found = nullptr;
            if (s.type == JsonValue::Type::String)
                for (const ScopeName& known : kScopeNames)
                    if (s.str == known.name) found = &known;
            if (!found) {
                error = "unknown scope " + (s.type == JsonValue::Type::String ? "\"" + s.str + "\"" : "(not a string)");
                return std::nullopt;
            }
            m.scopes |= static_cast<uint32_t>(found->scope);
        }
    }

    const std::optional<std::string> access = StringOf(root, "access", error, false);
    if (!access) return std::nullopt;
    if (access->empty() || *access == "confined") {
        m.access = AddonAccess::kConfined;
    } else if (*access == "full") {
        m.access = AddonAccess::kFull;
    } else {
        error = "\"access\" must be \"confined\" or \"full\"";
        return std::nullopt;
    }

    const JsonValue* triggers = root.Find("triggers");
    if (!triggers || triggers->type != JsonValue::Type::Array || triggers->arr.empty()) {
        error = "\"triggers\" must list what starts the add-on";
        return std::nullopt;
    }
    for (const JsonValue& t : triggers->arr) {
        const TriggerName* found = nullptr;
        if (t.type == JsonValue::Type::String)
            for (const TriggerName& known : kTriggerNames)
                if (t.str == known.name) found = &known;
        if (!found) {
            error = "unknown trigger " + (t.type == JsonValue::Type::String ? "\"" + t.str + "\"" : "(not a string)");
            return std::nullopt;
        }
        m.triggers |= static_cast<uint32_t>(found->trigger);
    }

    if (const JsonValue* actions = root.Find("clip_actions")) {
        if (actions->type != JsonValue::Type::Array || actions->arr.size() > kListMax) {
            error = "\"clip_actions\" must be a list of at most " + std::to_string(kListMax) + " actions";
            return std::nullopt;
        }
        for (const JsonValue& a : actions->arr) {
            const JsonValue* aid   = a.Find("id");
            const JsonValue* title = a.Find("title");
            if (!aid || aid->type != JsonValue::Type::String || !ValidAddonId(aid->str) || !title ||
                title->type != JsonValue::Type::String || !ValidAppName(title->str)) {
                error = "each clip action needs an \"id\" (as the add-on's) and a \"title\" (1-64 visible bytes)";
                return std::nullopt;
            }
            for (const AddonClipAction& seen : m.clip_actions)
                if (seen.id == aid->str) {
                    error = "clip action \"" + aid->str + "\" is listed twice";
                    return std::nullopt;
                }
            m.clip_actions.push_back({aid->str, title->str});
        }
    }
    if (HasTrigger(m.triggers, AddonTrigger::kClipAction) != !m.clip_actions.empty()) {
        error = "the \"clip_action\" trigger and \"clip_actions\" go together";
        return std::nullopt;
    }

    if (const JsonValue* games = root.Find("games")) {
        if (games->type != JsonValue::Type::Array || games->arr.size() > kListMax) {
            error = "\"games\" must be a list of at most " + std::to_string(kListMax) + " games";
            return std::nullopt;
        }
        for (const JsonValue& g : games->arr) {
            if (g.type != JsonValue::Type::String || g.str.empty() || g.str.size() > kGameMaxChars) {
                error = "each game must be a non-empty string";
                return std::nullopt;
            }
            m.games.push_back(g.str);
        }
    }
    if (HasTrigger(m.triggers, AddonTrigger::kGame) != !m.games.empty()) {
        error = "the \"game\" trigger and \"games\" go together";
        return std::nullopt;
    }
    return m;
}

std::optional<AddonManifest> ReadAddonManifest(const std::wstring& dir, std::string& error) {
    bool              read_ok = false;
    const std::string text    = ReadSmallFile(dir + L"\\addon.json", read_ok);
    if (!read_ok) {
        error = "addon.json is missing, unreadable or over " + std::to_string(kAddonManifestMaxBytes / 1024) + " KB";
        return std::nullopt;
    }
    return ParseAddonManifest(text, error);
}

std::vector<InstalledAddon> ScanAddons(const std::wstring& root, int api_max) {
    std::map<std::string, InstalledAddon> best;  // by id: sorted, one each
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) return {};
    for (const fs::directory_entry& id_dir : fs::directory_iterator(root, ec)) {
        if (!id_dir.is_directory(ec)) continue;
        std::error_code ec2;
        for (const fs::directory_entry& version_dir : fs::directory_iterator(id_dir.path(), ec2)) {
            if (!version_dir.is_directory(ec2)) continue;
            const std::wstring dir      = version_dir.path().wstring();
            const std::wstring manifest = dir + L"\\addon.json";
            if (!fs::is_regular_file(manifest, ec2)) continue;
            std::string                  error;
            std::optional<AddonManifest> m = ReadAddonManifest(dir, error);
            if (!m) {
                Log::Warn("addons: skipped %ls: %s", dir.c_str(), error.c_str());
                continue;
            }
            // The folders must say what the manifest says, or two copies could claim one id.
            if (WideFromUtf8(m->id) != id_dir.path().filename().wstring() ||
                WideFromUtf8(AddonVersionText(m->version)) != version_dir.path().filename().wstring()) {
                Log::Warn("addons: skipped %ls: it says it is %s %s", dir.c_str(), m->id.c_str(),
                          AddonVersionText(m->version).c_str());
                continue;
            }
            if (m->api > api_max) {
                Log::Warn("addons: skipped %s %s: needs API %d, this Ombra speaks up to %d", m->id.c_str(),
                          AddonVersionText(m->version).c_str(), m->api, api_max);
                continue;
            }
            auto it = best.find(m->id);
            if (it != best.end() && it->second.manifest.version >= m->version) continue;
            InstalledAddon addon;
            addon.dir        = dir;
            addon.entry_path = dir + L"\\" + WideFromUtf8(m->entry);
            addon.manifest   = std::move(*m);
            best[addon.manifest.id] = std::move(addon);
        }
    }
    std::vector<InstalledAddon> out;
    out.reserve(best.size());
    for (auto& [id, addon] : best) out.push_back(std::move(addon));
    return out;
}

std::wstring AddonsRoot() {
    const std::wstring& data = Instance().data_dir;
    return data.empty() ? std::wstring() : data + L"\\addons";
}

}  // namespace ombra
