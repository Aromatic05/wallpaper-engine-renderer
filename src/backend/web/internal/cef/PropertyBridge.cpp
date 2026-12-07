#include "backend/web/internal/cef/PropertyBridge.hpp"

namespace wallpaper
{
namespace
{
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
        "  var hasPendingPaused = false;"
        "  var pendingPaused = false;"
        "  var pollId = 0;"
        "  var flush = function(){"
        "    var listener = window.wallpaperPropertyListener;"
        "    if (typeof listener !== 'object' || listener === null) return false;"
        "    var delivered = false;"
        "    if (typeof listener.applyUserProperties === 'function') {"
        "      while (pending.length > 0) {"
        "        var payload = pending.shift();"
        "        try {"
        "          listener.applyUserProperties(payload);"
        "        } catch (e) {"
        "          console.error('web: applyUserProperties threw:', e);"
        "        }"
        "      }"
        "      delivered = true;"
        "    }"
        "    if (typeof listener.applyGeneralProperties === 'function') {"
        "      while (pendingGeneral.length > 0) {"
        "        var generalPayload = pendingGeneral.shift();"
        "        try {"
        "          listener.applyGeneralProperties(generalPayload);"
        "        } catch (e) {"
        "          console.error('web: applyGeneralProperties threw:', e);"
        "        }"
        "      }"
        "      delivered = true;"
        "    }"
        "    if (hasPendingPaused && typeof listener.setPaused === 'function') {"
        "      var isPaused = pendingPaused;"
        "      hasPendingPaused = false;"
        "      try {"
        "        listener.setPaused(isPaused);"
        "      } catch (e) {"
        "        console.error('web: setPaused threw:', e);"
        "      }"
        "      delivered = true;"
        "    }"
        "    var stillWaiting = (pending.length > 0 && typeof listener.applyUserProperties !== 'function')"
        "      || (pendingGeneral.length > 0 && typeof listener.applyGeneralProperties !== 'function')"
        "      || (hasPendingPaused && typeof listener.setPaused !== 'function');"
        "    if (!stillWaiting && pollId) { window.clearInterval(pollId); pollId = 0; }"
        "    return delivered && !stillWaiting;"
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
} // namespace wallpaper
