#pragma once

#include <cstdint>
#include <string>

#include <switch.h>

// Returns true if filename has a common video extension (.mp4, .mkv, .avi, .mov, .webm, etc.)
bool isVideoFile(const std::string& filename);

// Streams and plays any FFmpeg-supported video over HTTP/HTTPS directly on the Switch
// using custom libcurl AVIO (supports Range seek & optional Authorization Bearer header),
// rendering 720p RGBA video + 48kHz stereo audout audio + auto-hiding HUD controls.
bool playVideoStream(const std::string& url,
                     const std::string& bearer_token,
                     uint64_t known_size,
                     const std::string& title,
                     PadState& pad,
                     std::string& error_out);
