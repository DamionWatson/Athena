#pragma once
#include <stdint.h>

// The compressed up-case table written by ExfatFs::format (see tools/mkupcase.py).
extern const uint16_t exfat_upcase[];
extern const uint32_t exfat_upcase_words;
extern const uint32_t exfat_upcase_checksum;
