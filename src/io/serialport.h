// COM-порт Windows: перекрывающийся (overlapped) ввод-вывод, точное
// выставление межкадровой паузы t3.5 через ReadIntervalTimeout, опциональное
// ручное управление RTS для полудуплексных преобразователей RS-485.
#pragma once

#include "../core/types.h"

#include <string>
#include <vector>

namespace mb {

enum Parity   : uint8_t { PAR_NONE = 0, PAR_ODD, PAR_EVEN, PAR_MARK, PAR_SPACE };
enum StopBits : uint8_t { STOP_1 = 0, STOP_1_5, STOP_2 };
enum FlowCtl  : uint8_t { FLOW_NONE = 0, FLOW_RTSCTS, FLOW_XONXOFF, FLOW_DTRDSR };

struct SerialConfig {
    std::string port      = "COM1";
    uint32_t    baud      = 9600;
    uint8_t     dataBits  = 8;
    Parity      parity    = PAR_EVEN;     // для Modbus RTU по умолчанию Even
    StopBits    stopBits  = STOP_1;
    FlowCtl     flow      = FLOW_NONE;
    bool        rtsToggle = false;        // ручное поднятие RTS на время передачи
    bool        dtrOn     = true;
    bool        rtsOn     = true;
    uint32_t    t35Us     = 0;            // 0 = вычислить из скорости
    uint32_t    rxBufSize = 16384;
    uint32_t    txBufSize = 16384;

    int bitsPerChar() const {
        return 1 + int(dataBits) + (parity == PAR_NONE ? 0 : 1) + (stopBits == STOP_1 ? 1 : 2);
    }
};

const char* parityName(Parity p);
const char* stopBitsName(StopBits s);
const char* flowName(FlowCtl f);
extern const uint32_t kStandardBauds[];
extern const int      kStandardBaudCount;

struct PortInfo {
    std::string name;      // "COM3"
    std::string friendly;  // "USB Serial Port (COM3)"
    bool        busy = false;
};

class SerialPort {
public:
    SerialPort() = default;
    ~SerialPort();
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    bool open(const SerialConfig& cfg, std::string& err);
    void close();
    bool isOpen() const;

    // Читает до cap байт. Возврат: >0 — принято, 0 — таймаут,
    // -1 — ошибка порта, -2 — операция прервана (cancel).
    // gapAfter == true, если чтение завершилось по межсимвольной паузе,
    // то есть принят целый кадр RTU.
    int  read(uint8_t* buf, int cap, uint32_t timeoutMs, bool* gapAfter);
    int  write(const uint8_t* buf, int len);

    void purge();
    void cancel();                 // прервать текущее ожидание
    void resetCancel();

    // Состояние модемных линий (для индикации в интерфейсе).
    bool modemStatus(bool& cts, bool& dsr, bool& ring, bool& rlsd) const;
    // Ошибки драйвера с момента прошлого вызова.
    bool commErrors(uint32_t& mask, uint32_t& inQueue) const;

    const SerialConfig& config() const { return cfg_; }
    const std::string& lastError() const { return lastErr_; }

    // Список портов системы. probeBusy — пробовать открыть каждый, чтобы
    // пометить занятые: это может длиться секунды (виртуальные порты Bluetooth
    // при открытии ищут устройство), поэтому из потока интерфейса звать только
    // с probeBusy = false.
    static std::vector<PortInfo> enumerate(bool probeBusy = true);
    static std::string describeSystemError(unsigned long code);

private:
    SerialConfig cfg_;
    std::string  lastErr_;
    void* h_       = nullptr;  // HANDLE
    void* evRead_  = nullptr;  // HANDLE события чтения
    void* evWrite_ = nullptr;
    void* evCancel_= nullptr;
    uint32_t t35ms_ = 2;
};

}  // namespace mb
