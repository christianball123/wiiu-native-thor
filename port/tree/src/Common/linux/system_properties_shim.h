#pragma once
// Wii U Native for Linux: Android's system properties (sys/system_properties.h) do not exist on Linux; every lookup finds nothing.
#include <cstdint>
#define PROP_VALUE_MAX 92
struct prop_info;
inline const prop_info* __system_property_find(const char*) { return nullptr; }
inline void __system_property_read_callback(const prop_info*, void (*)(void*, const char*, const char*, uint32_t), void*) {}
inline int __system_property_get(const char*, char* value) { if (value) value[0] = 0; return 0; }
