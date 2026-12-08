#pragma once
#include "address_gen.h"
#include <string>
#include <vector>
#include <utility>

// Open XLS file for appending (creates new if not exists)
// Returns FILE* positioned for writing data rows. Caller must close with XLS_FOOTER.
FILE* open_xls_append(const char* filepath, const char* worksheet_name, bool& had_existing_data);

// Write a single data row to XLS
void write_xls_data_row(FILE* fp, const AddressSet& addr);

// Write red session separator row (marks start of new session)
void write_session_separator_row(FILE* fp);

// Write XLS footer and close
extern const char* XLS_FOOTER;

// Deduplicate XLS file: returns list of (row_number, address) for removed rows
std::vector<std::pair<int, std::string>> deduplicate_xls_file(const std::string& filepath);

// Create backup of XLS file
void create_backup(const std::string& filepath, const std::string& prefix);

// Ensure data directory exists
void ensure_data_dir();

// Write trace log entry
void write_trace(const std::string& msg);

// Get log timestamp string
std::string get_log_timestamp();

// Read XLS (XML Spreadsheet) file and extract AddressSet rows
std::vector<AddressSet> read_xls_file(const std::string& filepath);
