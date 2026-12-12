#include "serialport.h"

#ifdef _WIN32

#include "../core/framer.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <setupapi.h>
#include <devguid.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mb {

const uint32_t kStandardBauds[] = {
    300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 38400, 57600,
    76800, 115200, 128000, 230400, 250000, 256000, 460800, 500000, 921600, 1000000
};
const int kStandardBaudCount = int(sizeof(kStandardBauds) / sizeof(kStandardBauds[0]));

const char* parityName(Parity p) {
    switch (p) {
        case PAR_NONE:  return "None";
        case PAR_ODD:   return "Odd";
        case PAR_EVEN:  return "Even";
        case PAR_MARK:  return "Mark";
        case PAR_SPACE: return "Space";
        default:        return "?";
    }
}
const char* stopBitsName(StopBits s) {
    switch (s) {
        case STOP_1:   return "1";
        case STOP_1_5: return "1.5";
        case STOP_2:   return "2";
        default:       return "?";
    }
}
const char* flowName(FlowCtl f) {
    switch (f) {
        case FLOW_NONE:    return "Нет";
        case FLOW_RTSCTS:  return "RTS/CTS";
        case FLOW_XONXOFF: return "XON/XOFF";
        case FLOW_DTRDSR:  return "DTR/DSR";
        default:           return "?";
    }
}

std::string SerialPort::describeSystemError(unsigned long code) {
    char* msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&msg, 0, nullptr);
    std::string s;
    if (n && msg) {
        s.assign(msg, n);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    } else {
        char b[64];
        std::snprintf(b, sizeof(b), "код ошибки %lu", code);
        s = b;
    }
    if (msg) LocalFree(msg);
    return s;
}

SerialPort::~SerialPort() { close(); }

bool SerialPort::isOpen() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }

bool SerialPort::open(const SerialConfig& cfg, std::string& err) {
    close();
    cfg_ = cfg;

    // Порты с номером выше 9 требуют префикс \\.\ .
    std::string path = cfg.port;
    if (path.rfind("\\\\.\\", 0) != 0) path = "\\\\.\\" + path;

    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        err = cfg.port + ": " + describeSystemError(e);
        if (e == ERROR_ACCESS_DENIED) err += " (порт занят другой программой)";
        lastErr_ = err;
        return false;
    }

    SetupComm(h, cfg.rxBufSize, cfg.txBufSize);

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        err = cfg.port + ": GetCommState — " + describeSystemError(GetLastError());
        CloseHandle(h);
        lastErr_ = err;
        return false;
    }
    dcb.BaudRate = cfg.baud;
    dcb.ByteSize = cfg.dataBits;
    switch (cfg.parity) {
        case PAR_NONE:  dcb.Parity = NOPARITY;    break;
        case PAR_ODD:   dcb.Parity = ODDPARITY;   break;
        case PAR_EVEN:  dcb.Parity = EVENPARITY;  break;
        case PAR_MARK:  dcb.Parity = MARKPARITY;  break;
        case PAR_SPACE: dcb.Parity = SPACEPARITY; break;
    }
    dcb.fParity = (cfg.parity != PAR_NONE);
    switch (cfg.stopBits) {
        case STOP_1:   dcb.StopBits = ONESTOPBIT;  break;
        case STOP_1_5: dcb.StopBits = ONE5STOPBITS;break;
        case STOP_2:   dcb.StopBits = TWOSTOPBITS; break;
    }
    dcb.fBinary = TRUE;
    dcb.fOutxCtsFlow = (cfg.flow == FLOW_RTSCTS);
    dcb.fOutxDsrFlow = (cfg.flow == FLOW_DTRDSR);
    dcb.fOutX = dcb.fInX = (cfg.flow == FLOW_XONXOFF);
    dcb.fDsrSensitivity = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;

    if (cfg.flow == FLOW_RTSCTS)      dcb.fRtsControl = RTS_CONTROL_HANDSHAKE;
    else if (cfg.rtsToggle)           dcb.fRtsControl = RTS_CONTROL_DISABLE;
    else                              dcb.fRtsControl = cfg.rtsOn ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    dcb.fDtrControl = (cfg.flow == FLOW_DTRDSR) ? DTR_CONTROL_HANDSHAKE
                                                : (cfg.dtrOn ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE);

    if (!SetCommState(h, &dcb)) {
        err = cfg.port + ": неподдерживаемые параметры порта — " + describeSystemError(GetLastError());
        CloseHandle(h);
        lastErr_ = err;
        return false;
    }

    // Межкадровая пауза t3.5. Разрешение таймеров COMMTIMEOUTS — 1 мс,
    // поэтому округляем вверх, но не меньше 1 мс.
    uint32_t t35 = cfg.t35Us ? cfg.t35Us : t35Micros(cfg.baud, cfg.bitsPerChar());
    t35ms_ = (t35 + 999) / 1000;
    if (t35ms_ < 1) t35ms_ = 1;

    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout        = t35ms_;   // конец кадра — по паузе между байтами
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant   = 50;       // перезадаётся в read()
    to.WriteTotalTimeoutMultiplier= 0;
    to.WriteTotalTimeoutConstant  = 2000;
    SetCommTimeouts(h, &to);

    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
    SetCommMask(h, EV_ERR);

    h_ = h;
    evRead_   = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    evWrite_  = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    evCancel_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    lastErr_.clear();
    return true;
}

void SerialPort::close() {
    if (evCancel_) SetEvent(HANDLE(evCancel_));
    if (h_ && h_ != INVALID_HANDLE_VALUE) {
        CancelIoEx(HANDLE(h_), nullptr);
        PurgeComm(HANDLE(h_), PURGE_RXABORT | PURGE_TXABORT | PURGE_RXCLEAR | PURGE_TXCLEAR);
        CloseHandle(HANDLE(h_));
    }
    h_ = nullptr;
    if (evRead_)   { CloseHandle(HANDLE(evRead_));   evRead_ = nullptr; }
    if (evWrite_)  { CloseHandle(HANDLE(evWrite_));  evWrite_ = nullptr; }
    if (evCancel_) { CloseHandle(HANDLE(evCancel_)); evCancel_ = nullptr; }
}

void SerialPort::cancel()      { if (evCancel_) SetEvent(HANDLE(evCancel_)); }
void SerialPort::resetCancel() { if (evCancel_) ResetEvent(HANDLE(evCancel_)); }

void SerialPort::purge() {
    if (isOpen()) PurgeComm(HANDLE(h_), PURGE_RXCLEAR | PURGE_TXCLEAR);
}

// Разные драйверы COM-портов (и виртуальные порты USB-переходников) по-разному
// сообщают об истечении тайм-аута чтения: кто-то возвращает 0 байт без ошибки,
// кто-то — код ошибки «истекло время ожидания». Второе не является отказом
// порта, иначе любая пауза на линии рвала бы сессию.
static inline bool isTimeoutError(DWORD e) {
    return e == ERROR_SEM_TIMEOUT || e == WAIT_TIMEOUT || e == ERROR_TIMEOUT ||
           e == ERROR_COUNTER_TIMEOUT || e == ERROR_OPERATION_ABORTED;
}

int SerialPort::read(uint8_t* buf, int cap, uint32_t timeoutMs, bool* gapAfter) {
    if (!isOpen()) return -1;
    if (gapAfter) *gapAfter = false;

    COMMTIMEOUTS to{};
    to.ReadIntervalTimeout         = t35ms_;
    to.ReadTotalTimeoutMultiplier  = 0;
    to.ReadTotalTimeoutConstant    = timeoutMs ? timeoutMs : 1;
    to.WriteTotalTimeoutConstant   = 2000;
    SetCommTimeouts(HANDLE(h_), &to);

    OVERLAPPED ov{};
    ov.hEvent = HANDLE(evRead_);
    ResetEvent(ov.hEvent);

    DWORD got = 0;
    if (ReadFile(HANDLE(h_), buf, DWORD(cap), &got, &ov)) {
        if (gapAfter) *gapAfter = (got > 0) && (int(got) < cap);
        return int(got);
    }
    DWORD e = GetLastError();
    if (e != ERROR_IO_PENDING) {
        if (isTimeoutError(e)) { if (gapAfter) *gapAfter = true; return 0; }
        lastErr_ = describeSystemError(e);
        DWORD errs = 0;
        COMSTAT cs{};
        ClearCommError(HANDLE(h_), &errs, &cs);   // снимаем аварийное состояние порта
        return -1;
    }

    HANDLE waits[2] = {HANDLE(evRead_), HANDLE(evCancel_)};
    const DWORD w = WaitForMultipleObjects(2, waits, FALSE,
                                           timeoutMs ? (timeoutMs + t35ms_ + 100) : 1000);
    if (w == WAIT_OBJECT_0 + 1) {          // отмена (остановка канала)
        CancelIoEx(HANDLE(h_), &ov);
        GetOverlappedResult(HANDLE(h_), &ov, &got, TRUE);
        return -2;
    }
    if (w != WAIT_OBJECT_0) {              // событие так и не пришло — снимаем операцию
        CancelIoEx(HANDLE(h_), &ov);
        GetOverlappedResult(HANDLE(h_), &ov, &got, TRUE);
        if (gapAfter) *gapAfter = true;
        return int(got);
    }
    if (!GetOverlappedResult(HANDLE(h_), &ov, &got, TRUE)) {
        e = GetLastError();
        if (isTimeoutError(e)) {           // обычное истечение тайм-аута чтения
            if (gapAfter) *gapAfter = true;
            return int(got);
        }
        lastErr_ = describeSystemError(e);
        DWORD errs = 0;
        COMSTAT cs{};
        ClearCommError(HANDLE(h_), &errs, &cs);
        return -1;
    }
    // Чтение завершилось раньше заполнения буфера — значит, была пауза на линии.
    if (gapAfter) *gapAfter = (int(got) < cap);
    return int(got);
}

int SerialPort::write(const uint8_t* buf, int len) {
    if (!isOpen()) return -1;

    if (cfg_.rtsToggle) EscapeCommFunction(HANDLE(h_), SETRTS);

    OVERLAPPED ov{};
    ov.hEvent = HANDLE(evWrite_);
    ResetEvent(ov.hEvent);

    DWORD sent = 0;
    BOOL ok = WriteFile(HANDLE(h_), buf, DWORD(len), &sent, &ov);
    if (!ok) {
        if (GetLastError() != ERROR_IO_PENDING) {
            lastErr_ = describeSystemError(GetLastError());
            if (cfg_.rtsToggle) EscapeCommFunction(HANDLE(h_), CLRRTS);
            return -1;
        }
        HANDLE waits[2] = {HANDLE(evWrite_), HANDLE(evCancel_)};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 5000);
        if (w == WAIT_OBJECT_0 + 1) {
            CancelIoEx(HANDLE(h_), &ov);
            if (cfg_.rtsToggle) EscapeCommFunction(HANDLE(h_), CLRRTS);
            return -2;
        }
        if (!GetOverlappedResult(HANDLE(h_), &ov, &sent, TRUE)) {
            lastErr_ = describeSystemError(GetLastError());
            if (cfg_.rtsToggle) EscapeCommFunction(HANDLE(h_), CLRRTS);
            return -1;
        }
    }

    if (cfg_.rtsToggle) {
        // Дождаться физического опустошения сдвигового регистра, иначе на
        // RS-485 хвост кадра «срежется» при опускании RTS.
        FlushFileBuffers(HANDLE(h_));
        const uint32_t us = charTimeMicros(cfg_.baud, cfg_.bitsPerChar(), uint32_t(len)) + 200;
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        const long long ticks = (long long)f.QuadPart * us / 1000000ll;
        do { QueryPerformanceCounter(&b); } while (b.QuadPart - a.QuadPart < ticks);
        EscapeCommFunction(HANDLE(h_), CLRRTS);
    }
    return int(sent);
}

bool SerialPort::modemStatus(bool& cts, bool& dsr, bool& ring, bool& rlsd) const {
    if (!isOpen()) return false;
    DWORD st = 0;
    if (!GetCommModemStatus(HANDLE(h_), &st)) return false;
    cts  = (st & MS_CTS_ON) != 0;
    dsr  = (st & MS_DSR_ON) != 0;
    ring = (st & MS_RING_ON) != 0;
    rlsd = (st & MS_RLSD_ON) != 0;
    return true;
}

bool SerialPort::commErrors(uint32_t& mask, uint32_t& inQueue) const {
    if (!isOpen()) return false;
    DWORD errs = 0;
    COMSTAT cs{};
    if (!ClearCommError(HANDLE(h_), &errs, &cs)) return false;
    mask = errs;
    inQueue = cs.cbInQue;
    return true;
}

// --------------------------------------------------------- Список портов ----
std::vector<PortInfo> SerialPort::enumerate(bool probeBusy) {
    std::vector<PortInfo> out;

    // Основной источник — реестр: там перечислены все зарегистрированные порты.
    HKEY k = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
                      KEY_READ, &k) == ERROR_SUCCESS) {
        char name[512], value[512];
        DWORD idx = 0;
        for (;;) {
            DWORD nlen = sizeof(name), vlen = sizeof(value), type = 0;
            const LSTATUS st = RegEnumValueA(k, idx++, name, &nlen, nullptr, &type,
                                             (LPBYTE)value, &vlen);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st != ERROR_SUCCESS) break;
            if (type != REG_SZ) continue;
            PortInfo pi;
            pi.name = value;
            pi.friendly = value;
            out.push_back(pi);
        }
        RegCloseKey(k);
    }

    // Дружественные имена («USB Serial Port (COM7)») — через SetupAPI.
    HDEVINFO di = SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (di != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dd{};
        dd.cbSize = sizeof(dd);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(di, i, &dd); ++i) {
            char fr[256] = {0};
            DWORD t = 0, sz = sizeof(fr);
            if (!SetupDiGetDeviceRegistryPropertyA(di, &dd, SPDRP_FRIENDLYNAME, &t,
                                                   (PBYTE)fr, sz, &sz))
                continue;
            // Из «Имя (COMx)» достаём COMx и сопоставляем с уже найденным портом.
            const char* lp = std::strrchr(fr, '(');
            if (!lp) continue;
            std::string comName(lp + 1);
            const size_t rp = comName.find(')');
            if (rp != std::string::npos) comName.resize(rp);
            bool found = false;
            for (auto& p : out)
                if (p.name == comName) { p.friendly = fr; found = true; break; }
            if (!found) {
                PortInfo pi;
                pi.name = comName;
                pi.friendly = fr;
                out.push_back(pi);
            }
        }
        SetupDiDestroyDeviceInfoList(di);
    }

    // Проверяем занятость: пробуем открыть эксклюзивно.
    for (auto& p : out) {
        if (!probeBusy) break;
        std::string path = "\\\\.\\" + p.name;
        HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) p.busy = (GetLastError() == ERROR_ACCESS_DENIED);
        else CloseHandle(h);
    }

    // Сортировка по номеру COM.
    std::sort(out.begin(), out.end(), [](const PortInfo& a, const PortInfo& b) {
        int na = std::atoi(a.name.c_str() + 3), nb = std::atoi(b.name.c_str() + 3);
        return na < nb;
    });
    return out;
}

}  // namespace mb

#else   // не Windows — заглушка, чтобы ядро собиралось под Linux для тестов

#include <algorithm>

namespace mb {

const uint32_t kStandardBauds[] = {9600, 19200, 38400, 57600, 115200};
const int kStandardBaudCount = 5;

const char* parityName(Parity p) {
    switch (p) {
        case PAR_NONE: return "None"; case PAR_ODD: return "Odd"; case PAR_EVEN: return "Even";
        case PAR_MARK: return "Mark"; case PAR_SPACE: return "Space"; default: return "?";
    }
}
const char* stopBitsName(StopBits s) {
    switch (s) { case STOP_1: return "1"; case STOP_1_5: return "1.5"; case STOP_2: return "2"; default: return "?"; }
}
const char* flowName(FlowCtl f) {
    switch (f) { case FLOW_NONE: return "Нет"; case FLOW_RTSCTS: return "RTS/CTS";
                 case FLOW_XONXOFF: return "XON/XOFF"; case FLOW_DTRDSR: return "DTR/DSR"; default: return "?"; }
}
std::string SerialPort::describeSystemError(unsigned long) { return "COM-порт доступен только в Windows"; }
SerialPort::~SerialPort() {}
bool SerialPort::isOpen() const { return false; }
bool SerialPort::open(const SerialConfig&, std::string& err) { err = "COM-порт доступен только в Windows"; return false; }
void SerialPort::close() {}
void SerialPort::cancel() {}
void SerialPort::resetCancel() {}
void SerialPort::purge() {}
int  SerialPort::read(uint8_t*, int, uint32_t, bool*) { return -1; }
int  SerialPort::write(const uint8_t*, int) { return -1; }
bool SerialPort::modemStatus(bool&, bool&, bool&, bool&) const { return false; }
bool SerialPort::commErrors(uint32_t&, uint32_t&) const { return false; }
std::vector<PortInfo> SerialPort::enumerate(bool) { return {}; }

}  // namespace mb

#endif
