// Двоичный интерфейс NETLIB — библиотеки драйвера Modbus Plus.
//
// Откуда взято. Прототипы, структура NCB, коды команд и коды ошибок описаны в
// руководстве Schneider «Modicon Modbus Plus Network, IBM Host Based Devices
// User's Guide», № 890 USE 102 00, приложение C (файлы netbios.h и netlib.h).
// Cyberlogic в справке MBX Bridge указывает этот документ как полный справочник
// функций NETLIB. Ничего здесь не придумано и не «восстановлено по памяти»:
// выдуманная сигнатура не даёт понятной ошибки, она портит стек или отправляет
// мусор в живую сеть.
//
// Что проверено по самой библиотеке. Руководство 1994 года написано под 16
// разрядов (far-указатели), поэтому раскладка NCB снята с кода: в
// дизассемблированном ncb_send из 64-разрядной netlib.dll сверены смещения, по
// которым библиотека обращается к полям. Совпали все, включая код команды
// SEND = 0x94 и код ошибки 0x13, которые библиотека пишет прямо в структуру.
//
// Библиотека экспортирует функции по именам (проверено по таблице экспорта),
// поэтому GetProcAddress работает и разбирать порядковые номера не нужно.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mb {
namespace netlib {

// Размер поля имени в NCB.
inline constexpr int kNameSize = 16;

// Сетевой управляющий блок. Выделяет его сама библиотека в ncb_open и
// возвращает указатель — своей памяти под него заводить не нужно, и вопрос о
// правилах выравнивания снимается.
#pragma pack(push, 8)
struct NCB {
    uint8_t  command;          // 0x00 код команды
    uint8_t  retcode;          // 0x01 код возврата
    uint8_t  lsn;              // 0x02 номер локальной сессии
    uint8_t  num;              // 0x03 номер имени в таблице
    uint8_t  pad0[4];          // 0x04 выравнивание перед указателем
    char*    buffer;           // 0x08 буфер сообщения
    uint16_t length;           // 0x10 длина буфера
    uint8_t  callname[kNameSize];  // 0x12 имя того, с кем идёт разговор
    uint8_t  name[kNameSize];      // 0x22 своё сетевое имя
    uint8_t  rto;              // 0x32 тайм-аут приёма, шаг 500 мс
    uint8_t  sto;              // 0x33 тайм-аут передачи, шаг 500 мс
    uint8_t  pad1[4];          // 0x34 выравнивание перед указателем
    void*    postAddress;      // 0x38 обработчик завершения для «no-wait»
    uint8_t  lanaNum;          // 0x40 номер адаптера
    uint8_t  cmdCplt;          // 0x41 состояние завершения команды
    uint8_t  reserve[14];      // 0x42 резерв
};
#pragma pack(pop)

static_assert(sizeof(NCB) == 80, "раскладка NCB разошлась с той, что в библиотеке");
static_assert(offsetof(NCB, buffer) == 0x08, "смещение buffer");
static_assert(offsetof(NCB, length) == 0x10, "смещение length");
static_assert(offsetof(NCB, sto) == 0x33, "смещение sto");
static_assert(offsetof(NCB, postAddress) == 0x38, "смещение postAddress");

// Коды команд (NCB_COMMAND). Приведены те, что нужны каналу; остальные есть в
// руководстве. «WAIT»-варианты ждут завершения, прочие вызывают обработчик.
enum Command : uint8_t {
    CMD_RESET            = 0x32,
    CMD_CANCEL           = 0x35,
    CMD_STATUS_WAIT      = 0x33,
    CMD_ADD_NAME_WAIT    = 0x30,
    CMD_DELETE_NAME_WAIT = 0x31,
    CMD_SEND             = 0x94,
    CMD_SEND_WAIT        = 0x14,
    CMD_RECEIVE          = 0x95,
    CMD_RECEIVE_WAIT     = 0x15,
    CMD_SA85_OFF         = 0x37,
    CMD_SET_SLAVE_LOGIN  = 0x3b,
};

// Коды возврата (NCB_RETCODE).
enum Retcode : uint8_t {
    ERR_SUCCESS           = 0x00,
    ERR_BAD_BUFFER_LENGTH = 0x01,
    ERR_INVALID           = 0x03,
    ERR_TIMEOUT           = 0x05,
    ERR_BUFFER_TOO_SMALL  = 0x06,
    ERR_BAD_SESSION_NUM   = 0x08,
    ERR_NO_RAM            = 0x09,
    ERR_SESSION_CLOSED    = 0x0a,
    ERR_CANCEL            = 0x0b,
    ERR_DUP_LOCAL_NAME    = 0x0d,
    ERR_NAME_TABLE_FULL   = 0x0e,
    ERR_ACTIVE_SESSION    = 0x0f,
    ERR_SESS_TABLE_FULL   = 0x11,
    ERR_NO_LISTEN         = 0x12,
    ERR_BAD_NAME_NUM      = 0x13,
    ERR_NO_ANSWER         = 0x14,
    ERR_NO_LOCAL_NAME     = 0x15,
    ERR_DUPLICATE_NAME    = 0x16,
    ERR_BAD_DELETE        = 0x17,
    ERR_ABNORMAL_END      = 0x18,
    ERR_NAME_ERROR        = 0x19,
    ERR_BAD_PACKET        = 0x1a,
    ERR_CARD_BUSY         = 0x21,
    ERR_TOO_MANY_CMDS     = 0x22,
    ERR_BAD_CARD_NUM      = 0x23,
    ERR_CANCEL_DONE       = 0x24,
    ERR_NO_CANCEL         = 0x26,
    ERR_BUSY              = 0xff,
};

// Человекочитаемое пояснение к коду возврата.
const char* retcodeText(uint8_t code);

// Сигнатуры из netlib.h. На x64 соглашение о вызове одно, поэтому лишних
// пометок не нужно; порядок аргументов подтверждён регистрами в
// дизассемблированном ncb_send (rcx=ncbp, edx=length, r8=buffer, r9b=timeout).
using PFN_ncb_open              = NCB* (*)(const char* name, int lan);
using PFN_ncb_close             = int   (*)(NCB* ncbp);
using PFN_ncb_send              = int   (*)(NCB* ncbp, int length, const char* buffer, uint8_t timeout);
using PFN_ncb_receive           = int   (*)(NCB* ncbp, char* buffer);
using PFN_ncb_receive_wait      = int   (*)(NCB* ncbp, char* buffer, uint8_t timeout);
using PFN_ncb_cancel            = int   (*)(NCB* ncbp);
using PFN_ncb_reset             = int   (*)(int adaptno);
using PFN_ncb_status            = int   (*)(NCB* ncbp, int adaptno);
using PFN_ncb_set_slave_login   = int   (*)(NCB* ncbp, uint8_t loginStatus);
using PFN_ncb_send_datagram     = int   (*)(NCB* ncbp, int length, const char* buffer,
                                            uint8_t timeout, int adaptno);
using PFN_ncb_receive_datagram  = int   (*)(NCB* ncbp, int node, char* buffer,
                                            uint8_t timeout, int adaptno);

// Загрузчик библиотеки. Она грузится в рантайме через LoadLibrary, а не через
// таблицу импорта: программа обязана запускаться и работать на машине, где
// никакого Modbus Plus нет. Нет библиотеки — тип канала просто недоступен.
class Api {
public:
    // Загрузить, если ещё не загружена. Объект один на программу.
    static const Api& instance();

    bool available() const { return ok_; }
    // Почему недоступно — для подсказки в интерфейсе.
    const char* unavailableReason() const { return reason_; }

    PFN_ncb_open            open            = nullptr;
    PFN_ncb_close           close           = nullptr;
    PFN_ncb_send            send            = nullptr;
    PFN_ncb_receive         receive         = nullptr;
    PFN_ncb_receive_wait    receiveWait     = nullptr;
    PFN_ncb_cancel          cancel          = nullptr;
    PFN_ncb_reset           reset           = nullptr;
    PFN_ncb_status          status          = nullptr;
    PFN_ncb_set_slave_login setSlaveLogin   = nullptr;

private:
    Api();
    bool        ok_ = false;
    const char* reason_ = "Драйвер Modbus Plus не загружен";
    void*       lib_ = nullptr;
};

}  // namespace netlib
}  // namespace mb
