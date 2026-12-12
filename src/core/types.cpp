#include "types.h"

namespace mb {

const char* excName(uint8_t code) {
    switch (code) {
        case EX_NONE:                 return "OK";
        case EX_ILLEGAL_FUNCTION:     return "01 Illegal function";
        case EX_ILLEGAL_DATA_ADDRESS: return "02 Illegal data address";
        case EX_ILLEGAL_DATA_VALUE:   return "03 Illegal data value";
        case EX_SERVER_FAILURE:       return "04 Server device failure";
        case EX_ACKNOWLEDGE:          return "05 Acknowledge";
        case EX_SERVER_BUSY:          return "06 Server device busy";
        case EX_NEGATIVE_ACK:         return "07 Negative acknowledge";
        case EX_MEMORY_PARITY:        return "08 Memory parity error";
        case EX_GATEWAY_PATH:         return "0A Gateway path unavailable";
        case EX_GATEWAY_TARGET:       return "0B Gateway target no response";
        default:                      return "Unknown exception";
    }
}

const char* fcName(uint8_t fc) {
    switch (fc & 0x7F) {
        case FC_READ_COILS:            return "01 Read Coils";
        case FC_READ_DISCRETE_INPUTS:  return "02 Read Discrete Inputs";
        case FC_READ_HOLDING:          return "03 Read Holding Registers";
        case FC_READ_INPUT:            return "04 Read Input Registers";
        case FC_WRITE_SINGLE_COIL:     return "05 Write Single Coil";
        case FC_WRITE_SINGLE_REG:      return "06 Write Single Register";
        case FC_READ_EXCEPTION_STATUS: return "07 Read Exception Status";
        case FC_DIAGNOSTICS:           return "08 Diagnostics";
        case FC_GET_COMM_EVENT_CNT:    return "11 Get Comm Event Counter";
        case FC_GET_COMM_EVENT_LOG:    return "12 Get Comm Event Log";
        case FC_WRITE_MULTI_COILS:     return "15 Write Multiple Coils";
        case FC_WRITE_MULTI_REGS:      return "16 Write Multiple Registers";
        case FC_REPORT_SERVER_ID:      return "17 Report Server ID";
        case FC_READ_FILE_RECORD:      return "20 Read File Record";
        case FC_WRITE_FILE_RECORD:     return "21 Write File Record";
        case FC_MASK_WRITE_REG:        return "22 Mask Write Register";
        case FC_RW_MULTI_REGS:         return "23 Read/Write Multiple Registers";
        case FC_READ_FIFO_QUEUE:       return "24 Read FIFO Queue";
        case FC_ENCAPSULATED:          return "43 Encapsulated Interface (MEI)";
        default:                       return "Unknown function";
    }
}

const char* modeName(Mode m) {
    switch (m) {
        case MODE_RTU:   return "RTU";
        case MODE_ASCII: return "ASCII";
        case MODE_TCP:   return "TCP";
        default:         return "?";
    }
}

const char* tableName(Table t) {
    switch (t) {
        case TBL_COIL:     return "Coils (0x)";
        case TBL_DISCRETE: return "Discrete Inputs (1x)";
        case TBL_INPUT:    return "Input Registers (3x)";
        case TBL_HOLDING:  return "Holding Registers (4x)";
        default:           return "?";
    }
}

const char* tablePrefix(Table t) {
    switch (t) {
        case TBL_COIL:     return "0x";
        case TBL_DISCRETE: return "1x";
        case TBL_INPUT:    return "3x";
        case TBL_HOLDING:  return "4x";
        default:           return "??";
    }
}

uint16_t wordFromBits(const bool bits[16]) {
    uint16_t v = 0;
    for (int i = 0; i < 16; ++i)
        if (bits[i]) v = uint16_t(v | (1u << i));
    return v;
}

void wordToBits(uint16_t v, bool bits[16]) {
    for (int i = 0; i < 16; ++i) bits[i] = wordBit(v, i);
}

std::string wordBitsText(uint16_t v) {
    std::string s;
    for (int i = 15; i >= 0; --i) {
        s.push_back(wordBit(v, i) ? '1' : '0');
        if (i % 4 == 0 && i) s.push_back(' ');
    }
    return s;
}

std::string wordBitsList(uint16_t v) {
    std::string s;
    for (int i = 0; i < 16; ++i) {
        if (!wordBit(v, i)) continue;
        if (!s.empty()) s += ", ";
        s += std::to_string(i);
    }
    return s;
}

int formatRegCount(Format f) {
    switch (f) {
        case FMT_LONG: case FMT_ULONG: case FMT_FLOAT:            return 2;
        case FMT_DOUBLE: case FMT_LONGLONG: case FMT_ULONGLONG:   return 4;
        default:                                                  return 1;
    }
}

std::vector<RegChunk> splitRegisterRead(uint16_t addr, uint16_t qty, uint16_t limit, int unit) {
    std::vector<RegChunk> out;
    if (qty == 0) return out;
    if (limit == 0 || limit >= qty) {
        out.push_back({addr, qty});
        return out;
    }
    if (unit < 1) unit = 1;
    const int step = (limit / unit) * unit;
    if (step <= 0) return out;
    uint32_t a = addr;
    int left = qty;
    while (left > 0) {
        const int n = left < step ? left : step;
        out.push_back({uint16_t(a), uint16_t(n)});
        a += uint32_t(n);
        left -= n;
    }
    return out;
}

const char* formatName(Format f) {
    switch (f) {
        case FMT_SIGNED:    return "Signed";
        case FMT_UNSIGNED:  return "Unsigned";
        case FMT_HEX:       return "Hex";
        case FMT_BINARY:    return "Binary";
        case FMT_LONG:      return "Long (32)";
        case FMT_ULONG:     return "Unsigned Long (32)";
        case FMT_FLOAT:     return "Float (32)";
        case FMT_DOUBLE:    return "Double (64)";
        case FMT_LONGLONG:  return "Long Long (64)";
        case FMT_ULONGLONG: return "Unsigned Long Long (64)";
        case FMT_ASCII:     return "ASCII";
        default:            return "?";
    }
}

const char* byteOrderName(ByteOrder o) {
    switch (o) {
        case BO_BIG:          return "ABCD (Big-endian)";
        case BO_LITTLE:       return "DCBA (Little-endian)";
        case BO_BIG_SWAP:     return "BADC (Byte swap)";
        case BO_LITTLE_SWAP:  return "CDAB (Word swap)";
        default:              return "?";
    }
}

}  // namespace mb
