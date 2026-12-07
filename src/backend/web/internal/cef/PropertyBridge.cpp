#include "backend/web/internal/cef/PropertyBridge.hpp"

#include <algorithm>
#include <filesystem>
#include <string_view>

namespace wallpaper
{
namespace
{
std::string escapeJsonString(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 2);
    out.push_back('"');
    for (char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

std::string serializeJsonStringArray(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += escapeJsonString(items[i]);
    }
    out.push_back(']');
    return out;
}

bool parseJsonStringAt(std::string_view text, std::size_t& pos, std::string& out) {
    if (pos >= text.size() || text[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < text.size()) {
        char c = text[pos++];
        if (c == '"') return true;
        if (c == '\\' && pos < text.size()) {
            char esc = text[pos++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(esc); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void skipWs(std::string_view text, std::size_t& pos) {
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r')) {
        ++pos;
    }
}

bool findMatchingBrace(std::string_view text, std::size_t open_pos, std::size_t& close_pos) {
    if (open_pos >= text.size() || text[open_pos] != '{') return false;
    int  depth     = 0;
    bool in_string = false;
    for (std::size_t i = open_pos; i < text.size(); ++i) {
        char c = text[i];
        if (in_string) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            if (--depth == 0) {
                close_pos = i;
                return true;
            }
        }
    }
    return false;
}

bool extractStringField(std::string_view obj_json, std::string_view field_name, std::string& out) {
    const std::string needle = "\"" + std::string(field_name) + "\"";
    std::size_t       pos    = 0;
    while ((pos = obj_json.find(needle, pos)) != std::string_view::npos) {
        pos += needle.size();
        skipWs(obj_json, pos);
        if (pos >= obj_json.size() || obj_json[pos] != ':') continue;
        ++pos;
        skipWs(obj_json, pos);
        if (parseJsonStringAt(obj_json, pos, out)) return true;
    }
    return false;
}

std::string buildBridgeApplyCall(std::string payload_expr) {
    std::string snippet =
        "(function(){"
        "  if (typeof window.__weweb_applyUserProperties === 'function') {"
        "    window.__weweb_applyUserProperties(";
    snippet += payload_expr;
    snippet += ");"
               "    return;"
               "  }"
               "  if (typeof window.wallpaperPropertyListener !== 'object') return;"
               "  if (typeof window.wallpaperPropertyListener.applyUserProperties !== 'function') return;"
               "  try {"
               "    window.wallpaperPropertyListener.applyUserProperties(";
    snippet += payload_expr;
    snippet += ");"
               "  } catch (e) {"
               "    console.error('web: applyUserProperties threw:', e);"
               "  }"
               "})();";
    return snippet;
}

std::string buildBridgeMethodCall(const char* bridge_fn, const char* listener_method,
                                  std::string payload_expr) {
    std::string snippet = "(function(){";
    snippet += "  if (typeof window.";
    snippet += bridge_fn;
    snippet += " === 'function') { window.";
    snippet += bridge_fn;
    snippet += "(";
    snippet += payload_expr;
    snippet += "); return; }";
    snippet += "  if (typeof window.wallpaperPropertyListener !== 'object' || window.wallpaperPropertyListener === null) return;";
    snippet += "  if (typeof window.wallpaperPropertyListener.";
    snippet += listener_method;
    snippet += " !== 'function') return;";
    snippet += "  try { window.wallpaperPropertyListener.";
    snippet += listener_method;
    snippet += "(";
    snippet += payload_expr;
    snippet += "); } catch (e) { console.error('web: ";
    snippet += listener_method;
    snippet += " threw:', e); }";
    snippet += "})();";
    return snippet;
}
} // namespace

std::string BuildPropertyListenerBootstrapSnippet() {
    return
        "(function(){"
        "  if (window.__weweb_property_bridge_installed) return;"
        "  window.__weweb_property_bridge_installed = true;"
        "  var pending = [];"
        "  var pendingGeneral = [];"
        "  var pendingDirAdded = [];"
        "  var pendingDirRemoved = [];"
        "  var hasPendingPaused = false;"
        "  var pendingPaused = false;"
        "  var pollId = 0;"
        "  var flush = function(){"
        "    var listener = window.wallpaperPropertyListener;"
        "    if (typeof listener !== 'object' || listener === null) return false;"
        "    var hasUser = typeof listener.applyUserProperties === 'function';"
        "    var hasGeneral = typeof listener.applyGeneralProperties === 'function';"
        "    var hasPaused = typeof listener.setPaused === 'function';"
        "    var hasDirAdded = typeof listener.userDirectoryFilesAddedOrChanged === 'function';"
        "    var hasDirRemoved = typeof listener.userDirectoryFilesRemoved === 'function';"
        "    if (!hasUser && !hasGeneral && !hasPaused && !hasDirAdded && !hasDirRemoved) return false;"
        "    if (hasUser) {"
        "      while (pending.length > 0) {"
        "        var payload = pending.shift();"
        "        try {"
        "          listener.applyUserProperties(payload);"
        "        } catch (e) {"
        "          console.error('web: applyUserProperties threw:', e);"
        "        }"
        "      }"
        "    } else {"
        "      pending.length = 0;"
        "    }"
        "    if (hasGeneral) {"
        "      while (pendingGeneral.length > 0) {"
        "        var generalPayload = pendingGeneral.shift();"
        "        try {"
        "          listener.applyGeneralProperties(generalPayload);"
        "        } catch (e) {"
        "          console.error('web: applyGeneralProperties threw:', e);"
        "        }"
        "      }"
        "    } else {"
        "      pendingGeneral.length = 0;"
        "    }"
        "    if (hasPendingPaused) {"
        "      var isPaused = pendingPaused;"
        "      hasPendingPaused = false;"
        "      if (hasPaused) {"
        "        try {"
        "          listener.setPaused(isPaused);"
        "        } catch (e) {"
        "          console.error('web: setPaused threw:', e);"
        "        }"
        "      }"
        "    }"
        "    if (hasDirAdded) {"
        "      while (pendingDirAdded.length > 0) {"
        "        var item = pendingDirAdded.shift();"
        "        try {"
        "          listener.userDirectoryFilesAddedOrChanged(item[0], item[1]);"
        "        } catch (e) {"
        "          console.error('web: userDirectoryFilesAddedOrChanged threw:', e);"
        "        }"
        "      }"
        "    } else {"
        "      pendingDirAdded.length = 0;"
        "    }"
        "    if (hasDirRemoved) {"
        "      while (pendingDirRemoved.length > 0) {"
        "        var rem = pendingDirRemoved.shift();"
        "        try {"
        "          listener.userDirectoryFilesRemoved(rem[0], rem[1]);"
        "        } catch (e) {"
        "          console.error('web: userDirectoryFilesRemoved threw:', e);"
        "        }"
        "      }"
        "    } else {"
        "      pendingDirRemoved.length = 0;"
        "    }"
        "    if (pollId) { window.clearInterval(pollId); pollId = 0; }"
        "    return true;"
        "  };"
        "  var startPolling = function(){"
        "    if (pollId) return;"
        "    pollId = window.setInterval(function(){ flush(); }, 250);"
        "  };"
        "  window.__weweb_applyUserProperties = function(payload){"
        "    if (typeof payload === 'undefined') return false;"
        "    pending.push(payload);"
        "    if (!flush()) startPolling();"
        "    return true;"
        "  };"
        "  window.__weweb_applyGeneralProperties = function(payload){"
        "    if (typeof payload === 'undefined') return false;"
        "    pendingGeneral.push(payload);"
        "    if (!flush()) startPolling();"
        "    return true;"
        "  };"
        "  window.__weweb_setPaused = function(paused){"
        "    pendingPaused = !!paused;"
        "    hasPendingPaused = true;"
        "    if (!flush()) startPolling();"
        "    return true;"
        "  };"
        "  window.__weweb_userDirectoryFilesAddedOrChanged = function(propName, files){"
        "    if (typeof propName !== 'string' || !Array.isArray(files)) return false;"
        "    pendingDirAdded.push([propName, files]);"
        "    if (!flush()) startPolling();"
        "    return true;"
        "  };"
        "  window.__weweb_userDirectoryFilesRemoved = function(propName, files){"
        "    if (typeof propName !== 'string' || !Array.isArray(files)) return false;"
        "    pendingDirRemoved.push([propName, files]);"
        "    if (!flush()) startPolling();"
        "    return true;"
        "  };"
        "  try {"
        "    var currentListener = window.wallpaperPropertyListener;"
        "    Object.defineProperty(window, 'wallpaperPropertyListener', {"
        "      configurable: true,"
        "      enumerable: true,"
        "      get: function(){ return currentListener; },"
        "      set: function(value){ currentListener = value; if (!flush()) startPolling(); }"
        "    });"
        "    if (typeof currentListener !== 'undefined') {"
        "      window.wallpaperPropertyListener = currentListener;"
        "    }"
        "  } catch (e) {"
        "    console.error('web: install property bridge failed:', e);"
        "    startPolling();"
        "  }"
        "  flush();"
        "})();";
}

std::string BuildPropertyListenerApplySnippet(const std::string& user_props_json) {
    if (user_props_json.empty()) {
        return {};
    }
    return buildBridgeApplyCall(user_props_json);
}

std::string BuildApplyUserPropertySnippet(const std::string& key, const std::string& value_json) {
    std::string payload = "{\"";
    payload += key;
    payload += "\": ";
    payload += value_json;
    payload += "}";
    return buildBridgeApplyCall(std::move(payload));
}

std::string BuildApplyGeneralPropertiesSnippet(int fps) {
    if (fps <= 0) {
        return {};
    }
    std::string payload = "{\"fps\":";
    payload += std::to_string(fps);
    payload += "}";
    return buildBridgeMethodCall(
        "__weweb_applyGeneralProperties", "applyGeneralProperties", std::move(payload));
}

std::string BuildSetPausedSnippet(bool paused) {
    return buildBridgeMethodCall("__weweb_setPaused", "setPaused", paused ? "true" : "false");
}

std::string BuildUserDirectoryFilesAddedSnippet(const std::string&              property_name,
                                                const std::vector<std::string>& files) {
    if (property_name.empty()) return {};
    std::string args = escapeJsonString(property_name);
    args += ", ";
    args += serializeJsonStringArray(files);
    return buildBridgeMethodCall("__weweb_userDirectoryFilesAddedOrChanged",
                                 "userDirectoryFilesAddedOrChanged",
                                 std::move(args));
}

std::string BuildUserDirectoryFilesRemovedSnippet(const std::string&              property_name,
                                                  const std::vector<std::string>& files) {
    if (property_name.empty()) return {};
    std::string args = escapeJsonString(property_name);
    args += ", ";
    args += serializeJsonStringArray(files);
    return buildBridgeMethodCall("__weweb_userDirectoryFilesRemoved",
                                 "userDirectoryFilesRemoved",
                                 std::move(args));
}

std::vector<std::string> BuildUserDirectoryScanSnippets(const std::string& user_props_json) {
    std::vector<std::string> snippets;
    if (user_props_json.empty()) return snippets;
    std::string_view text(user_props_json);
    std::size_t      pos = 0;
    skipWs(text, pos);
    if (pos >= text.size() || text[pos] != '{') return snippets;
    ++pos;
    while (pos < text.size()) {
        skipWs(text, pos);
        if (pos >= text.size() || text[pos] == '}') break;
        if (text[pos] == ',') {
            ++pos;
            continue;
        }
        std::string prop_name;
        if (! parseJsonStringAt(text, pos, prop_name)) break;
        skipWs(text, pos);
        if (pos >= text.size() || text[pos] != ':') break;
        ++pos;
        skipWs(text, pos);
        if (pos >= text.size()) break;
        if (text[pos] == '{') {
            std::size_t close_pos = 0;
            if (! findMatchingBrace(text, pos, close_pos)) break;
            const std::string_view obj_view = text.substr(pos, close_pos - pos + 1);
            pos                             = close_pos + 1;
            std::string type_val, dir_path;
            if (extractStringField(obj_view, "type", type_val) && type_val == "directory" &&
                extractStringField(obj_view, "value", dir_path) && ! dir_path.empty()) {
                std::error_code ec;
                if (std::filesystem::is_directory(dir_path, ec) && ! ec) {
                    std::vector<std::string> files;
                    for (const auto& entry : std::filesystem::directory_iterator(dir_path, ec)) {
                        if (ec) break;
                        if (entry.is_regular_file(ec) && ! ec) {
                            files.push_back(entry.path().string());
                        }
                    }
                    std::sort(files.begin(), files.end());
                    if (! files.empty()) {
                        snippets.push_back(BuildUserDirectoryFilesAddedSnippet(prop_name, files));
                    }
                }
            }
        } else {
            while (pos < text.size() && text[pos] != ',' && text[pos] != '}') ++pos;
        }
    }
    return snippets;
}
} // namespace wallpaper
