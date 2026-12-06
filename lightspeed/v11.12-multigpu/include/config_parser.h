#ifndef CONFIG_PARSER_H
#define CONFIG_PARSER_H

#include <string>
#include <unordered_map>
#include "unified_types.h"   // contiene la struct Config aggiornata

// Nota:
// La struct Config (in unified_types.h) deve contenere:
//   std::string stride_raw = "AUTO";
//   uint32_t    dp_check_interval;
//   bool        affine_auto;
//   uint32_t    affine_interval;

Config parse_config(const std::string& path);
Config parse_config(const std::unordered_map<std::string, std::string>& config_map);

#endif

