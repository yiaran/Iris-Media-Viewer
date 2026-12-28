#pragma once

#include <array>

namespace iris::regspec {

inline constexpr const wchar_t* kAppExeName = L"Iris.exe";
inline constexpr const wchar_t* kHostExeName = L"IrisHost.exe";
inline constexpr const wchar_t* kAppFriendlyName = L"Iris 轻影";
inline constexpr const wchar_t* kProgIdImage = L"Iris.Image";
inline constexpr const wchar_t* kProgIdVideo = L"Iris.Video";
inline constexpr const wchar_t* kProgIdAudio = L"Iris.Audio";
inline constexpr const wchar_t* kRegisteredAppName = L"Iris";
inline constexpr const wchar_t* kCapabilitiesPath = L"Software\\Iris\\Capabilities";
inline constexpr const wchar_t* kAutoStartValueName = L"IrisWarmHost";
inline constexpr const wchar_t* kExitEvent = L"Local\\IrisExitRequest_";
inline constexpr const wchar_t* kExitDeclined = L"Local\\IrisExitDeclined_";
inline constexpr const wchar_t* kWarmHostPipeName = L"\\\\.\\pipe\\IrisWarmHost_v1";

inline constexpr std::array<const wchar_t*, 14> kImageExtensions = {
    L"jpg", L"jpeg", L"jfif", L"png", L"bmp", L"webp", L"gif",
    L"tif", L"tiff", L"ico", L"svg", L"heic", L"heif", L"avif"
};

inline constexpr std::array<const wchar_t*, 11> kVideoExtensions = {
    L"mp4", L"mkv", L"avi", L"mov", L"webm", L"wmv",
    L"flv", L"m4v", L"ts", L"mpg", L"mpeg"
};

inline constexpr std::array<const wchar_t*, 9> kAudioExtensions = {
    L"mp3", L"flac", L"wav", L"ogg", L"opus", L"aac", L"m4a", L"wma", L"ape"
};

} // namespace iris::regspec
