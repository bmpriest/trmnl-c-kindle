#pragma once

namespace config {

#if defined(__arm__) || defined(__aarch64__)
inline constexpr bool kDefaultInvertImageColors = true;
#else
inline constexpr bool kDefaultInvertImageColors = false;
#endif

inline constexpr char kWindowTitle[] = "L:A_N:application_ID:trmnl-display:T";
inline constexpr char kSettingsDialogTitle[] = "L:D_N:dialog:T_ID:trmnl.settings";
inline constexpr char kConfigFileName[] = "trmnl.conf";
inline constexpr char kApiKeyFileName[] = "apikey.txt";
inline constexpr char kCacheDirectoryName[] = "cache";
inline constexpr char kDefaultBaseUrl[] = "https://trmnl.app";
inline constexpr char kDefaultUserAgent[] = "trmnl-display/0.1.0-gtk";
inline constexpr char kDefaultImageFileName[] = "trmnl_screen.png";
inline constexpr int kDefaultRefreshIntervalSeconds = 1800;
inline constexpr int kRetryBaseDelaySeconds = 60;
inline constexpr int kMinimumRetryDelaySeconds = 60;
inline constexpr int kDebounceSeconds = 25;

}  // namespace config
