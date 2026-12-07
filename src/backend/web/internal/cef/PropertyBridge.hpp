#pragma once

#include <string>
#include <vector>

namespace wallpaper
{
std::string BuildPropertyListenerBootstrapSnippet();
std::string BuildPropertyListenerApplySnippet(const std::string& user_props_json);
std::string BuildApplyUserPropertySnippet(const std::string& key, const std::string& value_json);
std::string BuildApplyGeneralPropertiesSnippet(int fps);
std::string BuildSetPausedSnippet(bool paused);
std::string BuildUserDirectoryFilesAddedSnippet(const std::string&              property_name,
                                                const std::vector<std::string>& files);
std::string BuildUserDirectoryFilesRemovedSnippet(const std::string&              property_name,
                                                  const std::vector<std::string>& files);
std::vector<std::string> BuildUserDirectoryScanSnippets(const std::string& user_props_json);
} // namespace wallpaper
