#include "xls_writer.h"
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <cstring>

// =============================================================================
// read_xls_file: legge un file XLS (XML Spreadsheet) e restituisce AddressSet
// =============================================================================

// Estrai valori celle <Data ss:Type="String">VALUE</Data> da una riga <Row>
static std::vector<std::string> xls_extract_cells(const std::string& row_xml) {
    std::vector<std::string> cells;
    std::string tag_open = "<Data ss:Type=\"String\">";
    std::string tag_close = "</Data>";
    size_t pos = 0;
    while ((pos = row_xml.find(tag_open, pos)) != std::string::npos) {
        size_t val_start = pos + tag_open.size();
        size_t val_end = row_xml.find(tag_close, val_start);
        if (val_end == std::string::npos) break;
        cells.push_back(row_xml.substr(val_start, val_end - val_start));
        pos = val_end;
    }
    return cells;
}

// Controlla se una riga e' header o separatore (da skippare)
static bool xls_is_skip_row(const std::string& row_xml) {
    return row_xml.find("hdrYellow") != std::string::npos ||
           row_xml.find("hdrGreen")  != std::string::npos ||
           row_xml.find("separator") != std::string::npos;
}

std::vector<AddressSet> read_xls_file(const std::string& filepath) {
    std::vector<AddressSet> result;

    std::ifstream fin(filepath);
    if (!fin.good()) return result;

    std::string content((std::istreambuf_iterator<char>(fin)),
                         std::istreambuf_iterator<char>());
    fin.close();

    // Estrai righe <Row>...</Row>
    size_t pos = 0;
    while (true) {
        size_t rs = content.find("<Row>", pos);
        if (rs == std::string::npos) break;
        size_t re = content.find("</Row>", rs);
        if (re == std::string::npos) break;
        re += 6; // "</Row>"

        std::string row_xml = content.substr(rs, re - rs);
        pos = re;

        // Skip header e separator rows
        if (xls_is_skip_row(row_xml)) continue;

        auto cells = xls_extract_cells(row_xml);
        if (cells.size() < 2) continue; // riga vuota o invalida

        // Mappa 13 colonne -> AddressSet
        // Ordine: addr_uncompressed, addr_compressed, privkey_hex, pub_compressed,
        //         pub_uncompressed, wif, ripemd160_hex, sha256_hex,
        //         total_fund, total_send, total_receive, date_last_tx, date_first_tx
        AddressSet a;
        if (cells.size() > 0)  a.addr_uncompressed = cells[0];
        if (cells.size() > 1)  a.addr_compressed   = cells[1];
        if (cells.size() > 2)  a.privkey_hex       = cells[2];
        if (cells.size() > 3)  a.pub_compressed    = cells[3];
        if (cells.size() > 4)  a.pub_uncompressed  = cells[4];
        if (cells.size() > 5)  a.wif               = cells[5];
        if (cells.size() > 6)  a.ripemd160_hex     = cells[6];
        if (cells.size() > 7)  a.sha256_hex        = cells[7];
        if (cells.size() > 8)  a.total_fund        = cells[8];
        if (cells.size() > 9)  a.total_send        = cells[9];
        if (cells.size() > 10) a.total_receive     = cells[10];
        if (cells.size() > 11) a.date_last_tx      = cells[11];
        if (cells.size() > 12) a.date_first_tx     = cells[12];

        // Skip righe completamente vuote (tutte le celle vuote)
        bool has_data = false;
        for (size_t i = 0; i < cells.size() && !has_data; i++)
            if (!cells[i].empty()) has_data = true;
        if (!has_data) continue;

        result.push_back(a);
    }

    return result;
}
