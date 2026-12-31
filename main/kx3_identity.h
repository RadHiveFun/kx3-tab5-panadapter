#pragma once

// Human-readable software name and its URL-safe form for callsign services.
#define KX3_PROGRAM_NAME "RadHive KX3 Panadapter"
#define KX3_PRODUCT      "RadHive-KX3-Panadapter"
#define KX3_TQ8_FILENAME KX3_PRODUCT ".tq8"

// ADIF lengths count the ASCII value only, including internal spaces.
#define KX3_ADIF_PROGRAM_ID "<PROGRAMID:22>" KX3_PROGRAM_NAME
#define KX3_ADIF_PREFIX     "<ADIF_VER:5>3.1.4 " KX3_ADIF_PROGRAM_ID " "
