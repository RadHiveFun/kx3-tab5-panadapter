#pragma once
#include <stdbool.h>
#include <stddef.h>

// Called only from the native update dialog. No external URL or implicit boot.
bool kx3_ota_download(const char *shown_version, char *err, size_t len);
bool kx3_ota_install(char *err, size_t len);
const char *kx3_ota_check_error(void);
bool kx3_ota_installing(void);
