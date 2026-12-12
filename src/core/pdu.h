// Кодек PDU: сборка запросов (сторона master) и обработка запросов с
// формированием ответа (сторона slave). Код не зависит от транспорта —
// RTU / ASCII / TCP добавляют только обрамление кадра.
#pragma once

#include "datamodel.h"
#include "types.h"

namespace mb {

// ------------------------------------------------------- Сторона slave ------
struct SlaveResult {
    bool    respond   = true;   // false — ответ не отправляется (broadcast, listen-only, drop)
    uint8_t exception = 0;      // код исключения, если ответ — ошибка
    PduBuf  pdu;                // готовый PDU ответа
};

// Обработать PDU запроса устройством dev. broadcast — запрос пришёл на Unit ID 0.
// Функция сама обновляет счётчики устройства и журнал событий.
// Блокировка dev.mtx выполняется вызывающей стороной.
SlaveResult slaveProcess(SlaveDevice& dev, const uint8_t* req, size_t len, bool broadcast);

// ------------------------------------------------------ Сторона master ------
namespace req {

// Чтение: fc = 01/02/03/04
bool read(PduBuf& out, uint8_t fc, uint16_t addr, uint16_t qty);
bool writeSingleCoil(PduBuf& out, uint16_t addr, bool on);
bool writeSingleReg(PduBuf& out, uint16_t addr, uint16_t value);
bool readExceptionStatus(PduBuf& out);
bool diagnostics(PduBuf& out, uint16_t sub, uint16_t data);
bool getCommEventCounter(PduBuf& out);
bool getCommEventLog(PduBuf& out);
bool writeMultiCoils(PduBuf& out, uint16_t addr, uint16_t qty, const uint8_t* bits);
bool writeMultiRegs(PduBuf& out, uint16_t addr, uint16_t qty, const uint16_t* regs);
bool reportServerId(PduBuf& out);
bool readFileRecord(PduBuf& out, uint16_t file, uint16_t record, uint16_t len);
bool writeFileRecord(PduBuf& out, uint16_t file, uint16_t record, uint16_t len, const uint16_t* data);
bool maskWriteReg(PduBuf& out, uint16_t addr, uint16_t andMask, uint16_t orMask);
bool readWriteMultiRegs(PduBuf& out, uint16_t rAddr, uint16_t rQty,
                        uint16_t wAddr, uint16_t wQty, const uint16_t* wData);
bool readFifoQueue(PduBuf& out, uint16_t pointerAddr);
bool readDeviceIdent(PduBuf& out, uint8_t readCode, uint8_t objectId);

}  // namespace req

// -------------------------------------------------- Разбор ответа -----------
struct RespInfo {
    bool     ok        = false;
    uint8_t  fc        = 0;
    uint8_t  exception = 0;     // != 0 — устройство вернуло исключение
    const uint8_t* data = nullptr;  // полезная часть (после fc и byteCount)
    uint16_t dataLen   = 0;
    uint16_t count     = 0;     // кол-во прочитанных элементов, если применимо
    const char* error  = nullptr;  // текст ошибки разбора
};

// Проверить ответ на соответствие запросу и вытащить полезные данные.
RespInfo parseResponse(const uint8_t* resp, size_t len,
                       const uint8_t* request, size_t reqLen);

// Распаковать битовый ответ FC01/02 в массив bool.
void unpackBits(const uint8_t* data, uint16_t qty, bool* out);
// Упаковать массив bool в байты для FC15.
uint16_t packBits(const bool* in, uint16_t qty, uint8_t* out);

}  // namespace mb
