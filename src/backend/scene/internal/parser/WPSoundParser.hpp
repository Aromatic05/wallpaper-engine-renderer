#pragma once

#include <array>
#include "audio/SoundManager.h"

namespace wallpaper 
{

namespace audio { class SoundManager; }
namespace fs { class VFS; }
namespace wpscene { class WPSoundObject; }

enum class WPSoundPlaybackMode
{
	Single,
	Random,
	Loop
};

struct WPSoundPlaybackPolicy {
	bool                autoplay { false };
	WPSoundPlaybackMode mode { WPSoundPlaybackMode::Loop };
};

struct WPSoundSpatialGains {
	float left { 1.0f };
	float right { 1.0f };
};

class WPSoundParser {
public:
	static WPSoundPlaybackPolicy ResolvePlaybackPolicy(const wpscene::WPSoundObject&,
	                                                   bool autoplay,
	                                                   bool force_audio_loop);
	static WPSoundSpatialGains   ComputeSpatialGains(const std::array<float, 3>& source_pos,
	                                                 const std::array<float, 3>& listener_pos,
	                                                 float                       min_distance,
	                                                 float                       max_distance);
	static audio::SoundHandle Parse(const wpscene::WPSoundObject&, fs::VFS&, audio::SoundManager&,
	                                bool autoplay, bool force_audio_loop,
	                                const std::array<float, 3>& listener_pos = { 0.0f, 0.0f, 0.0f });
};
}
